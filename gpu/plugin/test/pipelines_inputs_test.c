/* SPDX-License-Identifier: MIT */
/* All 31 attributes of a vertex function and of a kernel (shaders/attributes.ll). Without a GPU: what would come out of memory is replaced by a number that says
 * which attribute it is, and the compiler works out what each output is then. */
#include "mali_compile.c" /* for the steps between AIR and code */

#include "check.h"
#include "compiler/glsl_types.h"
#include "pipelines_air.h"

enum { KINDS = 8, X = 3, STRIDE = 128, OUT = 30, ORIGIN = 50 /* the address of the region */, FIRST = 3 };
static const struct { uint8_t channels; char type; uint8_t bits; } KIND[KINDS] = {{4, 'f', 32}, {3, 'f', 32}, {1, 'i', 32}, {2, 'i', 16}, {4, 'i', 8}, {1, 'f', 32}, {2, 'i', 32}, {1, 'i', 16}};
static struct air air;
struct found { uint32_t loaded, stored, twice; bool wrong; };

static uint32_t number(unsigned attribute, unsigned channel) { return 200 + 40 * attribute + channel; } /* not the same in any two, with 16 bits. Too much for 8 */
static uint32_t of_memory(uint64_t address) { return (uint32_t)(address >> 32) * 100000 + (uint32_t)address; } /* of buffer 'n' at n << 32 */

/* For the GPU an attribute is an entry of a table */
static bool load(nir_builder *b, nir_intrinsic_instr *in, void *found) {
    struct found *f = found;
    if (in->intrinsic != nir_intrinsic_load_input) return false;
    const unsigned handle = nir_intrinsic_base(in), i = handle & 0xffffff;
    CHECK(handle >> 24 == MALI_TABLE_ATTRIBUTE && i < 31 && nir_src_is_const(in->src[0]) && !nir_src_as_uint(in->src[0]), "handle %x", handle);
    f->twice |= f->loaded & 1u << i % 32, f->loaded |= 1u << i % 32;
    b->cursor = nir_before_instr(&in->instr);
    nir_def *v[4];
    for (unsigned c = 0; c < in->num_components; c++) {
        const uint32_t n = number(i, nir_intrinsic_component(in) + c);
        v[c] = KIND[i % KINDS].type == 'f' ? nir_imm_float(b, (float)n) : nir_imm_int(b, (int)n);
    }
    return nir_def_replace(&in->def, nir_vec(b, v, in->num_components)), true;
}
static bool store(nir_builder *b, nir_intrinsic_instr *in, void *found) {
    struct found *f = found;
    (void)b;
    if (in->intrinsic != nir_intrinsic_store_output || nir_intrinsic_io_semantics(in).location < VARYING_SLOT_VAR0) return false;
    const unsigned at = nir_intrinsic_io_semantics(in).location - VARYING_SLOT_VAR0;
    for (unsigned c = 0; c < in->num_components && at < 32; c++) {
        const nir_scalar s = nir_scalar_resolved(in->src[0].ssa, c);
        const unsigned i = util_bitcount(f->loaded) == 1 ? 30 : at, k = i % KINDS; /* 'last' has only one output */
        const uint32_t n = number(i, nir_intrinsic_component(in) + c);
        if (!nir_scalar_is_const(s)) CHECK(false, "output %u is not known", i);
        else if (KIND[k].type == 'f') CHECK(nir_scalar_as_float(s) == n, "output %u.%u: %g and not %u", i, c, nir_scalar_as_float(s), n);
        else CHECK(!(((uint32_t)nir_scalar_as_uint(s) ^ n) & BITFIELD_MASK(KIND[k].bits)), "output %u.%u: %u and not %u", i, c, (uint32_t)nir_scalar_as_uint(s), n);
    }
    if (at < 32) f->stored |= 1u << at;
    return false;
}
static void fold(nir_shader *nir) {
    for (bool more = true; more;) {
        more = false;
        NIR_PASS(more, nir, nir_opt_constant_folding);
        NIR_PASS(more, nir, nir_opt_copy_prop);
        NIR_PASS(more, nir, nir_opt_dce);
    }
}
static nir_shader *translated(const char *name, const struct mf_air_stage_input *inputs, struct mali_function *out, char *err, size_t size) {
    static struct mf_air_varyings names;
    memset(&names, 0, sizeof(names)), *err = 0;
    if (inputs) names.stage_input = *inputs;
    return mali_to_nir(&(struct mali_source){.air = air.data, .size = air.size, .name = name}, &names, NULL, 0, out, err, size);
}
static void vertex(const char *name, uint32_t used, unsigned outputs) {
    struct mali_function out;
    struct found f = {0};
    char err[400];
    nir_shader *nir = translated(name, NULL, &out, err, sizeof(err));
    CHECK(nir && out.air.vertex_input_mask == used, "%s: %s, attributes %x", name, err, out.air.vertex_input_mask);
    if (!nir) return;
    for (unsigned i = 0; i < 31; i++) CHECK(out.air.vertex_input_components[i] == (used >> i & 1 ? KIND[i % KINDS].channels : 0), "%u: %u channels", i, out.air.vertex_input_components[i]);
    prepare(nir), mali_bindings_lower_late(nir);
    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
    CHECK(nir->info.inputs_read == (uint64_t)used << VERT_ATTRIB_GENERIC0, "%llx", (unsigned long long)nir->info.inputs_read);
    nir_shader_intrinsics_pass(nir, load, nir_metadata_none, &f);
    CHECK(f.loaded == used && !f.twice, "%s reads %x and %x twice", name, f.loaded, f.twice);
    fold(nir), nir_shader_intrinsics_pass(nir, store, nir_metadata_all, &f);
    CHECK(f.stored == BITFIELD_MASK(outputs), "%s writes %x", name, f.stored);
    ralloc_free(nir);
    CHECK(mali_compile(&(struct mali_source){.air = air.data, .size = air.size, .name = name}, NULL, &out, err, sizeof(err)) && out.code.size, "%s: %s", name, err);
    util_dynarray_fini(&out.code);
}

/* A kernel reads its inputs from memory itself */
static bool address(nir_builder *b, nir_intrinsic_instr *in, void *unused) {
    (void)unused;
    b->cursor = nir_before_instr(&in->instr);
    if (in->intrinsic == nir_intrinsic_load_push_constant && in->def.bit_size == 64) return nir_def_replace(&in->def, nir_imm_int64(b, (int64_t)(nir_src_as_uint(in->src[0]) / 8) << 32)), true;
    if (in->intrinsic == nir_intrinsic_load_workgroup_id || in->intrinsic == nir_intrinsic_load_local_invocation_id || in->intrinsic == nir_intrinsic_load_local_invocation_index)
        return nir_def_replace(&in->def, nir_replicate(b, nir_imm_intN_t(b, in->intrinsic == nir_intrinsic_load_workgroup_id ? 0 : X, in->def.bit_size), in->def.num_components)), true;
    if (in->intrinsic == nir_intrinsic_load_push_constant && nir_src_as_uint(in->src[0]) == 4 * (MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_STAGE_ORIGIN))
        return nir_def_replace(&in->def, nir_imm_ivec2(b, 0, ORIGIN)), true;
    if (in->intrinsic == nir_intrinsic_load_push_constant) return nir_def_replace(&in->def, nir_replicate(b, nir_imm_int(b, 0), in->def.num_components)), true; /* first group 0, size 0 */
    return false;
}
static bool region(nir_builder *b, nir_intrinsic_instr *in, void *unused) { /* where it begins: the inputs' own addresses follow from that */
    (void)unused;
    if (in->intrinsic != nir_intrinsic_load_global_constant || !nir_src_is_const(in->src[0]) || nir_src_as_uint(in->src[0]) >> 32 != ORIGIN) return false;
    b->cursor = nir_before_instr(&in->instr);
    return nir_def_replace(&in->def, nir_imm_int(b, (uint32_t)nir_src_as_uint(in->src[0]) ? 1000 : FIRST)), true;
}
static bool memory(nir_builder *b, nir_intrinsic_instr *in, void *found) {
    struct found *f = found;
    if (in->intrinsic == nir_intrinsic_load_global || in->intrinsic == nir_intrinsic_load_global_constant) {
        CHECK(nir_src_is_const(in->src[0]) && in->def.bit_size == 32, "a load from somewhere");
        if (!nir_src_is_const(in->src[0])) return false;
        nir_def *v[4];
        b->cursor = nir_before_instr(&in->instr);
        for (unsigned c = 0; c < in->num_components; c++) v[c] = nir_imm_int(b, (int)of_memory(nir_src_as_uint(in->src[0]) + 4 * c));
        return nir_def_replace(&in->def, nir_vec(b, v, in->num_components)), true;
    }
    if (in->intrinsic != nir_intrinsic_store_global) return false;
    for (unsigned c = 0; c < in->num_components; c++) {
        const nir_scalar s = nir_scalar_resolved(in->src[0].ssa, c);
        const uint64_t at = nir_src_is_const(in->src[1]) ? nir_src_as_uint(in->src[1]) + 4 * c : 0;
        const unsigned i = (uint32_t)at / 4;
        const uint32_t want = of_memory((uint64_t)(i % 30) << 32 | (STRIDE * (X + FIRST) + 4 * i));
        CHECK(at >> 32 == OUT && i < 31 && nir_scalar_is_const(s) && nir_scalar_as_uint(s) == want, "input %u", i);
        f->stored |= 1u << i % 32;
    }
    return false;
}
static void kernel(const char *name, uint32_t used) {
    static struct mf_air_stage_input in;
    for (unsigned i = 0; i < 31; i++) in.attr[i].format = 36 /* UInt */, in.attr[i].buffer = i % 30, in.attr[i].offset = 4 * i, in.layout[i].stride = STRIDE, in.layout[i].step = 5 /* the thread's x */, in.layout[i].rate = 1;
    struct mali_function out[2];
    struct found f = {0};
    char err[400];
    nir_shader *nir = translated(name, &in, &out[0], err, sizeof(err));
    CHECK(nir, "%s: %s", name, err);
    if (!nir) return;
    fold(nir), nir_shader_intrinsics_pass(nir, address, nir_metadata_none, NULL);
    fold(nir), nir_shader_intrinsics_pass(nir, region, nir_metadata_none, NULL);
    fold(nir), nir_shader_intrinsics_pass(nir, memory, nir_metadata_none, &f);
    fold(nir), f.stored = 0, nir_shader_intrinsics_pass(nir, memory, nir_metadata_none, &f);
    CHECK(f.stored == used, "%s writes %x", name, f.stored);
    ralloc_free(nir);
    unsigned programs = 0;
    uint16_t most, plain;
    CHECK(mali_compile_kernel(&(struct mali_source){.air = air.data, .size = air.size, .name = name}, &in, 0, NULL, out, &programs, &most, &plain, err, sizeof(err)) && out[0].code.size, "%s: %s", name, err);
    for (unsigned i = 0; i < programs; i++) util_dynarray_fini(&out[i].code);
    CHECK(!translated("input_beyond", &in, &out[0], err, sizeof(err)) && strstr(err, "31"), "%s", err);
}

int main(void) {
    glsl_type_singleton_init_or_ref();
    air = air_of_file("attributes");
    struct mali_function out;
    char err[400];
    vertex("many", BITFIELD_MASK(31), 31), vertex("last", 1u << 30, 1);
    CHECK(!translated("beyond", NULL, &out, err, sizeof(err)) && strstr(err, "attribute(31)"), "%s", err);
    kernel("many_inputs", BITFIELD_MASK(31)), kernel("last_input", 1u << 30);
    free(air.data);
    return check_end("31 attributes");
}
