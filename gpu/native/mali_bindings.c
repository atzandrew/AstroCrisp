/* SPDX-License-Identifier: MIT */
#include "mali_bindings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "air2nir.h"
#include "compiler/nir/nir_builder.h"
#include "mali_compile.h"
#include "panfrost/compiler/pan_nir.h"

/* The rest is for the parameters, what the GPU's compiler asks for, and constants that it puts there itself */
_Static_assert(MF_AIR_TEXTURE_WORD == MALI_WORD_TEXTURE && MF_AIR_SAMPLER_WORD == MALI_WORD_SAMPLER, "the translator counts in the same words");
enum { SLOT_WORDS = 88, MOST_WORDS = 120, PAIR = MALI_WORDS, PAIRS = 32, ALL_WORDS = PAIR + 2 * PAIRS };

struct state {
    struct mali_bindings *out;
    BITSET_DECLARE(used, MALI_WORDS);
    uint16_t place[MALI_WORDS]; /* 1 + the word in memory; 0: in a register */
    struct { uint16_t at, words, place; } array[16]; /* slots that are chosen while the function runs: one after the other in memory */
    unsigned arrays;
    bool bad;
};

static nir_def *word(nir_builder *b, unsigned at, unsigned n, unsigned bits) {
    return nir_load_push_constant(b, n, bits, nir_imm_int(b, 4 * (int)at), .align_mul = 8, .align_offset = 4 * (at % 2));
}
static nir_def *slot(nir_builder *b, struct state *s, unsigned at, unsigned bits) {
    if (!s->place[at]) return word(b, at, 1, bits);
    const unsigned offset = 4 * (s->place[at] - 1);
    return nir_load_global_constant(b, 1, bits, nir_iadd_imm(b, word(b, MALI_WORD_MORE, 1, 64), offset), .align_mul = 8,
                                    .align_offset = offset % 8, .access = ACCESS_NON_WRITEABLE | ACCESS_CAN_REORDER);
}

/* One of 'words' slots from 'at' on */
static nir_def *chosen_slot(nir_builder *b, struct state *s, unsigned at, unsigned words, nir_def *offset) {
    unsigned i = 0;
    while (i < s->arrays && (s->array[i].at != at || s->array[i].words != words)) i++;
    assert(i < s->arrays);
    nir_def *const from = nir_iadd_imm(b, word(b, MALI_WORD_MORE, 1, 64), 4 * s->array[i].place);
    return nir_load_global_constant(b, 1, 32, nir_iadd(b, from, nir_u2u64(b, offset)), .align_mul = 4, .access = ACCESS_NON_WRITEABLE | ACCESS_CAN_REORDER);
}
static void mark_array(struct state *s, unsigned at, unsigned words) {
    for (unsigned i = 0; i < s->arrays; i++)
        if (s->array[i].at == at && s->array[i].words == words) return;
    if (s->arrays == ARRAY_SIZE(s->array)) s->bad = true;
    else s->array[s->arrays].at = at, s->array[s->arrays++].words = words;
}

/* An image with a number becomes one with a handle, or back. The two kinds keep the type of their values in different places */
static void swap_image(nir_intrinsic_instr *in, bool handle) {
    switch (in->intrinsic) {
    case nir_intrinsic_image_store: case nir_intrinsic_bindless_image_store: {
        const nir_alu_type type = nir_intrinsic_src_type(in);
        in->intrinsic = handle ? nir_intrinsic_bindless_image_store : nir_intrinsic_image_store;
        if (!handle) nir_intrinsic_set_range_base(in, 0);
        nir_intrinsic_set_src_type(in, type);
        break;
    }
    case nir_intrinsic_image_load: case nir_intrinsic_bindless_image_load: {
        const nir_alu_type type = nir_intrinsic_dest_type(in);
        in->intrinsic = handle ? nir_intrinsic_bindless_image_load : nir_intrinsic_image_load;
        if (!handle) nir_intrinsic_set_range_base(in, 0);
        nir_intrinsic_set_dest_type(in, type);
        break;
    }
    default: in->intrinsic = handle ? nir_intrinsic_bindless_image_size : nir_intrinsic_image_size;
    }
}

/* The slots of an instruction: in a first run to mark them, in a second to replace them */
static bool each(nir_builder *b, nir_instr *instr, struct state *s, bool replace) {
    b->cursor = nir_before_instr(instr);
    if (instr->type == nir_instr_type_tex) {
        nir_tex_instr *t = nir_instr_as_tex(instr);
        const bool samples = nir_tex_instr_need_sampler(t);
        if (nir_tex_instr_src_index(t, nir_tex_src_texture_handle) < 0) {
            const unsigned at = MALI_WORD_TEXTURE + t->texture_index;
            if (at >= MALI_WORD_SAMPLER) return s->bad = true, false;
            BITSET_SET(s->used, at);
            if (replace) nir_tex_instr_add_src(t, nir_tex_src_texture_handle, slot(b, s, at, 32));
        } else if (replace) t->texture_non_uniform = true;
        if (nir_tex_instr_src_index(t, nir_tex_src_sampler_handle) < 0) {
            const unsigned at = MALI_WORD_SAMPLER + t->sampler_index;
            if (samples && at >= MALI_WORD_SYSTEM) return s->bad = true, false;
            if (samples) BITSET_SET(s->used, at);
            /* one to read texels without a sampler, the first in the table. It has to have .mip = 1: else the hardware reads level 0 */
            if (replace) nir_tex_instr_add_src(t, nir_tex_src_sampler_handle, samples ? slot(b, s, at, 32) : nir_imm_int(b, MALI_HANDLE(MALI_TABLE_SAMPLER, 0)));
        } else if (replace) t->sampler_non_uniform = true;
        if (replace) t->texture_index = t->sampler_index = 0;
        return replace;
    }
    if (instr->type != nir_instr_type_intrinsic) return false;
    nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
    if (in->intrinsic == nir_intrinsic_load_push_constant) { /* the translator's: a buffer's address, or a handle of an array */
        unsigned at = nir_intrinsic_base(in) / 4;
        if (at >= MALI_WORD_TEXTURE) {
            const unsigned words = nir_intrinsic_range(in) / 4;
            if (at + words > MALI_WORD_SYSTEM || (at < MALI_WORD_SAMPLER && at + words > MALI_WORD_SAMPLER)) return s->bad = true, false;
            if (nir_src_is_const(in->src[0])) {
                at += nir_src_as_uint(in->src[0]) / 4;
                BITSET_SET(s->used, at);
                if (replace) nir_def_replace(&in->def, slot(b, s, at, 32));
            } else if (!replace) mark_array(s, at, words);
            else nir_def_replace(&in->def, chosen_slot(b, s, at, words, in->src[0].ssa));
            return replace;
        }
        if (at >= MALI_WORD_MORE) return s->bad = true, false;
        BITSET_SET(s->used, at), BITSET_SET(s->used, at + 1);
        if (replace) nir_def_replace(&in->def, slot(b, s, at, 64));
        return replace;
    }
    bool own = false; /* with a number */
    unsigned level_at = 0;
    switch (in->intrinsic) {
    case nir_intrinsic_image_store: own = true; FALLTHROUGH;
    case nir_intrinsic_bindless_image_store: level_at = 4; break;
    case nir_intrinsic_image_load: own = true; FALLTHROUGH;
    case nir_intrinsic_bindless_image_load: level_at = 3; break;
    case nir_intrinsic_image_size: own = true; FALLTHROUGH;
    case nir_intrinsic_bindless_image_size: level_at = 1; break;
    default: break;
    }
    if (level_at) {
        nir_def *handle = in->src[0].ssa;
        if (own) {
            if (!nir_src_is_const(in->src[0]) || nir_src_as_uint(in->src[0]) >= MALI_WORD_SAMPLER - MALI_WORD_TEXTURE) return s->bad = true, false;
            const unsigned at = MALI_WORD_TEXTURE + nir_src_as_uint(in->src[0]);
            BITSET_SET(s->used, at);
            if (replace) handle = slot(b, s, at, 32);
        }
        if (!replace) return false;
        if (level_at == 1 && nir_intrinsic_image_dim(in) == GLSL_SAMPLER_DIM_BUF) { /* how many texels: a word for each entry of the table */
            nir_def *at = nir_imul_imm(b, nir_u2u64(b, nir_iand_imm(b, handle, 0xffffff)), 4);
            nir_def_replace(&in->def, nir_load_global_constant(b, 1, 32, nir_iadd(b, word(b, MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_TEXELS, 1, 64), at), .align_mul = 4,
                                                               .access = ACCESS_NON_WRITEABLE | ACCESS_CAN_REORDER));
            return true;
        }
        nir_src *level = &in->src[level_at];
        const bool one = own && nir_src_is_const(*level);
        if (own) swap_image(in, true);
        nir_src_rewrite(&in->src[0], nir_iadd(b, handle, nir_iadd_imm(b, level->ssa, 1)));
        nir_src_rewrite(level, nir_imm_int(b, 0));
        if (!one) nir_intrinsic_set_access(in, nir_intrinsic_access(in) | ACCESS_NON_UNIFORM);
        return true;
    }
    return false;
}
static bool mark(nir_builder *b, nir_instr *instr, void *s) { return each(b, instr, s, false); }
static bool replace(nir_builder *b, nir_instr *instr, void *s) { return each(b, instr, s, true); }

bool mali_bindings_lower(nir_shader *nir, struct mali_bindings *out, char *err, size_t err_size) {
    struct state s = {.out = out};
    memset(out, 0, sizeof(*out));
    NIR_PASS(_, nir, nir_opt_constant_folding);
    NIR_PASS(_, nir, nir_opt_dce);
    nir_shader_instructions_pass(nir, mark, nir_metadata_all, &s);
    unsigned words = 0;
    /* first come, first served: a pair of handles is worth as much as an address */
    for (unsigned i = 0; i < MALI_WORD_SYSTEM && !s.bad; i++) {
        if (!BITSET_TEST(s.used, i)) continue;
        const unsigned n = i < MALI_WORD_MORE ? 2 : 1;
        if (words + n > SLOT_WORDS) {
            if (n == 2) out->more = align(out->more, 2);
            for (unsigned k = 0; k < n; k++) s.place[i + k] = ++out->more, out->in_memory[out->more - 1] = i + k;
        } else words += n;
        i += n - 1;
    }
    for (unsigned i = 0; i < s.arrays; i++) {
        if (out->more + s.array[i].words > ARRAY_SIZE(out->in_memory)) { s.bad = true; break; }
        s.array[i].place = out->more;
        for (unsigned k = 0; k < s.array[i].words; k++) out->in_memory[out->more++] = s.array[i].at + k;
    }
    if (!s.bad) NIR_PASS(_, nir, nir_shader_instructions_pass, replace, nir_metadata_control_flow, &s);
    if (s.bad) {
        snprintf(err, err_size, "a slot that Metal does not have");
        return false;
    }
    /* The hardware takes the handle of one thread for all sixteen: go through the different ones. Only where they can differ */
    const enum nir_lower_non_uniform_access_type kinds =
        nir_lower_non_uniform_texture_access | nir_lower_non_uniform_texture_query | nir_lower_non_uniform_image_access | nir_lower_non_uniform_image_query;
    if (nir_has_non_uniform_access(nir, kinds)) {
        NIR_PASS(_, nir, nir_opt_non_uniform_access);
        const struct nir_lower_non_uniform_access_options options = {.types = kinds};
        NIR_PASS(_, nir, nir_lower_non_uniform_access, &options);
    }
    return true;
}

/* ---- what comes with a dispatch ---- */

struct dispatch { const uint16_t *fixed; bool combined; };
static nir_def *system_words(nir_builder *b, unsigned value, unsigned first, unsigned n) { return word(b, MALI_WORD_SYSTEM + 4 * value + first, n, 32); }
static nir_def *three(nir_builder *b, const struct dispatch *d, unsigned value) {
    return d->fixed ? nir_imm_ivec3(b, d->fixed[0], d->fixed[1], d->fixed[2]) : system_words(b, value, 0, 3);
}
/* The place in the group of thread 'i' of a combined group: below 1,024, so a division of floats is exact enough, and much shorter than one of integers */
static nir_def *place(nir_builder *b, nir_def *i) {
    nir_def *size = system_words(b, MALI_SYSTEM_GROUP_SIZE, 0, 3), *rest[2];
    for (int k = 0; k < 2; k++) {
        nir_def *n = nir_channel(b, size, k);
        nir_def *row = nir_f2u32(b, nir_fmul(b, nir_fadd_imm(b, nir_u2f32(b, i), 0.5), nir_frcp(b, nir_u2f32(b, n))));
        rest[k] = nir_isub(b, i, nir_imul(b, row, n)), i = row;
    }
    return nir_vec3(b, rest[0], rest[1], i);
}
static bool from_dispatch(nir_builder *b, nir_intrinsic_instr *in, void *data) {
    const struct dispatch *d = data;
    b->cursor = nir_before_instr(&in->instr);
    nir_def *v;
    switch (in->intrinsic) {
    case nir_intrinsic_load_ubo: {
        if (!nir_src_is_const(in->src[0]) || nir_src_as_uint(in->src[0]) != MF_AIR_IB_PARAM_UBO || !nir_src_is_const(in->src[1])) return false;
        const unsigned at = nir_src_as_uint(in->src[1]), n = in->def.num_components;
        if (at >= MF_AIR_TG_PARAM_OFF && at < MF_AIR_TG_PARAM_OFF + 4 * MF_AIR_MAX_TG_BUFFERS) v = word(b, MALI_WORD_THREADGROUP + (at - MF_AIR_TG_PARAM_OFF) / 4, 1, 32);
        else if (at >= MF_AIR_GROUP_PARAM_OFF && at < MF_AIR_GROUP_PARAM_OFF + 12)
            v = nir_channels(b, three(b, d, MALI_SYSTEM_GROUP_SIZE), nir_component_mask(n) << (at - MF_AIR_GROUP_PARAM_OFF) / 4);
        else if (at >= MF_AIR_WHOLE_GROUP_PARAM_OFF && at < MF_AIR_WHOLE_GROUP_PARAM_OFF + 12)
            v = nir_channels(b, three(b, d, MALI_SYSTEM_WHOLE_GROUP), nir_component_mask(n) << (at - MF_AIR_WHOLE_GROUP_PARAM_OFF) / 4);
        else if (at == MF_AIR_STAGE_ORIGIN_PARAM_OFF && n == 2) v = system_words(b, MALI_SYSTEM_STAGE_ORIGIN, 0, 2);
        else return false;
        break;
    }
    case nir_intrinsic_load_workgroup_id:
        if (d->fixed) return false;
        b->cursor = nir_after_instr(&in->instr);
        v = nir_iadd(b, &in->def, nir_u2uN(b, system_words(b, MALI_SYSTEM_FIRST_GROUP, 0, 3), in->def.bit_size));
        return nir_def_rewrite_uses_after(&in->def, v), true;
    case nir_intrinsic_load_global_invocation_id:
        if (d->fixed) return false;
        v = nir_imul(b, nir_iadd(b, nir_load_workgroup_id(b), system_words(b, MALI_SYSTEM_FIRST_GROUP, 0, 3)), system_words(b, MALI_SYSTEM_WHOLE_GROUP, 0, 3));
        v = nir_iadd(b, v, d->combined ? place(b, nir_load_local_invocation_index(b)) : nir_load_local_invocation_id(b));
        break;
    case nir_intrinsic_load_local_invocation_id:
        if (!d->combined) return false;
        v = place(b, nir_load_local_invocation_index(b));
        break;
    case nir_intrinsic_load_workgroup_size:
        v = three(b, d, MALI_SYSTEM_GROUP_SIZE);
        break;
    case nir_intrinsic_load_num_subgroups:
        v = d->fixed ? nir_imm_int(b, DIV_ROUND_UP(d->fixed[0] * d->fixed[1] * d->fixed[2], 16)) : nir_ushr_imm(b, nir_iadd_imm(b, system_words(b, MALI_SYSTEM_GROUP_SIZE, 3, 1), 15), 4);
        break;
    default:
        return false;
    }
    nir_def_replace(&in->def, nir_u2uN(b, v, in->def.bit_size));
    return true;
}
void mali_bindings_drawn(nir_builder *b, nir_def *v[3]) {
    v[0] = word(b, MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_DRAWN, 1, 64), v[1] = system_words(b, MALI_SYSTEM_DRAWN, 2, 1), v[2] = system_words(b, MALI_SYSTEM_DRAWN, 3, 1);
}
nir_def *mali_bindings_threads(nir_builder *b) { return system_words(b, MALI_SYSTEM_GROUP_SIZE, 3, 1); }
void mali_bindings_lower_dispatch(nir_shader *nir, const uint16_t *fixed, bool combined) {
    struct dispatch d = {fixed, combined};
    NIR_PASS(_, nir, nir_shader_intrinsics_pass, from_dispatch, nir_metadata_control_flow, &d);
}

/* ---- what a function does with what is bound ---- */

/* Which of the bound buffers an address may come from: bits for each value, until nothing changes any more */
struct origin { uint32_t *of; bool changed; };
static bool add_origin(nir_src *src, void *data) { return *(uint32_t *)((void **)data)[1] |= ((struct origin *)((void **)data)[0])->of[src->ssa->index], true; }
static uint32_t origins(struct origin *o, nir_instr *instr) {
    uint32_t all = 0;
    nir_foreach_src(instr, add_origin, (void *[]){o, &all});
    return all;
}
void mali_bindings_uses(nir_shader *nir, struct mali_uses *uses) {
    memset(uses, 0, sizeof(*uses));
    nir_function_impl *impl = nir_shader_get_entrypoint(nir);
    nir_index_ssa_defs(impl);
    struct origin o = {calloc(impl->ssa_alloc + 1, 4), true};
    if (!o.of) { /* then everything is used */
        memset(uses, 0xff, sizeof(*uses)), uses->argument_buffers = true;
        return;
    }
    while (o.changed) {
        o.changed = false;
        nir_foreach_block(block, impl) nir_foreach_instr(instr, block) {
            nir_def *def = nir_instr_def(instr);
            if (!def) continue;
            nir_intrinsic_instr *in = instr->type == nir_instr_type_intrinsic ? nir_instr_as_intrinsic(instr) : NULL;
            const uint32_t is = in && in->intrinsic == nir_intrinsic_load_push_constant ? 1u << nir_intrinsic_base(in) / 8 % 32
                              : instr->type == nir_instr_type_alu || instr->type == nir_instr_type_phi ? origins(&o, instr) : 0;
            if (is & ~o.of[def->index]) o.of[def->index] |= is, o.changed = true;
        }
    }
    nir_foreach_block(block, impl) nir_foreach_instr(instr, block) {
        if (instr->type == nir_instr_type_tex) {
            nir_tex_instr *t = nir_instr_as_tex(instr);
            if (nir_tex_instr_src_index(t, nir_tex_src_texture_handle) >= 0) uses->argument_buffers = true;
            else if (t->texture_index < 128) uses->texture_read[t->texture_index / 64] |= BITFIELD64_BIT(t->texture_index % 64);
            if (nir_tex_instr_need_sampler(t) && nir_tex_instr_src_index(t, nir_tex_src_sampler_handle) < 0 && t->sampler_index < 32) uses->samplers |= 1u << t->sampler_index;
        }
        if (instr->type != nir_instr_type_intrinsic) continue;
        nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
        int address = -1;
        bool reads = false, writes = false;
        switch (in->intrinsic) {
        case nir_intrinsic_load_push_constant: continue;
        case nir_intrinsic_load_global: case nir_intrinsic_load_global_constant: address = 0, reads = true; break;
        case nir_intrinsic_store_global: address = 1, writes = true; break;
        case nir_intrinsic_global_atomic: case nir_intrinsic_global_atomic_swap: address = 0, reads = writes = true; break;
        case nir_intrinsic_image_store: case nir_intrinsic_image_load: case nir_intrinsic_image_size:
            if (nir_src_is_const(in->src[0]) && nir_src_as_uint(in->src[0]) < 128) {
                const unsigned at = nir_src_as_uint(in->src[0]);
                (in->intrinsic == nir_intrinsic_image_store ? uses->texture_written : uses->texture_read)[at / 64] |= BITFIELD64_BIT(at % 64);
            }
            break;
        case nir_intrinsic_bindless_image_store: case nir_intrinsic_bindless_image_load: case nir_intrinsic_bindless_image_size: uses->argument_buffers = true; break;
        default: break;
        }
        uint32_t other = 0; /* an address that goes somewhere else: into memory, or into a variable */
        for (unsigned i = 0; i < nir_intrinsic_infos[in->intrinsic].num_srcs; i++)
            if ((int)i != address) other |= o.of[in->src[i].ssa->index];
        uses->buffer_read |= other, uses->buffer_written |= other;
        if (address < 0) continue;
        const uint32_t of = o.of[in->src[address].ssa->index];
        if (!of) uses->argument_buffers = true;
        if (reads) uses->buffer_read |= of;
        if (writes) uses->buffer_written |= of;
    }
    free(o.of);
}

static bool late(nir_builder *b, nir_intrinsic_instr *in, void *data) {
    b->cursor = nir_before_instr(&in->instr);
    switch (in->intrinsic) {
    case nir_intrinsic_bindless_image_store: /* for the GPU's compiler every image has a handle, under the plain name */
    case nir_intrinsic_bindless_image_load:
    case nir_intrinsic_bindless_image_size:
        swap_image(in, false);
        return true;
    case nir_intrinsic_load_ubo: /* the parameter block: mali_air_prepare_nir gave it number 0. Any other number is a handle */
        if (!nir_src_is_const(in->src[0]) || nir_src_as_uint(in->src[0])) return false;
        nir_def_replace(&in->def, word(b, MALI_WORD_PARAMETER + nir_src_as_uint(in->src[1]) / 4, in->def.num_components, in->def.bit_size));
        return true;
    case nir_intrinsic_load_input:
        if (b->shader->info.stage != MESA_SHADER_VERTEX) return false;
        nir_intrinsic_set_base(in, MALI_HANDLE(MALI_TABLE_ATTRIBUTE, nir_intrinsic_io_semantics(in).location - VERT_ATTRIB_GENERIC0)); /* [[attribute(n)]] */
        return true;
    default:
        return false;
    }
}
void mali_bindings_lower_late(nir_shader *nir) { NIR_PASS(_, nir, nir_shader_intrinsics_pass, late, nir_metadata_control_flow, NULL); }

static bool system_value(nir_builder *b, nir_intrinsic_instr *in, void *data) {
    unsigned at = 0;
    switch (in->intrinsic) {
    case nir_intrinsic_load_workgroup_size:
        if (b->shader->info.workgroup_size_variable) { at = 4 * MALI_SYSTEM_GROUP_SIZE; break; }
        b->cursor = nir_before_instr(&in->instr);
        const uint16_t *const size = b->shader->info.workgroup_size;
        nir_def_replace(&in->def, nir_u2uN(b, nir_imm_ivec3(b, size[0], size[1], size[2]), in->def.bit_size));
        return true;
#define S(name, value, k) case nir_intrinsic_load_##name: at = 4 * MALI_SYSTEM_##value + k; break
    S(blend_const_color_rgba, BLEND_CONSTANT, 0);
    S(first_vertex, VERTEX, 1);
    S(base_instance, VERTEX, 2);
    S(draw_id, VERTEX, 3);
    S(num_vertices, VERTICES, 0);
    S(num_workgroups, GROUPS, 0);
    S(sample_positions_pan, SAMPLES, 0);
    S(multisampled_pan, SAMPLES, 2);
    S(viewport_scale, VIEWPORT_SCALE, 0);
    S(viewport_offset, VIEWPORT_OFFSET, 0);
#undef S
    case nir_intrinsic_load_rt_conversion_pan:
        at = 4 * (nir_alu_type_get_type_size(nir_intrinsic_src_type(in)) == 16 ? MALI_SYSTEM_CONVERSION_16 : MALI_SYSTEM_CONVERSION_32) + nir_intrinsic_base(in);
        break;
    default:
        return false;
    }
    b->cursor = nir_before_instr(&in->instr);
    nir_def *v = in->def.bit_size == 1 ? nir_ine_imm(b, word(b, MALI_WORD_SYSTEM + at, 1, 32), 0) : word(b, MALI_WORD_SYSTEM + at, in->def.num_components, in->def.bit_size);
    nir_def_replace(&in->def, v);
    return true;
}

static int push_word(nir_scalar v) { /* the word of the table that 'v' is, or -1 */
    v = nir_scalar_chase_movs(v);
    if (nir_def_instr(v.def)->type != nir_instr_type_intrinsic) return -1;
    nir_intrinsic_instr *in = nir_def_as_intrinsic(v.def);
    if (in->intrinsic != nir_intrinsic_load_push_constant || in->def.bit_size != 32) return -1;
    return (int)(nir_src_as_uint(in->src[0]) / 4 + v.comp);
}

struct layout {
    struct mali_bindings *out;
    uint16_t pair[PAIRS][2], pairs, most_pairs;
    BITSET_DECLARE(used, ALL_WORDS);
    BITSET_DECLARE(joined, ALL_WORDS); /* read together with the word after it */
    uint16_t reg[ALL_WORDS];
    unsigned words;
};

/* An instruction reads 64 bits of these registers, so a sampler and its texture are neighbours */
static bool pair(nir_builder *b, nir_tex_instr *t, void *data) {
    struct layout *l = data;
    const int i = nir_tex_instr_src_index(t, nir_tex_src_texture_handle);
    if (i < 0 || t->src[i].src.ssa->num_components != 2) return false;
    const int s = push_word(nir_get_scalar(t->src[i].src.ssa, 0)), x = push_word(nir_get_scalar(t->src[i].src.ssa, 1));
    if (s < 0 || x < 0 || s >= PAIR || x >= PAIR) return false;
    unsigned p = 0;
    while (p < l->pairs && (l->pair[p][0] != s || l->pair[p][1] != x)) p++;
    if (p == l->pairs) {
        if (p == l->most_pairs) return false;
        l->pair[p][0] = s, l->pair[p][1] = x, l->pairs++;
    }
    b->cursor = nir_before_instr(&t->instr);
    nir_src_rewrite(&t->src[i].src, word(b, PAIR + 2 * p, 2, 32));
    return true;
}

static bool collect(nir_builder *b, nir_intrinsic_instr *in, void *data) {
    struct layout *l = data;
    if (in->intrinsic != nir_intrinsic_load_push_constant) return false;
    const unsigned at = nir_src_as_uint(in->src[0]) / 4, n = DIV_ROUND_UP(in->def.num_components * in->def.bit_size, 32);
    for (unsigned i = at; i < at + n; i++) {
        BITSET_SET(l->used, i);
        if (i + 1 < at + n) BITSET_SET(l->joined, i);
    }
    return false;
}

static bool assign(nir_builder *b, nir_intrinsic_instr *in, void *data) {
    struct layout *l = data;
    if (in->intrinsic != nir_intrinsic_load_push_constant) return false;
    b->cursor = nir_before_instr(&in->instr);
    nir_src_rewrite(&in->src[0], nir_imm_int(b, 4 * l->reg[nir_src_as_uint(in->src[0]) / 4]));
    nir_intrinsic_set_base(in, 0), nir_intrinsic_set_range(in, 0);
    return true;
}

static void count(nir_shader *nir, struct layout *l) {
    memset(l->used, 0, sizeof(l->used)), memset(l->joined, 0, sizeof(l->joined));
    /* a program that blends in a shader of its own finds the constant at the start */
    if (nir->info.stage == MESA_SHADER_FRAGMENT)
        for (unsigned i = 0; i < 4; i++) BITSET_SET(l->used, MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_BLEND_CONSTANT + i);
    nir_shader_intrinsics_pass(nir, collect, nir_metadata_all, l);
}

bool mali_bindings_finish(nir_shader *nir, struct mali_bindings *out, char *err, size_t err_size) {
    static _Thread_local struct layout l;
    memset(&l, 0, sizeof(l));
    l.out = out;
    NIR_PASS(_, nir, nir_shader_intrinsics_pass, system_value, nir_metadata_control_flow, NULL);
    NIR_PASS(_, nir, nir_opt_constant_folding);
    count(nir, &l);
    const unsigned alone = BITSET_COUNT(l.used);
    l.most_pairs = alone < MOST_WORDS ? MIN2((MOST_WORDS - alone) / 2, PAIRS) : 0;
    NIR_PASS(_, nir, nir_shader_tex_pass, pair, nir_metadata_control_flow, &l);
    NIR_PASS(_, nir, nir_opt_dce);
    count(nir, &l);

    unsigned at = 0;
    uint16_t *const reg = out->in_register;
    for (unsigned i = 0; i < MALI_REGISTER_WORDS; i++) reg[i] = MALI_WORDS;
#define PUT(w) (l.reg[w] = at, reg[at++] = (w) >= PAIR ? l.pair[((w) - PAIR) / 2][(w) % 2] : (w))
    if (nir->info.stage == MESA_SHADER_FRAGMENT)
        for (unsigned i = 0; i < 4; i++) PUT(MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_BLEND_CONSTANT + i);
    for (int alone = 0; alone < 2; alone++) /* what is read together first, from an even place */
        for (unsigned i = 0; i < ALL_WORDS; i++) {
            if (!BITSET_TEST(l.used, i)) continue;
            unsigned n = 1;
            while (BITSET_TEST(l.joined, i + n - 1)) n++;
            if ((n == 1) == alone && !(nir->info.stage == MESA_SHADER_FRAGMENT && i / 4 == MALI_WORD_SYSTEM / 4 + MALI_SYSTEM_BLEND_CONSTANT)) {
                if (n > 1) at = align(at, 2);
                if (at + n > MALI_REGISTER_WORDS) {
                    snprintf(err, err_size, "more values than the GPU has registers for");
                    return false;
                }
                for (unsigned k = 0; k < n; k++) PUT(i + k);
            }
            i += n - 1;
        }
#undef PUT
    out->registers = align(at, 2);
    NIR_PASS(_, nir, nir_shader_intrinsics_pass, assign, nir_metadata_control_flow, &l);
    return true;
}
