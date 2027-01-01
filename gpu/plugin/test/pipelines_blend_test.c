/* SPDX-License-Identifier: MIT */
/* Two colours of one fragment in a blend. Without a GPU: the function's colours are constants (shaders/second_color.ll) and what the target had before is put in
 * here, so that the compiler itself works out the colour that is written. It has to be the one that Metal describes. Then the whole way to Mali code. */
#include "mali_compile.c" /* for the steps between AIR and code */

#include <math.h>

#include "check.h"
#include "compiler/glsl_types.h"
#include "pipelines_air.h"

static const float OLD[4] = {0.5f, 1, 0.25f, 0.25f}, FIRST[4] = {0.5f, 0.25f, 0.125f, 0.75f}, SECOND[4] = {0.25f, 0.5f, 1, 0.5f};
static struct air air;
struct found { float color[4]; unsigned stores, seconds, bits; bool constant; float x; };

/* What is only known on the GPU */
static bool given(nir_builder *b, nir_intrinsic_instr *in, void *found) {
    nir_def *v;
    b->cursor = nir_before_instr(&in->instr);
    if (in->intrinsic == nir_intrinsic_load_output) v = nir_f2fN(b, nir_imm_vec4(b, OLD[0], OLD[1], OLD[2], OLD[3]), in->def.bit_size);
    else if (in->intrinsic == nir_intrinsic_load_frag_coord || in->intrinsic == nir_intrinsic_load_frag_coord_xy || in->intrinsic == nir_intrinsic_load_input || in->intrinsic == nir_intrinsic_load_pixel_coord)
        v = in->def.bit_size == 16 ? nir_imm_intN_t(b, (int)((struct found *)found)->x, 16) : nir_imm_float(b, ((struct found *)found)->x), v = nir_replicate(b, v, in->def.num_components);
    else return false;
    return nir_def_replace(&in->def, v), true;
}
static bool look(nir_builder *b, nir_intrinsic_instr *in, void *found) {
    struct found *f = found;
    (void)b;
    if (in->intrinsic != nir_intrinsic_store_output || nir_intrinsic_io_semantics(in).location != FRAG_RESULT_DATA0) return false;
    f->seconds += nir_intrinsic_io_semantics(in).dual_source_blend_index, f->stores++, f->bits = nir_src_bit_size(in->src[0]);
    f->constant = true;
    for (unsigned i = 0; i < in->num_components; i++) {
        const nir_scalar s = nir_scalar_resolved(in->src[0].ssa, i);
        if (!nir_scalar_is_const(s)) f->constant = false;
        else f->color[i] = (float)nir_scalar_as_float(s);
    }
    return false;
}
static struct mali_fixed fixed(enum pipe_format format, enum pipe_blendfactor source, enum pipe_blendfactor target) {
    return (struct mali_fixed){.samples = 1, .format = {format}, .blend = {{.blend_enable = source != PIPE_BLENDFACTOR_ONE || target != PIPE_BLENDFACTOR_ZERO, .rgb_func = PIPE_BLEND_ADD, .alpha_func = PIPE_BLEND_ADD,
        .rgb_src_factor = source, .alpha_src_factor = source, .rgb_dst_factor = target, .alpha_dst_factor = target, .color_mask = 15}}};
}
static struct found blended(const char *name, const struct mali_fixed *how, float x) {
    struct found f = {.x = x};
    struct mali_function out;
    struct mf_air_varyings names = {0};
    char err[400] = "";
    nir_shader *nir = mali_to_nir(&(struct mali_source){.air = air.data, .size = air.size, .name = name}, &names, NULL, 0, &out, err, sizeof(err));
    CHECK(nir, "%s: %s", name, err);
    if (!nir) return f;
    prepare(nir), blend_in_code(nir, how);
    nir_shader_intrinsics_pass(nir, given, nir_metadata_none, &f);
    bool more = true;
    while (more) {
        more = false;
        NIR_PASS(more, nir, nir_lower_vars_to_ssa);
        NIR_PASS(more, nir, nir_opt_constant_folding);
        NIR_PASS(more, nir, nir_opt_copy_prop);
        NIR_PASS(more, nir, nir_opt_algebraic);
        NIR_PASS(more, nir, nir_opt_dead_cf);
        NIR_PASS(more, nir, nir_opt_remove_phis);
        NIR_PASS(more, nir, nir_opt_dce);
    }
    nir_shader_intrinsics_pass(nir, look, nir_metadata_all, &f);
    ralloc_free(nir);
    return f;
}

static void colors(const char *name, float x, const float first[4], const float second[4], unsigned channels) {
    static const struct { enum pipe_blendfactor source, target; } HOW[] = {
        {PIPE_BLENDFACTOR_SRC1_COLOR, PIPE_BLENDFACTOR_ZERO}, {PIPE_BLENDFACTOR_ONE, PIPE_BLENDFACTOR_SRC1_COLOR}, {PIPE_BLENDFACTOR_ONE, PIPE_BLENDFACTOR_INV_SRC1_COLOR},
        {PIPE_BLENDFACTOR_SRC1_ALPHA, PIPE_BLENDFACTOR_INV_SRC1_ALPHA}, {PIPE_BLENDFACTOR_ZERO, PIPE_BLENDFACTOR_SRC1_ALPHA}};
    for (unsigned h = 0; h < ARRAY_SIZE(HOW); h++) {
        const struct mali_fixed how = fixed(PIPE_FORMAT_R16G16B16A16_FLOAT, HOW[h].source, HOW[h].target);
        const struct found f = blended(name, &how, x);
        CHECK(f.stores == 1 && !f.seconds && f.constant, "%s %u: %u stores, %u of a second colour", name, h, f.stores, f.seconds);
        for (unsigned i = 0; i < 4; i++) {
            const bool alpha = HOW[h].source == PIPE_BLENDFACTOR_SRC1_ALPHA || HOW[h].target == PIPE_BLENDFACTOR_SRC1_ALPHA;
            if ((alpha ? 3 : i) >= channels) continue; /* a channel that the function doesn't give */
            const float s = second[i], a = second[3], factor[2][5] = {{s, 1, 1, a, 0}, {0, s, 1 - s, 1 - a, a}};
            const float want = first[i] * factor[0][h] + OLD[i] * factor[1][h];
            CHECK(fabsf(f.color[i] - want) < 1e-6f, "%s, equation %u, channel %u: %g and not %g", name, h, i, f.color[i], want);
        }
    }
    /* nobody takes the second one */
    const struct mali_fixed plain[] = {fixed(PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_BLENDFACTOR_ONE, PIPE_BLENDFACTOR_ZERO), fixed(PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_BLENDFACTOR_SRC_ALPHA, PIPE_BLENDFACTOR_INV_SRC_ALPHA)};
    for (unsigned h = 0; h < 2; h++) {
        const struct found f = blended(name, &plain[h], x);
        CHECK(f.stores == 1 && !f.seconds && f.constant && !memcmp(f.color, first, 16), "%s without: %u stores, %u of a second colour, %g", name, f.stores, f.seconds, f.color[0]);
    }
}

/* To code, for all kinds of targets */
static void code(const char *name) {
    const struct air corner = air_of_file("corner");
    static const enum pipe_format FORMAT[] = {PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_FORMAT_B8G8R8A8_SRGB, PIPE_FORMAT_R16G16B16A16_FLOAT, PIPE_FORMAT_R32G32B32A32_FLOAT, PIPE_FORMAT_R8_UNORM};
    for (unsigned k = 0; k < 3 * ARRAY_SIZE(FORMAT); k++) {
        struct mali_fixed how = k % 3 ? fixed(FORMAT[k / 3], PIPE_BLENDFACTOR_ONE, k % 3 == 1 ? PIPE_BLENDFACTOR_INV_SRC1_COLOR : PIPE_BLENDFACTOR_ONE) : fixed(FORMAT[k / 3], PIPE_BLENDFACTOR_ONE, PIPE_BLENDFACTOR_ZERO);
        static struct mali_function v, f;
        char err[400] = "";
        const bool ok = mali_compile_pair(&(struct mali_source){.air = corner.data, .size = corner.size, .name = "corner"}, &(struct mali_source){.air = air.data, .size = air.size, .name = name}, &how, 0, &v, &f, err, sizeof(err));
        CHECK(ok && f.code.size && f.info.bifrost.blend_src1_type == nir_type_invalid, "%s, %u: %s", name, k, err);
        util_dynarray_fini(&v.code), util_dynarray_fini(&f.code);
    }
    free(corner.data);
}
static void refusals(const char *name) {
    struct mali_function out;
    struct mf_air_varyings names = {0};
    char err[400] = "";
    CHECK(!mali_to_nir(&(struct mali_source){.air = air.data, .size = air.size, .name = name}, &names, NULL, 0, &out, err, sizeof(err)) && strstr(err, "unsupported index"), "%s: %s", name, err);
}

int main(void) {
    glsl_type_singleton_init_or_ref();
    air = air_of_file("second_color");
    static const char *const NAME[] = {"float_half", "half_float", "second_first", "float_three"};
    for (unsigned i = 0; i < 4; i++) colors(NAME[i], 0, FIRST, SECOND, i == 3 ? 3 : 4), code(NAME[i]);
    /* pixel 1 is at 1.5: both colours are multiplied by that, and right of 8 by its distance from there */
    colors("two_ways", 1, (const float[4]){0.75f, 0.375f, 0.1875f, 1.125f}, (const float[4]){0.375f, 0.75f, 1.5f, 0.75f}, 4);
    colors("two_ways", 9, (const float[4]){1.5f, 1.5f, 1.5f, 1.5f}, (const float[4]){0.1875f, 0.1875f, 0.1875f, 0.1875f}, 4);
    code("two_ways"), refusals("index_two"), refusals("other_target");
    free(air.data);
    return check_end("two colours in a blend");
}
