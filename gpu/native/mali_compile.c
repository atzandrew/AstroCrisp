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

static bool refused(char *err, size_t err_size, const char *why) { return snprintf(err, err_size, "%s", why), false; }

static nir_shader *translate(const struct mali_source *s, struct mf_air_varyings *varyings, struct mali_function *out, char *err, size_t err_size) {
    struct mf_air_varyings *own = varyings ? NULL : calloc(1, sizeof(*own));
    struct mf_air_linked_function *linked = calloc(s->linked_count + 1, sizeof(*linked));
    nir_shader *nir = NULL;
    if (!(varyings || (varyings = own)) || !linked) refused(err, err_size, "no memory");
    else {
        if (!varyings->null_address) varyings->null_address = MALI_NULL_ADDRESS;
        for (unsigned i = 0; i < s->linked_count; i++) linked[i] = (struct mf_air_linked_function){s->linked[i].name, s->linked[i].air, s->linked[i].size};
        nir = mf_air_to_nir_linked(NULL, s->air, s->size, s->name, s->constants, linked, s->linked_count, varyings, &out->air, err, err_size);
    }
    free(own), free(linked);
    /* as Metal says: numbers below the normal ones are 0 in float, and stay what they are in half */
    if (nir) nir->info.float_controls_execution_mode = FLOAT_CONTROLS_DENORM_FLUSH_TO_ZERO_FP32 | FLOAT_CONTROLS_DENORM_PRESERVE_FP16;
    return nir;
}

/* What is special about kernels: barriers, imageblocks, and the size of a group */
static bool prepare_kernel(nir_shader *nir, struct mali_air_cs_config *cs, unsigned most, struct mali_function *out, char *err, size_t err_size) {
    const uint16_t fixed[3] = {cs->local_size[0], cs->local_size[1], cs->local_size[2]};
    if (fixed[0]) memcpy(out->group, fixed, sizeof(fixed));
    mali_bindings_lower_dispatch(nir, fixed[0] ? fixed : NULL, most);
    out->threadgroup_bytes = align(nir->info.shared_size, 16);
    if (out->air.tg_buffer_mask && !nir->info.shared_size) nir->info.shared_size = 16; /* so that the compiler knows that there is some */
    if (!fixed[0]) cs->variable_local_size = true;
    if (!most) return true;
    if (!mali_combine_up_to(nir, most)) return refused(err, err_size, "the kernel wants more threads in a group than the GPU has, and its barriers don't allow to do it with fewer");
    cs->variable_local_size = false, cs->local_size[0] = out->group[0] = MALI_COMBINED_THREADS;
    cs->local_size[1] = cs->local_size[2] = out->group[1] = out->group[2] = 1;
    return out->combined = true;
}

/* The G57 runs vertices in groups of four next to each other, so also some that the draw doesn't have. What these would do to memory must not happen, and they
 * should not read where the draw has nothing. Here they get the number of the first vertex, and write nothing. A draw without indices has as many as it says.
 * With indices, a function that writes looks itself up in a table (struct mali_drawn), which is made for it. One that only reads doesn't have that: a vertex
 * next to those drawn reads next to what they read, and behind each buffer there is a page to read from. */
static bool touches_memory(const nir_intrinsic_instr *in, bool *writes) {
    switch (in->intrinsic) {
    case nir_intrinsic_store_global: case nir_intrinsic_global_atomic: case nir_intrinsic_global_atomic_swap:
    case nir_intrinsic_image_store: case nir_intrinsic_bindless_image_store: return *writes = true;
    case nir_intrinsic_load_global: case nir_intrinsic_load_global_constant: return true;
    default: return false;
    }
}
static nir_def *is_in_table(nir_builder *b, nir_def *index) {
    nir_def *table[3];
    mali_bindings_drawn(b, table);
    nir_def *const shift = table[1], *const key = nir_iadd_imm(b, index, 1), *const all = nir_imm_true(b); /* made here: nothing may stand before a phi */
    nir_push_if(b, nir_ine_imm(b, table[2], 0));
    nir_variable *const at = nir_local_variable_create(b->impl, glsl_uint_type(), "place"), *const there = nir_local_variable_create(b->impl, glsl_uint_type(), "there");
    nir_store_var(b, at, nir_ushr(b, nir_imul_imm(b, index, MALI_DRAWN_FACTOR), shift), 1);
    nir_loop *loop = nir_push_loop(b);
    nir_def *const word = nir_load_global(b, 1, 32, nir_iadd(b, table[0], nir_ishl_imm(b, nir_u2u64(b, nir_load_var(b, at)), 2)), .align_mul = 4);
    nir_store_var(b, there, word, 1);
    nir_break_if(b, nir_ior(b, nir_ieq_imm(b, word, 0), nir_ieq(b, word, key)));
    nir_store_var(b, at, nir_iand(b, nir_iadd_imm(b, nir_load_var(b, at), 1), nir_ushr(b, nir_imm_int(b, -1), shift)), 1);
    nir_pop_loop(b, loop);
    nir_def *const found = nir_ine_imm(b, nir_load_var(b, there), 0);
    nir_pop_if(b, NULL);
    return nir_if_phi(b, found, all);
}
static void leave_out_others(nir_shader *nir) {
    nir_function_impl *const impl = nir_shader_get_entrypoint(nir);
    bool any = false, writes = false;
    nir_foreach_block(block, impl) nir_foreach_instr(instr, block)
        if (instr->type == nir_instr_type_intrinsic) any |= touches_memory(nir_instr_as_intrinsic(instr), &writes);
    if (!any) return;
    nir_builder b = nir_builder_at(nir_before_impl(impl));
    nir_def *const vertex = nir_load_vertex_id(&b), *const first = nir_load_first_vertex(&b);
    nir_def *const index = nir_isub(&b, vertex, first);
    nir_def *drawn = nir_ult(&b, index, nir_load_num_vertices(&b));
    if (writes) drawn = nir_iand(&b, drawn, is_in_table(&b, index));
    nir_def *const number = nir_bcsel(&b, drawn, vertex, first);
    nir_foreach_block_safe(block, impl) nir_foreach_instr_safe(instr, block) {
        nir_intrinsic_instr *const in = instr->type == nir_instr_type_intrinsic ? nir_instr_as_intrinsic(instr) : NULL;
        if (!in) continue;
        if (in->intrinsic == nir_intrinsic_load_vertex_id && &in->def != vertex) { nir_def_replace(&in->def, number); continue; }
        writes = false;
        if (!touches_memory(in, &writes) || !writes) continue;
        b.cursor = nir_before_instr(instr);
        const bool gives = nir_intrinsic_infos[in->intrinsic].has_dest;
        nir_def *const nothing = gives ? nir_undef(&b, in->def.num_components, in->def.bit_size) : NULL;
        nir_if *const there = nir_push_if(&b, drawn);
        nir_instr *const copy = nir_instr_clone(nir, instr);
        nir_builder_instr_insert(&b, copy);
        nir_pop_if(&b, there);
        if (gives) nir_def_rewrite_uses(&in->def, nir_if_phi(&b, &nir_instr_as_intrinsic(copy)->def, nothing));
        nir_instr_remove(instr);
    }
    nir_progress(true, impl, nir_metadata_none);
    NIR_PASS(_, nir, nir_lower_vars_to_ssa);
}

nir_shader *mali_to_nir(const struct mali_source *s, struct mf_air_varyings *varyings, const struct mali_air_cs_config *shape, unsigned most,
                        struct mali_function *out, char *err, size_t err_size) {
    memset(out, 0, sizeof(*out));
    util_dynarray_init(&out->code, NULL);
    nir_shader *nir = translate(s, varyings, out, err, err_size);
    if (!nir) return NULL;
    struct mali_air_cs_config cs = {.local_size = {0}};
    if (shape) memcpy(cs.local_size, shape->local_size, sizeof(cs.local_size)), memcpy(cs.imageblock, shape->imageblock, sizeof(cs.imageblock));
    struct mali_air_binding_map map; /* the old driver's; here only the parameter block is left in it */
    const bool compute = nir->info.stage == MESA_SHADER_COMPUTE;
    bool ok = true;
    if (compute) { /* first, as it makes writes to textures. Only once: it takes shared memory for itself */
        if (!mali_meet_at_all_barriers(nir)) ok = refused(err, err_size, "a barrier that not every thread of the group comes to");
        if (!cs.imageblock[0]) cs.imageblock[0] = cs.imageblock[1] = 32;
        cs.imageblock_base = out->air.imageblock_shared_base;
        cs.imageblock_pixel_bytes = out->air.imageblock_pixel_bytes;
        if ((cs.imageblock_pixel_bytes || out->air.tile_rt_mask) && !cs.local_size[0] && ok) ok = refused(err, err_size, "an imageblock, which this GPU does not have");
        ok = ok && mali_lower_imageblock(nir, &cs, err, err_size);
        cs.imageblock_pixel_bytes = 0;
    }
    if (ok) {
        NIR_PASS(_, nir, nir_lower_tex, &(nir_lower_tex_options){.lower_txd_clamp = true}); /* a gradient with a least level: the hardware takes one of them */
        NIR_PASS(_, nir, nir_opt_constant_folding);
        NIR_PASS(_, nir, nir_opt_dce);
        mali_bindings_uses(nir, &out->uses);
    }
    ok = ok && mali_bindings_lower(nir, &out->bindings, err, err_size);
    if (ok && nir->info.stage == MESA_SHADER_VERTEX) leave_out_others(nir);
    if (ok && (!compute || prepare_kernel(nir, &cs, most, out, err, err_size)) &&
        mali_air_prepare_nir(nir, compute ? &cs : NULL, &map, err, err_size))
        return nir;
    ralloc_free(nir);
    return NULL;
}

/* ---- from NIR to code ---- */

/* A pass has one layer: pipelines and passes with more are refused. So its number is 0, and nobody needs to hear it from the vertex function */
static bool one_layer(nir_builder *b, nir_intrinsic_instr *i, void *unused) {
    const bool load = b->shader->info.stage == MESA_SHADER_FRAGMENT; /* of other functions, inputs and outputs with this number are something else */
    if (i->intrinsic != (load ? nir_intrinsic_load_input : nir_intrinsic_store_output) || nir_intrinsic_io_semantics(i).location != VARYING_SLOT_LAYER) return false;
    b->cursor = nir_before_instr(&i->instr);
    if (load) nir_def_replace(&i->def, nir_imm_zero(b, i->def.num_components, i->def.bit_size));
    else nir_instr_remove(&i->instr);
    return true;
}

/* Inputs and outputs become numbers that say where they are */
static void prepare(nir_shader *nir) {
    pan_preprocess_nir(nir, PAN_ARCH);
    if (nir->info.stage == MESA_SHADER_COMPUTE || nir->info.io_lowered) return;
    NIR_PASS(_, nir, nir_lower_indirect_derefs_to_if_else_trees, nir_var_shader_in | nir_var_shader_out, UINT32_MAX);
    NIR_PASS(_, nir, nir_lower_io, nir_var_shader_in | nir_var_shader_out, slots, nir_lower_io_use_interpolated_input_intrinsics);
    NIR_PASS(_, nir, nir_shader_intrinsics_pass, one_layer, nir_metadata_control_flow, NULL);
    NIR_PASS(_, nir, nir_opt_constant_folding);
    NIR_PASS(_, nir, nir_opt_dce);
}

enum { MOST_INSTRUCTIONS = 100000 }; /* of NIR. The largest useful ones of macOS have some ten thousand */
/* 'layout': where a fragment function finds its inputs. 'flat_on_screen': the inputs without perspective, for a vertex function */
static bool generate(nir_shader *nir, const struct pan_varying_layout *layout, uint32_t flat_on_screen, struct mali_function *out, char *err, size_t err_size) {
    const struct pan_model *model = pan_get_model(G57_GPU_ID, 0, 4, 0);
    if (!model) return refused(err, err_size, "Mesa does not know the G57");
    if (nir->info.stage == MESA_SHADER_COMPUTE && !nir->info.workgroup_size_variable) memcpy(out->group, nir->info.workgroup_size, sizeof(out->group));
    struct pan_compile_inputs inputs = {.arch = PAN_ARCH, .model = model, .varying_layout = layout};
    if (nir->info.stage == MESA_SHADER_VERTEX) {
        pan_varying_collect_formats(&out->varyings, nir, PAN_ARCH);
        pan_build_varying_layout_compact(&out->varyings, nir, PAN_ARCH);
        inputs.varying_layout = &out->varyings;
    }
    unsigned instructions = 0;
    nir_foreach_block(block, nir_shader_get_entrypoint(nir)) instructions += exec_list_length(&block->instr_list);
    if (instructions > MOST_INSTRUCTIONS) return snprintf(err, err_size, "%u instructions, which would take minutes and gigabytes to compile", instructions), false;
    mali_bindings_lower_late(nir);
    pan_postprocess_nir(nir, &inputs, &out->info);
    if (nir->info.stage == MESA_SHADER_VERTEX) NIR_PASS(_, nir, nir_inline_sysval, nir_intrinsic_load_noperspective_varyings_pan, flat_on_screen);
    if (!mali_bindings_finish(nir, &out->bindings, err, err_size)) return false;
    inputs.fau.reserved = out->bindings.registers;
    inputs.fau.promote_immediates = true;
    pan_shader_compile(nir, &inputs, &out->code, &out->info);
    if (!out->info.work_reg_count) return refused(err, err_size, "it needs more registers than the GPU has, and more memory in their place than makes sense");
    return true;
}

bool mali_finish(nir_shader *nir, struct mali_function *out, char *err, size_t err_size) {
    prepare(nir);
    const bool ok = generate(nir, NULL, 0, out, err, err_size);
    ralloc_free(nir);
    return ok;
}

bool mali_compile(const struct mali_source *s, const struct mali_air_cs_config *shape, struct mali_function *out, char *err, size_t err_size) {
    nir_shader *nir = mali_to_nir(s, NULL, shape, 0, out, err, err_size);
    return nir && mali_finish(nir, out, err, err_size);
}

static bool one_kernel(const struct mali_source *s, const struct mf_air_stage_input *stage_input, unsigned most, struct mali_function *out, char *err, size_t err_size) {
    struct mf_air_varyings *v = calloc(1, sizeof(*v));
    if (!v) return refused(err, err_size, "no memory");
    if (stage_input) v->stage_input = *stage_input;
    nir_shader *nir = mali_to_nir(s, v, NULL, most, out, err, err_size);
    free(v);
    if (!nir) return false;
    if (nir->info.stage != MESA_SHADER_COMPUTE) return ralloc_free(nir), refused(err, err_size, "not a kernel");
    return mali_finish(nir, out, err, err_size);
}
bool mali_compile_kernel(const struct mali_source *s, const struct mf_air_stage_input *stage_input, unsigned max_threads, const uint16_t required[3],
                         struct mali_function out[2], unsigned *functions, uint16_t *most, uint16_t *plain, char *err, size_t err_size) {
    *functions = 0;
    if (!one_kernel(s, stage_input, 0, &out[0], err, err_size)) return false;
    *functions = 1;
    const unsigned has = out[0].info.work_reg_count <= 32 ? MALI_MOST_THREADS : MALI_MOST_THREADS / 2;
    const uint64_t exactly = required ? (uint64_t)required[0] * required[1] * required[2] : 0;
    uint64_t wants = out[0].air.max_threads;
    if (max_threads && (!wants || max_threads < wants)) wants = max_threads;
    if (exactly && wants && exactly > wants) return refused(err, err_size, "the required size of a group has more threads than the function allows");
    if (exactly) wants = exactly;
    if (wants > MALI_MOST_COMBINED) return snprintf(err, err_size, "%llu threads in a group, and the GPU can do %u", (unsigned long long)wants, MALI_MOST_COMBINED), false;
    *most = wants ? wants : has, *plain = MIN2(*most, has);
    if (*most <= has) return true;
    if (!one_kernel(s, stage_input, *most, &out[1], err, err_size)) return false;
    *functions = 2;
    return true;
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
/* The second colour of a fragment is only for equations that take it, and the hardware has none of these. nir_lower_blend expects four channels */
static bool second_color(nir_builder *b, nir_intrinsic_instr *in, void *blends) {
    if (in->intrinsic != nir_intrinsic_store_output || !nir_intrinsic_io_semantics(in).dual_source_blend_index) return false;
    b->cursor = nir_before_instr(&in->instr);
    if (*(const bool *)blends) nir_src_rewrite(&in->src[0], nir_pad_vector_imm_int(b, in->src[0].ssa, 0, 4)), in->num_components = 4;
    else nir_instr_remove(&in->instr);
    return true;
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
    NIR_PASS(_, nir, nir_shader_intrinsics_pass, second_color, nir_metadata_control_flow, &any);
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
    nir_shader *v = mali_to_nir(vertex, names, NULL, 0, v_out, err, err_size), *f = NULL;
    bool ok = v;
    if (ok && fragment) ok = f = mali_to_nir(fragment, names, NULL, 0, f_out, err, err_size);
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
