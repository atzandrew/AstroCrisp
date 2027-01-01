/* SPDX-License-Identifier: MIT */
#include "mali_blit.h"

#include <string.h>

#include "compiler/nir/nir_builder.h"
#include "compiler/nir/nir_format_convert.h"
#include "genxml/gen_macros.h"
#include "util/format/u_format.h"

enum { CHUNK = 16, ROW_GROUP = 16, TILE_GROUP = 4, MOST_BYTES = 1 << 30 };
/* What the kernels find in the words of buffers, two for each */
enum {
    AT_TO, AT_FROM, AT_RANGE, AT_VALUE,                                    /* bytes: addresses of the first chunk; first and last + 1 from there on */
    AT_TO_STEPS = AT_VALUE, AT_FROM_STEPS, AT_CORNERS, AT_SIZE, AT_SLOTS,  /* texels: bytes of a row and of a layer; places in the first tile; width and height */
    AT_WIDTHS = AT_FROM, AT_LEVEL = AT_FROM_STEPS, AT_DEPTHS = AT_RANGE,   /* a mipmap has no 'from': sizes of the level above; its number and first layer */
};

/* ---- the kernels ---- */

static nir_def *slot(nir_builder *b, unsigned n) { return nir_load_push_constant(b, 1, 64, nir_imm_int(b, 0), .base = 8 * n, .range = 8, .align_mul = 8); }
static nir_def *half(nir_builder *b, unsigned n, unsigned which) { return nir_channel(b, nir_unpack_64_2x32(b, slot(b, n)), which); }

static nir_def *load_texel(nir_builder *b, nir_def *at, unsigned bytes, unsigned align) {
    const unsigned bits = MIN2(8 * bytes, 32);
    return nir_load_global(b, 8 * bytes / bits, bits, at, .align_mul = align);
}
static void store_texel(nir_builder *b, nir_def *at, nir_def *v, unsigned align) { nir_store_global(b, v, at, .align_mul = align); }

static void bytes_kernel(nir_builder *b, const struct mali_blit_kernel *k) {
    nir_def *n = nir_channel(b, nir_load_global_invocation_id(b, 32), 0), *at = nir_imul_imm(b, n, CHUNK), *end = nir_iadd_imm(b, at, CHUNK);
    nir_def *first = half(b, AT_RANGE, 0), *last = half(b, AT_RANGE, 1), *to = slot(b, AT_TO), *from = NULL, *value = NULL;
    if (k->what == MALI_BLIT_BYTES) from = slot(b, AT_FROM);
    else value = half(b, AT_VALUE, 0);
    nir_push_if(b, nir_iand(b, nir_uge(b, at, first), nir_uge(b, last, end)));
    {
        nir_def *offset = nir_u2u64(b, at);
        nir_def *v = from ? nir_load_global(b, 4, 32, nir_iadd(b, from, offset), .align_mul = k->from_align) : nir_replicate(b, value, 4);
        nir_store_global(b, v, nir_iadd(b, to, offset), .align_mul = CHUNK);
    }
    nir_push_else(b, NULL); /* the ends, byte by byte: what lies beside them may be somebody else's */
    {
        nir_variable *i = nir_local_variable_create(b->impl, glsl_uint_type(), "i");
        nir_store_var(b, i, nir_umax(b, at, first), 1);
        nir_def *stop = nir_umin(b, end, last);
        nir_push_loop(b);
        {
            nir_def *now = nir_load_var(b, i), *offset = nir_u2u64(b, now);
            nir_break_if(b, nir_uge(b, now, stop));
            nir_def *v = from ? nir_load_global(b, 1, 8, nir_iadd(b, from, offset), .align_mul = 1) : nir_u2u8(b, value);
            nir_store_global(b, v, nir_iadd(b, to, offset), .align_mul = 1);
            nir_store_var(b, i, nir_iadd_imm(b, now, 1), 1);
        }
        nir_pop_loop(b, NULL);
    }
    nir_pop_if(b, NULL);
}

/* 'v' has four bits, which go to bits 0, 2, 4 and 6 */
static nir_def *spread(nir_builder *b, nir_def *v) {
    v = nir_iand_imm(b, nir_ior(b, v, nir_ishl_imm(b, v, 2)), 0x33);
    return nir_iand_imm(b, nir_ior(b, v, nir_ishl_imm(b, v, 1)), 0x55);
}
/* Where a texel is. A tile's texels are in the order of y3, x3^y3, y2, x2^y2... */
static nir_def *place(nir_builder *b, unsigned address, unsigned steps, unsigned corner, unsigned tile, unsigned bytes, nir_def *const at[3]) {
    nir_def *x = at[0], *y = at[1], *in = NULL;
    if (tile) {
        nir_def *from = half(b, AT_CORNERS, corner);
        x = nir_iadd(b, x, nir_iand_imm(b, from, 0xffff)), y = nir_iadd(b, y, nir_ushr_imm(b, from, 16));
        nir_def *low_x = nir_iand_imm(b, x, (1 << tile) - 1), *low_y = nir_iand_imm(b, y, (1 << tile) - 1);
        in = nir_imul_imm(b, nir_ixor(b, spread(b, low_x), nir_imul_imm(b, spread(b, low_y), 3)), bytes);
        x = nir_ushr_imm(b, x, tile), y = nir_ushr_imm(b, y, tile);
    }
    nir_def *along = nir_imul_imm(b, x, bytes << 2 * tile);
    if (in) along = nir_iadd(b, along, in);
    nir_def *sum = nir_iadd(b, nir_umul_2x32_64(b, y, half(b, steps, 0)), nir_umul_2x32_64(b, at[2], half(b, steps, 1)));
    return nir_iadd(b, slot(b, address), nir_iadd(b, sum, nir_u2u64(b, along)));
}

/* Which texels of the level above, along an axis, and how much each of them counts. An even size has two for one; an odd one, three that overlap */
static void taps(nir_builder *b, unsigned n, nir_def *at, nir_def *size, nir_def *weight[3]) {
    weight[0] = weight[1] = weight[2] = nir_imm_float(b, n == 1 ? 1.0f : 0.5f);
    if (n < 3) return;
    nir_def *part = nir_frcp(b, nir_u2f32(b, size)), *less = nir_ushr_imm(b, size, 1);
    weight[0] = nir_fmul(b, nir_u2f32(b, nir_isub(b, less, at)), part);
    weight[1] = nir_fmul(b, nir_u2f32(b, less), part);
    weight[2] = nir_fmul(b, nir_u2f32(b, nir_iadd_imm(b, at, 1)), part);
}
static nir_def *average(nir_builder *b, const struct mali_blit_kernel *k, nir_def *const at[3]) {
    nir_def *weight[3][3], *first[3], *level = half(b, AT_LEVEL, 0), *sum = NULL;
    nir_def *const size[3] = {half(b, AT_WIDTHS, 0), half(b, AT_WIDTHS, 1), half(b, AT_DEPTHS, 0)};
    for (unsigned i = 0; i < 3; i++) {
        taps(b, k->taps[i], at[i], size[i], weight[i]);
        first[i] = k->taps[i] > 1 ? nir_ishl_imm(b, at[i], 1) : at[i];
    }
    if (!k->volume) first[2] = at[2]; /* a layer */
    for (unsigned z = 0; z < k->taps[2]; z++)
        for (unsigned y = 0; y < k->taps[1]; y++)
            for (unsigned x = 0; x < k->taps[0]; x++) {
                nir_def *where = nir_vec3(b, nir_iadd_imm(b, first[0], x), nir_iadd_imm(b, first[1], y), nir_iadd_imm(b, first[2], z));
                nir_def *v = nir_txf(b, where, .lod = level, .texture_index = 0, .dim = k->volume ? GLSL_SAMPLER_DIM_3D : GLSL_SAMPLER_DIM_2D, .is_array = !k->volume,
                                     .dest_type = nir_type_float32);
                v = nir_fmul(b, v, nir_fmul(b, nir_fmul(b, weight[0][x], weight[1][y]), weight[2][z]));
                sum = sum ? nir_fadd(b, sum, v) : v;
            }
    return sum;
}

void mali_blit_group(const struct mali_blit_kernel *k, uint32_t group[3]) {
    const bool rows = k->what < MALI_BLIT_TEXELS || (k->what == MALI_BLIT_TEXELS && !k->to_tile && !k->from_tile);
    group[0] = rows ? ROW_GROUP : TILE_GROUP, group[1] = rows ? 1 : TILE_GROUP, group[2] = 1;
}
nir_shader *mali_blit_nir(const void *kernel) {
    static const char *const NAME[] = {"fill", "copy bytes", "copy texels", "mipmap"};
    const struct mali_blit_kernel *const k = kernel;
    nir_builder start = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, mf_nir_options(NULL), "%s", NAME[k->what]), *const b = &start;
    uint32_t group[3];
    mali_blit_group(k, group);
    for (int i = 0; i < 3; i++) b->shader->info.workgroup_size[i] = group[i];
    /* small numbers of half floats stay what they are */
    b->shader->info.float_controls_execution_mode = FLOAT_CONTROLS_DENORM_PRESERVE_FP16 | FLOAT_CONTROLS_DENORM_PRESERVE_FP32;
    if (k->what < MALI_BLIT_TEXELS) bytes_kernel(b, k);
    else {
        nir_def *id = nir_load_global_invocation_id(b, 32);
        nir_def *const at[3] = {nir_channel(b, id, 0), nir_channel(b, id, 1), nir_channel(b, id, 2)};
        nir_push_if(b, nir_iand(b, nir_ult(b, at[0], half(b, AT_SIZE, 0)), nir_ult(b, at[1], half(b, AT_SIZE, 1))));
        nir_def *v;
        if (k->what == MALI_BLIT_TEXELS) v = load_texel(b, place(b, AT_FROM, AT_FROM_STEPS, 1, k->from_tile, k->bytes, at), k->bytes, k->from_align);
        else {
            v = nir_format_pack_rgba(b, (enum pipe_format)k->format, average(b, k, at));
            if (k->bytes < 4) v = nir_u2uN(b, nir_channel(b, v, 0), 8 * k->bytes);
        }
        store_texel(b, place(b, AT_TO, AT_TO_STEPS, 0, k->to_tile, k->bytes, at), v, k->to_align);
        nir_pop_if(b, NULL);
    }
    nir_shader *const nir = b->shader;
    const struct nir_lower_compute_system_values_options none = {0};
    NIR_PASS(_, nir, nir_lower_vars_to_ssa);
    NIR_PASS(_, nir, nir_lower_compute_system_values, &none);
    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
    return nir;
}

/* ---- order ---- */

void mali_blit_next(struct mali_blit *b, struct mali_recorder *recorder) {
    b->recorder = recorder, recorder->concurrent = true;
    b->touches = 0, b->sampled[0] = UINT64_MAX, b->sampled[1] = 0;
}

static bool same_bytes(const struct mali_blit_touch *a, const struct mali_blit_touch *b) {
    if (a->to <= b->from || b->to <= a->from) return false;
    if (!a->bytes || a->start != b->start || a->bytes != b->bytes || a->tile != b->tile || a->row_bytes != b->row_bytes || a->layer_bytes != b->layer_bytes) return true;
    /* The same level of a texture: rectangles beside each other have nothing in common. (Without a common layer the bytes are apart already) */
    for (int i = 0; i < 2; i++)
        if (a->high[i] <= b->low[i] || b->high[i] <= a->low[i]) return false;
    return true;
}
/* The jobs that come next touch this. A barrier if something before them is in the way */
static void touch(struct mali_blit *b, const struct mali_blit_touch *t, unsigned n) {
    bool wait = b->touches + n > MALI_BLIT_TOUCHES;
    for (unsigned i = 0; i < b->touches && !wait; i++)
        for (unsigned k = 0; k < n && !wait; k++) wait = (b->touch[i].writes || t[k].writes) && same_bytes(&b->touch[i], &t[k]);
    if (wait) mali_recorder_barrier(b->recorder), b->touches = 0;
    memcpy(&b->touch[b->touches], t, n * sizeof(*t)), b->touches += n;
}

/* ---- jobs ---- */

static enum mali_blit_result run(struct mali_blit *b, const struct mali_blit_kernel *k, const uint64_t slots[AT_SLOTS], uint32_t texture, const uint32_t threads[3]) {
    uint32_t words[MALI_WORDS + 1] = {0};
    memcpy(&words[MALI_WORD_BUFFER], slots, 8 * AT_SLOTS);
    words[MALI_WORD_TEXTURE] = texture;
    struct mali_compute c = {.program = b->kernel(b->context, k), .tables = b->tables, .words = words};
    if (!c.program) return MALI_BLIT_FAILED;
    mali_blit_group(k, c.group);
    for (int i = 0; i < 3; i++) c.groups[i] = DIV_ROUND_UP(threads[i], c.group[i]);
    if (mali_record_compute(b->recorder, &c)) return MALI_BLIT_OK;
    return b->recorder->full && !b->recorder->failed ? MALI_BLIT_FULL : MALI_BLIT_FAILED;
}
static uint64_t two(uint32_t low, uint32_t high) { return (uint64_t)high << 32 | low; }

static enum mali_blit_result bytes(struct mali_blit *b, const struct mali_blit_memory *to, const struct mali_blit_memory *from, uint8_t value) {
    if (!to->bytes) return MALI_BLIT_OK;
    if (from && from->bytes < to->bytes) return MALI_BLIT_INVALID;
    const struct mali_blit_touch t[2] = {{.from = to->same, .to = to->same + to->bytes, .writes = true}, {.from = from ? from->same : 0, .to = from ? from->same + to->bytes : 0}};
    touch(b, t, from ? 2 : 1);
    for (uint64_t done = 0; done < to->bytes;) { /* pieces end at the border of a chunk, so no two of them share one */
        const uint64_t at = to->gpu + done;
        const uint32_t skip = at % CHUNK, n = (uint32_t)MIN2(to->bytes - done, MOST_BYTES - skip);
        struct mali_blit_kernel k = {.what = from ? MALI_BLIT_BYTES : MALI_BLIT_FILL};
        uint64_t slots[AT_SLOTS] = {[AT_TO] = at - skip, [AT_RANGE] = two(skip, skip + n)};
        if (from) slots[AT_FROM] = from->gpu + done - skip, k.from_align = (uint8_t)(1u << (ffsll((long long)(slots[AT_FROM] | CHUNK)) - 1));
        else slots[AT_VALUE] = value * 0x01010101u;
        const enum mali_blit_result r = run(b, &k, slots, 0, (const uint32_t[3]){DIV_ROUND_UP(skip + n, CHUNK), 1, 1});
        if (r) return r;
        done += n;
    }
    return MALI_BLIT_OK;
}
enum mali_blit_result mali_blit_fill(struct mali_blit *b, const struct mali_blit_memory *to, uint8_t value) { return bytes(b, to, NULL, value); }
enum mali_blit_result mali_blit_bytes(struct mali_blit *b, const struct mali_blit_memory *to, const struct mali_blit_memory *from) { return bytes(b, to, from, 0); }

/* A part of an image in memory, in blocks */
struct part {
    uint64_t address, layer_bytes;
    uint32_t row_bytes, corner;
    uint8_t tile, align;
    struct mali_blit_touch touch;
};
static uint32_t less(uint32_t size, unsigned level) { return MAX2(size >> level, 1); }

/* 'layer_bytes': from one 'z' to the next. False: it is outside */
static bool part(struct part *p, const struct mali_blit_memory *m, uint64_t offset, uint64_t row_bytes, uint64_t layer_bytes, unsigned tile, unsigned bytes, const uint32_t low[3],
                 const uint32_t size[3]) {
    const uint32_t high[3] = {low[0] + size[0], low[1] + size[1], low[2] + size[2]};
    /* one row or one image: how far it is to the next doesn't matter, and may be anything */
    if (!tile && !low[1] && high[1] == 1) row_bytes = 0;
    if (!low[2] && high[2] == 1) layer_bytes = 0;
    if (row_bytes > UINT32_MAX || layer_bytes > UINT32_MAX || offset > m->bytes) return false;
    const uint64_t across = (uint64_t)bytes << 2 * tile, last_row = (high[1] - 1) >> tile, room = m->bytes - offset;
    const uint64_t begin = low[2] * layer_bytes + (low[1] >> tile) * row_bytes + (tile ? 0 : low[0] * across);
    const uint64_t end = (high[2] - 1) * layer_bytes + last_row * row_bytes + (((high[0] - 1) >> tile) + 1) * across;
    if (end > room) return false;
    *p = (struct part){.address = m->gpu + offset + low[2] * layer_bytes + (low[1] >> tile) * row_bytes + (low[0] >> tile) * across, .layer_bytes = layer_bytes, .row_bytes = (uint32_t)row_bytes,
                       .tile = (uint8_t)tile};
    if (tile) p->corner = (low[1] & ((1u << tile) - 1)) << 16 | (low[0] & ((1u << tile) - 1));
    const uint64_t odd = tile ? 0 : p->address | row_bytes | layer_bytes;
    p->align = (uint8_t)MIN2(bytes, odd ? 1ull << MIN2(ffsll((long long)odd) - 1, 4) : 16);
    p->touch = (struct mali_blit_touch){.from = m->same + offset + begin, .to = m->same + offset + end, .start = m->same + offset, .layer_bytes = layer_bytes, .row_bytes = (uint32_t)row_bytes,
                                        .low = {low[0], low[1]}, .high = {high[0], high[1]}, .bytes = (uint8_t)bytes, .tile = (uint8_t)tile};
    return true;
}
static unsigned tile_of(const struct mali_texture *t) { return !t->tiled ? 0 : util_format_is_compressed(t->format) ? 2 : 4; }
/* From one sample to the next: each has an image of its own (Mesa's pan_mod.c) */
static uint64_t sample_bytes(const struct mali_texture *t, const struct mali_place *p, unsigned level) {
    return align64((uint64_t)p->row_bytes * DIV_ROUND_UP(DIV_ROUND_UP(less(t->height, level), util_format_get_blockheight(t->format)), 1u << tile_of(t)), 64);
}

/* The part of a texture, or why not. 'low' and 'size' come in pixels and leave in blocks */
static bool inside(const struct mali_blit_side *s, uint32_t low[3], uint32_t size[3]) {
    const struct mali_texture *const t = s->texture;
    if (s->level >= t->levels) return false;
    const uint32_t block[2] = {util_format_get_blockwidth(t->format), util_format_get_blockheight(t->format)};
    const uint32_t most[3] = {less(t->width, s->level), less(t->height, s->level), t->dimension == MALI_TEXTURE_DIMENSION_3D ? less(t->depth, s->level) : t->layers};
    for (int i = 0; i < 3; i++) {
        const uint32_t b = i < 2 ? block[i] : 1, end = DIV_ROUND_UP(most[i], b);
        if (s->origin[i] % b) return false;
        low[i] = s->origin[i] / b, size[i] = DIV_ROUND_UP((uint64_t)size[i], b);
        if (low[i] >= end || size[i] > end - low[i]) return false;
    }
    return true;
}

bool mali_blit_reach(const struct mali_blit_side *s, const struct mali_texture *other, const uint32_t size[3], uint64_t *from, uint64_t *bytes) {
    const struct mali_texture *const t = s->texture;
    *from = *bytes = 0;
    if (!size[0] || !size[1] || !size[2]) return true;
    if (!t) {
        const uint64_t across = (uint64_t)DIV_ROUND_UP((uint64_t)size[0], util_format_get_blockwidth(other->format)) * util_format_get_blocksize(other->format);
        const uint64_t down = DIV_ROUND_UP((uint64_t)size[1], util_format_get_blockheight(other->format)) - 1, deep = size[2] - 1;
        if (__builtin_mul_overflow(down, s->row_bytes, from) || __builtin_mul_overflow(deep, s->image_bytes, bytes) || __builtin_add_overflow(*from, *bytes, bytes) ||
            __builtin_add_overflow(*bytes, across, bytes)) return false;
        return *from = 0, *bytes <= s->memory.bytes;
    }
    struct mali_place place[16];
    uint32_t low[3], n[3] = {size[0], size[1], size[2]};
    if (!inside(s, low, n) || !mali_texture_layout(t, place)) return false;
    const struct mali_place *const p = &place[s->level];
    /* From one layer of an array to the next there are all levels. Of the last one only this level counts */
    const uint64_t last = t->dimension == MALI_TEXTURE_DIMENSION_3D ? p->layer_bytes : (s->level + 1 < t->levels ? p[1].offset : p->layer_bytes) - p->offset;
    return *from = p->offset + low[2] * p->layer_bytes, *bytes = (n[2] - 1) * p->layer_bytes + last, true;
}

enum mali_blit_result mali_blit_texels(struct mali_blit *b, const struct mali_blit_side *to, const struct mali_blit_side *from, const uint32_t size[3]) {
    const struct mali_blit_side *const side[2] = {to, from};
    const struct mali_texture *const any = to->texture ? to->texture : from->texture;
    if (!size[0] || !size[1] || !size[2]) return MALI_BLIT_OK;
    const unsigned bytes = util_format_get_blocksize(any->format), samples = MAX2(any->samples, 1);
    uint32_t low[2][3] = {{0}}, n[2][3];
    struct mali_place place[2][16];
    for (int i = 0; i < 2; i++) {
        const struct mali_texture *const t = side[i]->texture;
        memcpy(n[i], size, sizeof(n[i]));
        if (!t) {
            if (samples > 1) return MALI_BLIT_INVALID;
            n[i][0] = DIV_ROUND_UP((uint64_t)size[0], util_format_get_blockwidth(any->format)), n[i][1] = DIV_ROUND_UP((uint64_t)size[1], util_format_get_blockheight(any->format));
            continue;
        }
        if (util_format_get_blocksize(t->format) != bytes || MAX2(t->samples, 1) != samples || !inside(side[i], low[i], n[i]) || !mali_texture_layout(t, place[i])) return MALI_BLIT_INVALID;
    }
    if (memcmp(n[0], n[1], sizeof(n[0]))) return MALI_BLIT_INVALID; /* blocks of different sizes */

    /* With samples, each layer is a job of its own, in which they take the place of the layers */
    const uint32_t jobs = samples > 1 ? n[0][2] : 1, deep = samples > 1 ? samples : n[0][2];
    for (uint32_t job = 0; job < jobs; job++) {
        struct part p[2];
        for (int i = 0; i < 2; i++) {
            const struct mali_blit_side *const s = side[i];
            const struct mali_place *const l = &place[i][s->level];
            uint32_t at[3] = {low[i][0], low[i][1], samples > 1 ? 0 : low[i][2]}, many[3] = {n[0][0], n[0][1], deep};
            const uint64_t offset = !s->texture ? 0 : l->offset + (samples > 1 ? (low[i][2] + job) * l->layer_bytes : 0);
            const uint64_t layer = !s->texture ? s->image_bytes : samples > 1 ? sample_bytes(s->texture, l, s->level) : l->layer_bytes;
            if (!part(&p[i], &s->memory, offset, s->texture ? l->row_bytes : s->row_bytes, layer, s->texture ? tile_of(s->texture) : 0, bytes, at, many)) return MALI_BLIT_INVALID;
        }
        p[0].touch.writes = true;
        touch(b, (const struct mali_blit_touch[2]){p[0].touch, p[1].touch}, 2);
        const struct mali_blit_kernel k = {.what = MALI_BLIT_TEXELS, .bytes = (uint8_t)bytes, .to_tile = p[0].tile, .from_tile = p[1].tile, .to_align = p[0].align, .from_align = p[1].align};
        const uint64_t slots[AT_SLOTS] = {
            [AT_TO] = p[0].address, [AT_FROM] = p[1].address, [AT_TO_STEPS] = two(p[0].row_bytes, (uint32_t)p[0].layer_bytes),
            [AT_FROM_STEPS] = two(p[1].row_bytes, (uint32_t)p[1].layer_bytes), [AT_CORNERS] = two(p[0].corner, p[1].corner), [AT_SIZE] = two(n[0][0], n[0][1]),
        };
        const enum mali_blit_result r = run(b, &k, slots, 0, (const uint32_t[3]){n[0][0], n[0][1], deep});
        if (r) return r;
    }
    return MALI_BLIT_OK;
}

static uint8_t taps_of(uint32_t size) { return size == 1 ? 1 : size % 2 ? 3 : 2; }

enum mali_blit_result mali_blit_mipmaps(struct mali_blit *b, const struct mali_blit_memory *m, const struct mali_texture *t, const struct mali_view *v) {
    const struct util_format_description *const f = util_format_description(v->format);
    const bool volume = t->dimension == MALI_TEXTURE_DIMENSION_3D, packed = v->format == PIPE_FORMAT_R11G11B10_FLOAT || v->format == PIPE_FORMAT_R9G9B9E5_FLOAT;
    struct mali_place place[16];
    if (v->levels < 2) return MALI_BLIT_OK;
    if (util_format_is_pure_integer(v->format) || util_format_is_depth_or_stencil(v->format) || (f->layout != UTIL_FORMAT_LAYOUT_PLAIN && !packed) ||
        util_format_get_blocksize(v->format) != util_format_get_blocksize(t->format) || t->samples > 1 || v->first_level + v->levels > t->levels ||
        (!volume && v->first_layer + v->layers > t->layers) || !mali_texture_layout(t, place))
        return MALI_BLIT_INVALID;
    /* Nothing empties the cache for textures between two jobs of a chain, so what it has seen once must not be read again after a change */
    if (b->sampled[0] < m->same + m->bytes && m->same < b->sampled[1]) return MALI_BLIT_FULL;
    const struct mali_view all = {
        .format = v->format, .dimension = volume ? MALI_TEXTURE_DIMENSION_3D : MALI_TEXTURE_DIMENSION_2D, .swizzle = {PIPE_SWIZZLE_X, PIPE_SWIZZLE_Y, PIPE_SWIZZLE_Z, PIPE_SWIZZLE_W},
        .first_level = v->first_level, .levels = v->levels, .first_layer = volume ? 0 : v->first_layer, .layers = volume ? 1 : v->layers,
    };
    const uint32_t handle = b->view(b->context, t, &all, m->gpu);
    if (!handle) return MALI_BLIT_FAILED;
    b->sampled[0] = MIN2(b->sampled[0], m->same), b->sampled[1] = MAX2(b->sampled[1], m->same + m->bytes);
    const unsigned bytes = util_format_get_blocksize(v->format), tile = tile_of(t);
    for (uint32_t n = 1; n < v->levels; n++) {
        const unsigned level = v->first_level + n;
        const uint32_t up[3] = {less(t->width, level - 1), less(t->height, level - 1), volume ? less(t->depth, level - 1) : 1};
        const uint32_t size[3] = {less(t->width, level), less(t->height, level), volume ? less(t->depth, level) : v->layers};
        const uint32_t from[3] = {up[0], up[1], volume ? up[2] : v->layers}, low[3] = {0, 0, volume ? 0 : v->first_layer};
        struct part p[2];
        if (!part(&p[0], m, place[level].offset, place[level].row_bytes, place[level].layer_bytes, tile, bytes, low, size) ||
            !part(&p[1], m, place[level - 1].offset, place[level - 1].row_bytes, place[level - 1].layer_bytes, tile, bytes, low, from)) return MALI_BLIT_INVALID;
        p[0].touch.writes = true;
        touch(b, (const struct mali_blit_touch[2]){p[0].touch, p[1].touch}, 2);
        const struct mali_blit_kernel k = {.what = MALI_BLIT_MIPMAP, .bytes = (uint8_t)bytes, .to_tile = p[0].tile, .to_align = p[0].align, .format = v->format,
                                           .taps = {taps_of(up[0]), taps_of(up[1]), taps_of(up[2])}, .volume = volume};
        const uint64_t slots[AT_SLOTS] = {[AT_TO] = p[0].address, [AT_TO_STEPS] = two(p[0].row_bytes, (uint32_t)p[0].layer_bytes), [AT_WIDTHS] = two(up[0], up[1]), [AT_DEPTHS] = up[2],
                                          [AT_LEVEL] = n - 1, [AT_CORNERS] = 0, [AT_SIZE] = two(size[0], size[1])};
        const enum mali_blit_result r = run(b, &k, slots, handle, size);
        if (r) return r;
    }
    return MALI_BLIT_OK;
}
