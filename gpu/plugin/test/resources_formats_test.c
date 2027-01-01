/* SPDX-License-Identifier: MIT */
/* mali_texture.c and mali_formats.c without a GPU: what the CPU writes into a texture has to be found again by a reader that goes only by the entry and its
 * planes, taken apart here bit by bit (Mesa's src/panfrost/genxml/v9.xml) and not with the code that made them. */
#include "check.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mali_bindings.h"
#include "mali_texture.h"
#include "pan_format.h"
#include "util/format/u_format.h"

enum { CUBE, D1, D2, D3 }; /* the hardware's numbers */
enum { GPU = 1 << 30 };
static uint32_t less(uint32_t n, uint32_t level) { return n >> level ? n >> level : 1; }

/* ---- the table of formats against Mesa's ---- */

static void table(void) {
    unsigned count = 0;
    for (uint32_t m = 0; m < 1200; m++) {
        const struct mali_format_info *const i = mali_format_of(m);
        if (!i) continue;
        count++;
        const struct pan_format p = *pan_format_from_pipe_format_v9(i->pipe);
        CHECK(p.hw, "format %u: the hardware has none", m);
        CHECK(i->block_bytes == util_format_get_blocksize(i->pipe) && i->block_width == util_format_get_blockwidth(i->pipe) &&
              i->block_height == util_format_get_blockheight(i->pipe), "format %u: block", m);
        CHECK(i->srgb == util_format_is_srgb(i->pipe) && i->compressed == util_format_is_compressed(i->pipe), "format %u: kind", m);
        CHECK(i->depth == util_format_has_depth(util_format_description(i->pipe)), "format %u: depth", m);
        CHECK(!i->stencil || i->stencil == PIPE_FORMAT_S8_UINT, "format %u: stencil", m);
        CHECK(i->compressed ? !i->raw : util_format_get_blocksize(i->raw) == i->block_bytes && util_format_is_pure_uint(i->raw) &&
              pan_format_from_pipe_format_v9(i->raw)->bind & PAN_BIND_STORAGE_IMAGE, "format %u: raw", m);
        const bool zs = util_format_is_depth_or_stencil(i->pipe), integer = util_format_is_pure_integer(i->pipe);
        CHECK(!(i->can & MALI_CAN_SAMPLE) || p.bind & PAN_BIND_SAMPLER_VIEW, "format %u: sample", m);
        /* the second ones only the phone has shown: native_textures */
        CHECK(!(i->can & MALI_CAN_WRITE) || p.bind & PAN_BIND_STORAGE_IMAGE || (i->srgb && !i->compressed), "format %u: write", m);
        CHECK(!(i->can & MALI_CAN_BUFFER) || p.bind & PAN_BIND_TEXEL_BUFFER, "format %u: buffer", m);
        CHECK(!(i->can & MALI_CAN_TARGET) || p.bind & (zs ? PAN_BIND_DEPTH_STENCIL : PAN_BIND_RENDER_TARGET) || m == 93, "format %u: target", m);
        CHECK(!(i->can & (MALI_CAN_FILTER | MALI_CAN_BLEND)) || !integer, "format %u: whole numbers can't be mixed", m);
        CHECK(!(i->can & (MALI_CAN_BLEND | MALI_CAN_SAMPLES | MALI_CAN_RESOLVE)) || i->can & MALI_CAN_TARGET, "format %u: nothing without a target", m);
        CHECK(m != 1 || !(i->can & MALI_CAN_WRITE), "a kernel can't write A8");
    }
    CHECK(count == 93, "%u formats", count);
    CHECK(!mali_format_of(0) && !mali_format_of(41) && !mali_format_of(130) && !mali_format_of(150) && !mali_format_of(160) && !mali_format_of(255) &&
          !mali_format_of(552) && !mali_format_of(~0u), "offers too much");
    /* A few by hand: where the first channel lies. Metal names them from the lowest bit on */
    const struct { uint32_t metal; uint8_t texel[4]; float is[4]; } known[] = {
        {40, {0x1f, 0}, {0, 0, 1, 1}}, {42, {0x0f, 0}, {0, 0, 0, 1}}, {42, {0, 0xf0}, {1, 0, 0, 0}}, {43, {0x1f, 0}, {0, 0, 1, 0}}, {43, {0, 0x80}, {0, 0, 0, 1}},
        {80, {255, 0, 0, 0}, {0, 0, 1, 0}}, {90, {0xff, 3, 0, 0}, {1, 0, 0, 0}}, {94, {0xff, 3, 0, 0}, {0, 0, 1, 0}}, {1, {255}, {0, 0, 0, 1}},
    };
    for (unsigned n = 0; n < sizeof(known) / sizeof(*known); n++) {
        float is[4];
        util_format_unpack_rgba(mali_format_of(known[n].metal)->pipe, is, known[n].texel, 1);
        CHECK(!memcmp(is, known[n].is, sizeof(is)), "format %u has its channels elsewhere: %g %g %g %g", known[n].metal, is[0], is[1], is[2], is[3]);
    }
    count = 0;
    static const uint8_t bytes[] = {0, 2, 3, 4, 2, 3, 4, 2, 3, 4, 2, 3, 4, 4, 6, 8, 4, 6, 8, 4, 6, 8, 4, 6, 8, 4, 6, 8, 4, 8, 12, 16,
                                    4, 8, 12, 16, 4, 8, 12, 16, 4, 4, 4, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 2, 4};
    for (uint32_t m = 0; m < 100; m++) {
        const uint32_t f = mali_vertex_format(m);
        CHECK((f ? util_format_get_blocksize(f) : 0) == (m < sizeof(bytes) ? bytes[m] : 0), "vertex format %u", m);
        CHECK(!f || pan_format_from_pipe_format_v9(f)->bind & PAN_BIND_VERTEX_BUFFER, "vertex format %u: the hardware can't", m);
        count += f != 0;
    }
    CHECK(count == 52, "%u vertex formats", count);
}

/* ---- an entry, taken apart ---- */

struct plane { uint64_t at; uint32_t type, order, size, row, slice; };
struct entry { uint32_t dimension, format, width, height, swizzle, levels, samples, layers, depth; bool tiles; float lod_min, lod_max; const uint32_t *planes; };
static struct entry take_apart(const void *from, const uint8_t *parts, uint64_t parts_gpu) {
    uint32_t w[8];
    memcpy(w, from, 32);
    CHECK((w[0] & 15) == 2, "not a texture");
    const uint64_t at = (uint64_t)w[5] << 32 | w[4];
    return (struct entry){w[0] >> 4 & 7, w[0] >> 10, (w[1] & 0xffff) + 1, (w[1] >> 16) + 1, w[2] & 0xfff, (w[2] >> 16 & 31) + 1, 1u << (w[3] >> 13 & 7),
                          (w[6] & 0xffff) + 1, (w[7] & 0xffff) + 1, w[2] >> 12 & 1, (w[3] & 0x1fff) / 256.0f, (w[3] >> 16 & 0x1fff) / 256.0f,
                          (const uint32_t *)(parts + (at - parts_gpu))};
}
static struct plane plane(const uint32_t *w) {
    CHECK((w[0] & 15) == 10, "not a plane");
    return (struct plane){(uint64_t)w[3] << 32 | w[2], w[0] >> 4 & 15, w[0] >> 8 & 15, w[1], w[4], w[6]};
}
/* Where a block of a plane is. Tiles: x and y of a place in them are mixed, the lowest bits first */
static uint64_t place(const struct plane *p, uint32_t x, uint32_t y, uint32_t z, uint32_t block, uint32_t side, bool tiles) {
    if (!tiles) return p->at + (uint64_t)p->slice * z + (uint64_t)p->row * y + (uint64_t)block * x;
    uint32_t in = 0;
    for (uint32_t b = 0; 1u << b < side; b++) in |= ((x ^ y) >> b & 1) << 2 * b | (y >> b & 1) << (2 * b + 1);
    return p->at + (uint64_t)p->slice * z + (uint64_t)p->row * (y / side) + (uint64_t)block * ((uint64_t)(x / side) * side * side + in);
}
/* A value for each block of a texture, never the same for two that lie near each other */
static void value(uint8_t *to, uint32_t block, uint32_t level, uint32_t layer, uint32_t x, uint32_t y) {
    uint64_t h = (((uint64_t)level << 48 | (uint64_t)layer << 32 | y << 16 | x) + 1) * 0x9e3779b97f4a7c15ull;
    for (uint32_t i = 0; i < block; i++) to[i] = h >> 56, h = (h ^ h >> 29) * 0xbf58476d1ce4e5b9ull;
}

static struct { uint8_t *at; uint64_t size; } memory;
static _Alignas(16) uint8_t rows[1 << 20], back[1 << 20];

static void fill(const struct mali_texture *t, uint32_t block, uint32_t bw, uint32_t bh, unsigned slip) {
    for (uint32_t l = 0; l < t->levels; l++) {
        const uint32_t w = less(t->width, l), h = less(t->height, l), columns = (w + bw - 1) / bw, lines = (h + bh - 1) / bh, pitch = columns * block + slip;
        for (uint32_t n = 0; n < (t->dimension == D3 ? less(t->depth, l) : t->layers); n++) {
            for (uint32_t y = 0; y < lines; y++)
                for (uint32_t x = 0; x < columns; x++) value(rows + slip + (uint64_t)pitch * y + block * x, block, l, n, x, y);
            /* in two halves, so that the beginning isn't always at 0 */
            const uint32_t cut = lines / 2 * bh;
            if (cut) mali_texture_write(t, &(struct mali_cpu_copy){l, n, 0, 0, w, cut, pitch, rows + slip, memory.at});
            mali_texture_write(t, &(struct mali_cpu_copy){l, n, 0, cut, w, h - cut, pitch, rows + slip + (uint64_t)pitch * (cut / bh), memory.at});
            const uint32_t left = columns / 3 * bw;
            memset(back, 0xaa, (size_t)pitch * lines + slip);
            mali_texture_read(t, &(struct mali_cpu_copy){l, n, left, 0, w - left, h, pitch, back + slip + left / bw * block, memory.at});
            if (left) mali_texture_read(t, &(struct mali_cpu_copy){l, n, 0, 0, left, h, pitch, back + slip, memory.at});
            bool same = true, kept = true;
            for (uint32_t y = 0; y < lines; y++) same &= !memcmp(rows + slip + (uint64_t)pitch * y, back + slip + (uint64_t)pitch * y, columns * block);
            for (uint32_t y = 0; y < lines; y++) for (uint32_t i = 0; i < slip; i++) kept &= back[(uint64_t)pitch * y + i] == 0xaa;
            CHECK(same, "format %u, level %u, layer %u: not read as written", t->format, l, n);
            CHECK(kept, "reading writes between the rows");
        }
    }
}
/* Every block that the view shows, for one of its entries */
static void look(const struct mali_texture *t, const struct mali_view *v, const struct entry *e, uint32_t level, uint32_t levels, uint64_t size) {
    const uint32_t block = util_format_get_blocksize(t->format), bw = util_format_get_blockwidth(t->format), bh = util_format_get_blockheight(t->format);
    CHECK(e->width == less(t->width, level) && e->height == less(t->height, level) && e->levels == levels &&
          e->tiles == (t->tiled || util_format_is_compressed(t->format)), "size %ux%u, %u levels", e->width, e->height, e->levels);
    CHECK(e->format == pan_format_from_pipe_format_v9(v->format)->hw, "format");
    if (t->dimension == D3) CHECK(e->depth == less(t->depth, level), "depth %u", e->depth);
    else CHECK(e->samples == t->samples && e->layers == (e->dimension == CUBE ? v->layers / 6 : v->layers), "layers %u, samples %u", e->layers, e->samples);
    unsigned n = 0;
    for (uint32_t layer = v->first_layer; layer < v->first_layer + v->layers; layer++)
        for (uint32_t l = level; l < level + levels; l++, n++) {
            const struct plane p = plane(e->planes + 8 * n);
            CHECK(p.type == (util_format_description(t->format)->layout == UTIL_FORMAT_LAYOUT_ASTC ? 4 : 1), "kind of plane %u", p.type);
            CHECK(!(p.row & 63) && !(p.at & 63), "a plane that isn't aligned");
            if (t->samples > 1) { CHECK(p.at + p.size <= GPU + size && p.slice, "samples"); continue; }
            const uint32_t w = (less(t->width, l) + bw - 1) / bw, h = (less(t->height, l) + bh - 1) / bh, slices = t->dimension == D3 ? less(t->depth, l) : 1;
            bool same = true;
            for (uint32_t z = 0; z < slices; z++)
                for (uint32_t y = 0; y < h; y++)
                    for (uint32_t x = 0; x < w; x++) {
                        uint8_t is[16];
                        value(is, block, l, t->dimension == D3 ? z : layer, x, y);
                        const uint64_t at = place(&p, x, y, z, block, bw > 1 ? 4 : 16, t->tiled) - GPU;
                        if (at + block > size || at + GPU + block > p.at + p.size || memcmp(memory.at + at, is, block)) same = false;
                    }
            CHECK(same, "format %u, type %u, tiles %u, %ux%ux%u: level %u, layer %u isn't where the view says",
                  t->format, t->dimension, t->tiled, t->width, t->height, t->depth, l, layer);
        }
}
static void view(const struct mali_texture *t, const struct mali_view *v, bool writes, uint64_t size) {
    static _Alignas(64) uint8_t parts[1 << 14], entry[17 * 32];
    const uint64_t parts_gpu = 0x5500000000ull;
    const uint32_t bytes = mali_view_size(t, v, writes);
    CHECK(bytes && bytes < sizeof(parts), "a view that must work: format %u, type %u, levels %u+%u, layers %u+%u", v->format, v->dimension, v->first_level,
          v->levels, v->first_layer, v->layers);
    if (!bytes || bytes >= sizeof(parts)) return;
    memset(parts, 0xee, sizeof(parts)), memset(entry, 0xee, sizeof(entry));
    CHECK(mali_view_describe(t, v, writes, GPU, (struct mali_ptr){parts_gpu, parts}, entry), "describe");
    bool clean = true;
    for (uint32_t i = bytes; i < sizeof(parts); i++) clean &= parts[i] == 0xee;
    for (uint32_t i = 32 * (1 + (writes ? v->levels : 0)); i < sizeof(entry); i++) clean &= entry[i] == 0xee;
    CHECK(clean, "writes behind its room");
    struct entry e = take_apart(entry, parts, parts_gpu);
    CHECK(e.dimension == v->dimension, "type %u", e.dimension);
    CHECK(e.swizzle == (uint32_t)(v->swizzle[0] | v->swizzle[1] << 3 | v->swizzle[2] << 6 | v->swizzle[3] << 9), "swizzle %#x", e.swizzle);
    const float least = v->min_lod > v->first_level ? v->min_lod - v->first_level : 0;
    CHECK(e.lod_min == least && e.lod_max == v->levels - 1, "levels from %g to %g", e.lod_min, e.lod_max);
    look(t, v, &e, v->first_level, v->levels, size);
    for (uint32_t l = 0; writes && l < v->levels; l++) {
        e = take_apart(entry + 32 * (1 + l), parts, parts_gpu);
        CHECK(e.dimension == (v->dimension == CUBE ? D2 : v->dimension), "type to write %u", e.dimension);
        CHECK(e.swizzle == (0 | 1 << 3 | 2 << 6 | 3 << 9) && !e.lod_min && !e.lod_max, "what is written has no swizzle and no levels");
        struct mali_view flat = *v;
        flat.dimension = e.dimension;
        look(t, &flat, &e, v->first_level + l, 1, size);
    }
}

static void textures(uint32_t metal) {
    const struct mali_format_info *const i = mali_format_of(metal);
    const uint32_t bw = i->block_width, bh = i->block_height;
    const bool writes = i->can & MALI_CAN_WRITE;
    static const struct { uint8_t dimension; uint32_t width, height, depth, layers; } shape[] = {
        {D1, 77, 1, 1, 1}, {D1, 33, 1, 1, 3}, {D2, 1, 1, 1, 1}, {D2, 67, 35, 1, 1}, {D2, 16, 16, 1, 5}, {D2, 3, 50, 1, 2}, {CUBE, 21, 21, 1, 6},
        {CUBE, 9, 9, 1, 12}, {D3, 19, 18, 7, 1},
    };
    for (unsigned s = 0; s < sizeof(shape) / sizeof(*shape); s++)
        for (unsigned tiles = 0; tiles < 2; tiles++) {
            /* lines are never in tiles, and compressed ones always are */
            if ((shape[s].dimension == D1 && (tiles || i->compressed)) || (i->compressed && !tiles)) continue;
            struct mali_texture t = {i->pipe, shape[s].dimension == CUBE ? D2 : shape[s].dimension, tiles, shape[s].width, shape[s].height, shape[s].depth, shape[s].layers, 1, 1, 0};
            const uint32_t most = t.width > t.height ? t.width : t.height;
            for (uint32_t levels = 1; 1u << (levels - 1) <= most; levels += 2) {
                t.levels = levels;
                struct mali_place at[16];
                const uint64_t size = mali_texture_layout(&t, at);
                CHECK(size && size <= memory.size, "layout");
                memset(memory.at, 0, size);
                fill(&t, i->block_bytes, bw, bh, s % 3 == 0 ? 1 : 0);
                const struct mali_view whole = {i->pipe, shape[s].dimension, {0, 1, 2, 3}, 0, levels, 0, t.layers, 0, 0};
                view(&t, &whole, writes, size);
                struct mali_view v = whole;
                v.first_level = levels / 2, v.levels = levels - levels / 2, v.min_lod = v.first_level + 0.5f;
                memcpy(v.swizzle, (uint8_t[]){2, 5, 0, 4}, 4); /* blue, one, red, zero */
                if (shape[s].dimension == CUBE) v.first_layer = t.layers - 6, v.layers = 6;
                else if (t.layers > 1) v.first_layer = 1, v.layers = t.layers - 1;
                view(&t, &v, writes, size);
                if (shape[s].dimension == CUBE) v.dimension = D2, v.first_layer = 3, v.layers = 1, view(&t, &v, writes, size);
                if (i->raw) v.format = i->raw, view(&t, &v, true, size);
            }
        }
    if (!(i->can & MALI_CAN_SAMPLES)) return;
    const struct mali_texture t = {i->pipe, D2, true, 37, 20, 1, 2, 1, 4, 0};
    struct mali_place at[16];
    view(&t, &(struct mali_view){i->pipe, D2, {0, 1, 2, 3}, 0, 1, 0, 2, 0, 0}, false, mali_texture_layout(&t, at));
}

static void refused(void) {
    const uint32_t rgba = mali_format_of(70)->pipe, rg32 = mali_format_of(103)->pipe, astc = mali_format_of(204)->pipe, rgba32 = mali_format_of(123)->pipe,
                   depth = mali_format_of(252)->pipe;
    const struct mali_texture t = {rgba, D2, true, 64, 64, 1, 12, 4, 1, 0};
    const struct mali_view v = {rgba, D2, {0, 1, 2, 3}, 0, 4, 0, 12, 0, 0};
    CHECK(mali_view_size(&t, &v, true), "the one that is right");
#define NOT(what, ...) do { struct mali_texture a = t; struct mali_view b = v; (void)a, (void)b; __VA_ARGS__; \
        CHECK(!mali_view_size(&a, &b, writes) && !mali_view_describe(&a, &b, writes, GPU, (struct mali_ptr){0}, NULL), what); } while (0)
    bool writes = false;
    NOT("too many levels", b.levels = 5);
    NOT("levels behind the end", b.first_level = 2, b.levels = 3);
    NOT("level overflow", b.first_level = 1, b.levels = ~0u);
    NOT("layers behind the end", b.first_layer = 6, b.layers = 7);
    NOT("layer overflow", b.first_layer = 1, b.layers = ~0u);
    NOT("nothing", b.layers = 0);
    NOT("a cube of 5", b.dimension = CUBE, b.layers = 5);
    NOT("a cube that isn't one", b.dimension = CUBE, a.width = 32);
    NOT("another size", b.format = rg32);
    NOT("a 3D view of layers", b.dimension = D3);
    NOT("no size", a.width = 0);
    NOT("too large", a.width = 65537);
    NOT("compressed as plain", a.format = astc, b.format = rgba32);
    NOT("no format", b.format = 0);
    NOT("a wild format", b.format = 100000);
    NOT("texels in tiles", b.texels = 100);
    writes = true;
    NOT("writing compressed", a.format = b.format = astc);
    NOT("writing depth", a.format = b.format = depth);
    struct mali_place at[16];
    const struct mali_texture linear = {rgba, D2, false, 64, 4, 1, 1, 1, 1, 32 * 4};
    CHECK(!mali_texture_layout(&linear, at), "rows that are too short");
    struct mali_texture narrow = linear;
    narrow.width = 8, narrow.row_bytes = 32;
    CHECK(!mali_texture_layout(&narrow, at), "rows of 32 bytes");
    narrow.row_bytes = 192;
    CHECK(mali_texture_layout(&narrow, at) == 192 * 4 && at[0].row_bytes == 192, "rows of 192 bytes");
}

static void sampler(void) {
    uint32_t w[8];
    const struct mali_sampler s = {.min_linear = 1, .mag_linear = 0, .mip = 2, .address = {0, 2, 5}, .border = 2, .compare = 1, .normalized = 1, .anisotropy = 1, .lod_min = 1, .lod_max = 1000};
    mali_sampler_entry(&s, w);
    uint8_t table[64] = {0};
    const struct mali_tables t = {.sampler = {0, table}, .samplers = 2};
    CHECK(mali_sampler_describe(&t, &s, 1) == MALI_HANDLE(MALI_TABLE_SAMPLER, 1) && !memcmp(table + 32, w, 32) && !mali_sampler_describe(&t, &s, 2),
          "the old way in makes the same");
    /* each setting alone, by the bits of v9.xml */
    static const uint8_t wrap[6] = {9, 13, 8, 12, 11, 11}, flipped[8] = {0, 4, 2, 6, 1, 5, 3, 7}; /* by Metal's numbers; the chip compares the other way round */
    for (unsigned a = 0; a < 6; a++) for (unsigned axis = 0; axis < 3; axis++) for (unsigned border = 0; border < 3; border++) {
        struct mali_sampler k = {.normalized = 1, .anisotropy = 1, .border = border};
        k.address[axis] = a;
        mali_sampler_entry(&k, w);
        for (unsigned n = 0; n < 3; n++) CHECK((w[0] >> (16 - 4 * n) & 15) == (n == axis ? wrap[a] : 9), "axis %u, address mode %u: %#x", axis, a, w[0]);
        const float colour = a != 4 && border == 2, alpha = a != 4 && border; /* 4: clear, whatever the border */
        for (unsigned n = 0; n < 4; n++) CHECK(!memcmp(&w[4 + n], n < 3 ? &colour : &alpha, 4), "border %u with address mode %u, channel %u: %#x", border, a, n, w[4 + n]);
    }
    for (unsigned n = 0; n < 8 * 2 * 2 * 3 * 2 * 2; n++) {
        const struct mali_sampler k = {.compare = n % 8, .min_linear = n / 8 % 2, .mag_linear = n / 16 % 2, .mip = n / 32 % 3, .normalized = n / 96 % 2, .anisotropy = n / 192 ? 8 : 1, .lod_min = 1.5f, .lod_max = 3.25f};
        mali_sampler_entry(&k, w);
        CHECK((w[0] & 15) == 1 && (w[1] >> 13 & 7) == flipped[k.compare] && (w[0] >> 27 & 1) == !k.min_linear && (w[0] >> 28 & 1) == !k.mag_linear && (w[0] >> 25 & 1) == k.normalized, "filters, compare: %#x %#x", w[0], w[1]);
        CHECK(w[0] >> 30 == (k.mip == 0 ? 1u : k.mip == 1 ? 0u : k.anisotropy > 1 ? 2u : 3u), "between levels: %#x", w[0]);
        CHECK((w[1] & 0x1fff) == 384 && (w[1] >> 16 & 0x1fff) == 832 && !(w[2] & 0xffff) && (w[2] >> 16 & 31) == k.anisotropy - 1u && (w[2] >> 24 & 3) == (k.anisotropy > 1 ? 3u : 0u), "levels, anisotropy: %#x %#x", w[1], w[2]);
    }
}
/* One format can be seen as another only if their blocks have the same size and shape */
static void pairs(void) {
    for (uint32_t m = 0; m < 600; m++) for (uint32_t n = 0; n < 600; n++) {
        const struct mali_format_info *const a = mali_format_of(m), *const b = mali_format_of(n);
        if (!a || !b) continue;
        const struct mali_texture t = {a->pipe, D2, true, 60, 60, 1, 1, 1, 1, 0};
        const bool may = a->block_bytes == b->block_bytes && a->block_width == b->block_width && a->block_height == b->block_height && a->compressed == b->compressed;
        CHECK(!!mali_view_size(&t, &(struct mali_view){b->pipe, D2, {0, 1, 2, 3}, 0, 1, 0, 1, 0, 0}, false) == may, "format %u as %u", m, n);
    }
}

int main(void) {
    memory.size = 1 << 23, memory.at = aligned_alloc(64, memory.size);
    table();
    for (uint32_t m = 0; m < 600; m++)
        if (mali_format_of(m)) textures(m);
    refused(), pairs(), sampler();
    free(memory.at);
    return check_end("formats, views, entries and copies");
}
