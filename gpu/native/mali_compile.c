/* SPDX-License-Identifier: MIT */
#ifndef PAN_ARCH
#define PAN_ARCH 9
#endif
#include "mali_compile.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir_builder.h"
#include "compiler/nir/nir_lower_blend.h"
#include "genxml/gen_macros.h"
#include "pan_format.h"
#include "pan_nir.h"
#include "panfrost/model/pan_model.h"

#define G57_GPU_ID 0x90930000u /* as Linux reads it on MT8192 */

static unsigned slots(const struct glsl_type *type, bool bindless) {
    (void)bindless;
    return glsl_count_attribute_slots(type, false);
}

nir_shader *mali_to_nir(const void *air, size_t size, const char *name, const struct mf_air_constants *constants, struct mf_air_varyings *varyings,
                        const struct mali_air_cs_config *shape, struct mali_function *out, char *err, size_t err_size) {
    memset(out, 0, sizeof(*out));
    util_dynarray_init(&out->code, NULL);
    struct mf_air_varyings *own = varyings ? NULL : calloc(1, sizeof(*own));
    if (!varyings && !(varyings = own)) return NULL;
    if (!varyings->null_address) varyings->null_address = MALI_NULL_ADDRESS;
    nir_shader *nir = mf_air_to_nir(NULL, air, size, name, constants, varyings, &out->air, err, err_size);
    free(own);
    if (!nir) return NULL;

    struct mali_air_cs_config cs = shape ? *shape : (struct mali_air_cs_config){.local_size = {8, 8, 1}};
    if (!cs.imageblock[0]) cs.imageblock[0] = cs.imageblock[1] = 32;
    cs.imageblock_base = out->air.imageblock_shared_base;
    cs.imageblock_pixel_bytes = out->air.imageblock_pixel_bytes;
    for (int i = 0; i < 31; i++)
        if (out->air.tg_buffer_mask >> i & 1 && !cs.tg_len[i]) cs.tg_len[i] = out->air.tg_buffer_size[i] ? out->air.tg_buffer_size[i] : 256;
    struct mali_air_binding_map map; /* the old driver's; here only the parameter block is left in it */
    const bool compute = nir->info.stage == MESA_SHADER_COMPUTE;
    bool ok = true;
    if (compute) { /* first, as it makes writes to textures. Only once: it takes shared memory for itself */
        mali_meet_at_barriers(nir);
        ok = mali_lower_imageblock(nir, &cs, err, err_size);
        cs.imageblock_pixel_bytes = 0;
    }
    if (ok && mali_bindings_lower(nir, &out->bindings, err, err_size) &&
        mali_air_prepare_nir(nir, compute ? &cs : NULL, &map, err, err_size))
        return nir;
    ralloc_free(nir);
    return NULL;
}

/* ---- from NIR to code ---- */

static bool refused(char *err, size_t err_size, const char *why) { return snprintf(err, err_size, "%s", why), false; }

/* Inputs and outputs become numbers that say where they are */
static void prepare(nir_shader *nir) {
    pan_preprocess_nir(nir, PAN_ARCH);
    if (nir->info.stage == MESA_SHADER_COMPUTE || nir->info.io_lowered) return;
    NIR_PASS(_, nir, nir_lower_indirect_derefs_to_if_else_trees, nir_var_shader_in | nir_var_shader_out, UINT32_MAX);
    NIR_PASS(_, nir, nir_lower_io, nir_var_shader_in | nir_var_shader_out, slots, nir_lower_io_use_interpolated_input_intrinsics);
    NIR_PASS(_, nir, nir_opt_constant_folding);
    NIR_PASS(_, nir, nir_opt_dce);
}

/* 'layout': where a fragment function finds its inputs. 'flat_on_screen': the inputs without perspective, for a vertex function */
static bool generate(nir_shader *nir, const struct pan_varying_layout *layout, uint32_t flat_on_screen, struct mali_function *out, char *err, size_t err_size) {
    const struct pan_model *model = pan_get_model(G57_GPU_ID, 0, 4, 0);
    if (!model) return refused(err, err_size, "Mesa does not know the G57");
    memcpy(out->group, nir->info.workgroup_size, sizeof(out->group));
    struct pan_compile_inputs inputs = {.arch = PAN_ARCH, .model = model, .varying_layout = layout};
    if (nir->info.stage == MESA_SHADER_VERTEX) {
        pan_varying_collect_formats(&out->varyings, nir, PAN_ARCH);
        pan_build_varying_layout_compact(&out->varyings, nir, PAN_ARCH);
        inputs.varying_layout = &out->varyings;
    }
    mali_bindings_lower_late(nir);
    pan_postprocess_nir(nir, &inputs, &out->info);
    if (nir->info.stage == MESA_SHADER_VERTEX) NIR_PASS(_, nir, nir_inline_sysval, nir_intrinsic_load_noperspective_varyings_pan, flat_on_screen);
    if (!mali_bindings_finish(nir, &out->bindings, err, err_size)) return false;
    inputs.fau.reserved = out->bindings.registers;
    inputs.fau.promote_immediates = true;
    if (getenv("PRINT_NIR")) nir_print_shader(nir, stderr);
    pan_shader_compile(nir, &inputs, &out->code, &out->info);
    return true;
}

bool mali_finish(nir_shader *nir, struct mali_function *out, char *err, size_t err_size) {
    prepare(nir);
    const bool ok = generate(nir, NULL, 0, out, err, err_size);
    ralloc_free(nir);
    return ok;
}

bool mali_compile(const struct mali_source *s, const struct mali_air_cs_config *shape, struct mali_function *out, char *err, size_t err_size) {
    nir_shader *nir = mali_to_nir(s->air, s->size, s->name, s->constants, NULL, shape, out, err, err_size);
    return nir && mali_finish(nir, out, err, err_size);
}

/* ---- a vertex and a fragment function together ---- */

static bool is_input(const nir_intrinsic_instr *in) {
    return in->intrinsic == nir_intrinsic_load_input || in->intrinsic == nir_intrinsic_load_interpolated_input;
}
static bool note_input(nir_builder *b, nir_intrinsic_instr *in, void *read) {
    (void)b;
    if (is_input(in)) *(uint64_t *)read |= BITFIELD64_RANGE(nir_intrinsic_io_semantics(in).location, nir_intrinsic_io_semantics(in).num_slots);
    return false;
}
static bool note_output(nir_builder *b, nir_intrinsic_instr *in, void *written) {
    (void)b;
    if (in->intrinsic == nir_intrinsic_store_output) *(uint64_t *)written |= BITFIELD64_BIT(nir_intrinsic_io_semantics(in).location);
    return false;
}
/* Outputs that nobody reads. The hardware itself reads the position and a point's size */
static bool drop_output(nir_builder *b, nir_intrinsic_instr *in, void *read) {
    (void)b;
    if (in->intrinsic != nir_intrinsic_store_output) return false;
    const unsigned at = nir_intrinsic_io_semantics(in).location;
    if (at == VARYING_SLOT_POS || at == VARYING_SLOT_PSIZ || *(const uint64_t *)read >> at & 1) return false;
    return nir_instr_remove(&in->instr), true;
}
/* Inputs that nobody writes are 0 */
static bool zero_input(nir_builder *b, nir_intrinsic_instr *in, void *written) {
    if (!is_input(in)) return false;
    const unsigned at = nir_intrinsic_io_semantics(in).location;
    if (at < VARYING_SLOT_VAR0 || *(const uint64_t *)written >> at & 1) return false; /* the others come from the hardware */
    b->cursor = nir_before_instr(&in->instr);
    nir_def_replace(&in->def, nir_imm_zero(b, in->def.num_components, in->def.bit_size));
    return true;
}
/* Mesa's own way reads sample 0 */
static bool read_sample(nir_builder *b, nir_intrinsic_instr *in, void *samples) {
    if (in->intrinsic != nir_intrinsic_load_output) return false;
    const nir_io_semantics io = nir_intrinsic_io_semantics(in);
    b->cursor = nir_before_instr(&in->instr);
    nir_def *sample = *(const unsigned *)samples > 1 ? nir_load_sample_id(b) : nir_imm_int(b, 0);
    nir_def *conversion = nir_load_rt_conversion_pan(b, .base = io.location - FRAG_RESULT_DATA0, .src_type = nir_intrinsic_dest_type(in));
    nir_def_replace(&in->def, nir_load_tile_pan(b, in->def.num_components, in->def.bit_size, pan_nir_tile_location_sample(b, io.location, sample),
                                                pan_nir_tile_default_coverage(b), conversion, .dest_type = nir_intrinsic_dest_type(in), .io_semantics = io));
    return true;
}

/* What the hardware cannot do with a target: some equations, anything that needs the old value of a format it cannot blend, which a write mask
 * does, too, and a colour constant. That one would need the same value in all channels, which is only known when somebody draws. Its alpha alone is fine */
bool mali_blends_in_code(enum pipe_format format, struct pan_blend_equation e) {
    return e.color_mask && !pan_blend_is_opaque(e) && (!GENX(pan_blendable_format_from_pipe_format)(format)->internal ||
                                                       (e.blend_enable && (!pan_blend_can_fixed_function(PAN_ARCH, e, true) || pan_blend_constant_mask(e) & 7)));
}
struct pan_blend_equation mali_blend_equation(const struct mali_fixed *fixed, unsigned i) {
    struct pan_blend_equation e = fixed->blend[i];
    e.is_float = util_format_is_float(fixed->format[i]);
    pan_blend_optimize_equation(&e, fixed->format[i], NULL);
    return e;
}
/* nir_lower_blend puts the old value into the channels that the function does not give, but does not say that they are written now */
static bool write_all(nir_builder *b, nir_intrinsic_instr *in, void *blended) {
    (void)b;
    const int target = in->intrinsic == nir_intrinsic_store_output ? (int)nir_intrinsic_io_semantics(in).location - FRAG_RESULT_DATA0 : -1;
    if (target < 0 || target >= 8 || !((const nir_lower_blend_options *)blended)->rt[target].format) return false;
    return nir_intrinsic_set_write_mask(in, nir_component_mask(in->num_components)), true;
}
/* The hardware takes the alpha that leaves the function for color 0. That is too late if it has been blended or replaced by then */
bool mali_covers_in_code(const struct mali_fixed *fixed) {
    return fixed->alpha_to_coverage && (fixed->alpha_to_one || (fixed->format[0] && mali_blends_in_code(fixed->format[0], mali_blend_equation(fixed, 0))));
}
/* Mesa's pass throws samples away by an instruction that the G57's compiler does not have. The mask that a function returns does the same */
static void cover_in_code(nir_shader *nir) {
    nir_function_impl *impl = nir_shader_get_entrypoint(nir);
    const bool discards = nir->info.fs.uses_discard;
    bool any = false;
    NIR_PASS(any, nir, nir_lower_alpha_to_coverage, false, NULL);
    nir->info.fs.uses_discard = discards;
    if (!any) return;
    nir_builder b = nir_builder_at(nir_after_impl(impl));
    nir_def *keep = NULL;
    nir_foreach_instr_safe(instr, nir_impl_last_block(impl)) {
        nir_intrinsic_instr *in = instr->type == nir_instr_type_intrinsic ? nir_instr_as_intrinsic(instr) : NULL;
        const bool mask = in && in->intrinsic == nir_intrinsic_store_output && nir_intrinsic_io_semantics(in).location == FRAG_RESULT_SAMPLE_MASK;
        if (!mask && !(in && in->intrinsic == nir_intrinsic_demote_samples)) continue;
        nir_def *of = mask ? in->src[0].ssa : nir_inot(&b, in->src[0].ssa);
        keep = keep ? nir_iand(&b, keep, of) : of;
        nir_instr_remove(instr);
    }
    nir_store_output(&b, keep, nir_imm_int(&b, 0), .src_type = nir_type_uint32, .write_mask = 1, .io_semantics = {.location = FRAG_RESULT_SAMPLE_MASK, .num_slots = 1});
    nir_progress(true, impl, nir_metadata_control_flow);
}
static void blend_in_code(nir_shader *nir, const struct mali_fixed *fixed) {
    nir_lower_blend_options o = {0};
    bool any = false;
    for (unsigned i = 0; i < ARRAY_SIZE(fixed->format); i++) {
        if (!fixed->format[i]) continue;
        const struct pan_blend_equation e = mali_blend_equation(fixed, i);
        if (!mali_blends_in_code(fixed->format[i], e)) continue;
        o.rt[i] = (nir_lower_blend_rt){.format = fixed->format[i], .rgb = {PIPE_BLEND_ADD, PIPE_BLENDFACTOR_ONE, PIPE_BLENDFACTOR_ZERO},
                                       .alpha = {PIPE_BLEND_ADD, PIPE_BLENDFACTOR_ONE, PIPE_BLENDFACTOR_ZERO}, .colormask = e.color_mask};
        if (e.blend_enable)
            o.rt[i] = (nir_lower_blend_rt){.format = fixed->format[i], .rgb = {e.rgb_func, e.rgb_src_factor, e.rgb_dst_factor},
                                           .alpha = {e.alpha_func, e.alpha_src_factor, e.alpha_dst_factor}, .colormask = e.color_mask};
        any = true;
    }
    if (!any) return;
    NIR_PASS(_, nir, nir_lower_blend, &o);
    NIR_PASS(_, nir, nir_shader_intrinsics_pass, write_all, nir_metadata_all, &o);
}

bool mali_compile_pair(const struct mali_source *vertex, const struct mali_source *fragment, const struct mali_fixed *fixed, uint32_t vertex_buffers,
                       struct mali_function *v_out, struct mali_function *f_out, char *err, size_t err_size) {
    struct mf_air_varyings *names = calloc(1, sizeof(*names)); /* the first function writes what the values between the two are called */
    if (!names) return refused(err, err_size, "no memory");
    names->vertex_buffers = vertex_buffers;
    memset(f_out, 0, sizeof(*f_out));
    nir_shader *v = mali_to_nir(vertex->air, vertex->size, vertex->name, vertex->constants, names, NULL, v_out, err, err_size), *f = NULL;
    bool ok = v;
    if (ok && fragment) ok = f = mali_to_nir(fragment->air, fragment->size, fragment->name, fragment->constants, names, NULL, f_out, err, err_size);
    free(names);
    const unsigned planes = ok ? v_out->air.clip_distances : 0;
    if (planes && !f) { /* clipping takes a fragment function, even where nobody wants colours */
        nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, v->options, "clip");
        util_dynarray_init(&f_out->code, NULL);
        f = b.shader;
    }
    if (planes) NIR_PASS(_, f, nir_lower_clip_fs, BITFIELD_MASK(planes), true, true);

    uint64_t read = 0, written = 0;
    uint32_t flat_on_screen = 0;
    if (ok && f) {
        prepare(f);
        if (mali_covers_in_code(fixed)) cover_in_code(f);
        if (fixed->alpha_to_one) NIR_PASS(_, f, nir_lower_alpha_to_one);
        blend_in_code(f, fixed);
        unsigned samples = fixed->samples;
        NIR_PASS(_, f, nir_shader_intrinsics_pass, read_sample, nir_metadata_control_flow, &samples);
        NIR_PASS(_, f, nir_opt_dce);
        nir_shader_gather_info(f, nir_shader_get_entrypoint(f));
        const uint64_t targets = BITFIELD64_RANGE(FRAG_RESULT_DATA0, 8);
        if (samples > 1 && f->info.outputs_read & targets) f->info.fs.uses_sample_shading = true; /* each sample has a colour of its own there */
        if (samples <= 1) f->info.fs.uses_sample_shading = false;
        nir_shader_intrinsics_pass(f, note_input, nir_metadata_all, &read);
        flat_on_screen = pan_nir_collect_noperspective_varyings_fs(f);
    }
    if (ok) {
        prepare(v);
        NIR_PASS(_, v, nir_shader_intrinsics_pass, drop_output, nir_metadata_control_flow, &read);
        NIR_PASS(_, v, nir_opt_dce);
        nir_shader_gather_info(v, nir_shader_get_entrypoint(v));
        nir_shader_intrinsics_pass(v, note_output, nir_metadata_all, &written);
        ok = generate(v, NULL, flat_on_screen, v_out, err, err_size);
    }
    if (ok && f) {
        NIR_PASS(_, f, nir_shader_intrinsics_pass, zero_input, nir_metadata_control_flow, &written);
        ok = generate(f, &v_out->varyings, 0, f_out, err, err_size);
    }
    ralloc_free(v), ralloc_free(f);
    return ok;
}
