/* SPDX-License-Identifier: MIT */
/* The cases of copies_cpu.c and of ../../native/test/native_copies.c: random copies by ../../native/mali_blit.c against plain C.
 *
 * Every case has random bytes in two equal arenas. The kernels work in one, the model in the other, and then all bytes of both are compared: what lies beside a
 * copy counts, too. Tiles in the model are those of Mesa's pan_tiling.c, and the places of levels, layers and samples those of its layout. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mali_blit.h"
#include "mali_jobs_private.h"

#include "pan_tiling.h"
#include "util/format/u_format.h"
#include "util/format/u_format_pack.h"
#include "util/format_srgb.h"

static uint64_t state = 1;
static uint32_t rnd(uint32_t below) { /* splitmix */
    uint64_t z = state += 0x9e3779b97f4a7c15ull;
    z = (z ^ z >> 30) * 0xbf58476d1ce4e5b9ull, z = (z ^ z >> 27) * 0x94d049bb133111ebull;
    return (uint32_t)((z ^ z >> 31) % below);
}
static uint32_t between(uint32_t a, uint32_t b) { return a + rnd(b - a + 1); }

/* ---- memory ---- */

enum { ARENA = 48 << 20 };
static uint8_t *real, *model; /* the kernels', as the CPU sees it, and the same as it should be */
static uint64_t real_gpu;     /* as the kernels see it */
static uint64_t at;
static uint64_t room(uint64_t bytes, uint64_t align) {
    at = align64(at + 64 + rnd(64), align);
    const uint64_t r = at;
    if ((at += bytes) + 256 > ARENA) puts("the arena is too small"), exit(1);
    return r;
}
static struct mali_blit_memory memory(uint64_t offset, uint64_t bytes) { return (struct mali_blit_memory){real_gpu + offset, offset, bytes}; }
static void begin_case(void) { at = 0; }
static void noise(void) {
    for (uint64_t i = 0; i < (at + 256) / 8; i++) ((uint64_t *)real)[i] = (uint64_t)rnd(UINT32_MAX) << 32 | rnd(UINT32_MAX);
    memcpy(model, real, at + 256);
}

/* ---- what the includer has ---- */

static struct mali_blit blit;
static void finish(void); /* all that is recorded has run, and there is an empty chain */
static bool dry;          /* nothing really runs: results are not looked at */
static unsigned barriers; /* so far, if the includer counts them */
static bool counts;
enum { MOST_JOBS = 512 };
static unsigned most_jobs = MOST_JOBS; /* then the recorder has to be full */

/* A level as rows without gaps, out of 'from' (one of the arenas), or into it */
static const struct pan_image_slice_layout *slice(const struct mali_texture *t, unsigned level, struct mali_image *i) {
    if (!mali_image_make(t, 0, i)) puts("no layout"), exit(1);
    return &i->plane.layout.slices[level];
}
static uint64_t image_at(const struct mali_texture *t, unsigned level, unsigned layer, unsigned sample) {
    struct mali_image i;
    const struct pan_image_slice_layout *s = slice(t, level, &i);
    return s->offset_B + (t->dimension == MALI_TEXTURE_DIMENSION_3D ? layer * s->tiled_or_linear.surface_stride_B : layer * (uint64_t)i.plane.layout.array_stride_B) +
           sample * s->tiled_or_linear.surface_stride_B;
}
/* x, y, w, h in pixels */
static void move_rows(const struct mali_texture *t, uint8_t *pixels, unsigned level, unsigned layer, unsigned sample, unsigned x, unsigned y, unsigned w, unsigned h, uint8_t *rows,
                      uint64_t row_bytes, bool store) {
    struct mali_image i;
    const uint32_t stride = slice(t, level, &i)->tiled_or_linear.row_stride_B, bw = util_format_get_blockwidth(t->format), bh = util_format_get_blockheight(t->format),
                   size = util_format_get_blocksize(t->format);
    uint8_t *const image = pixels + image_at(t, level, layer, sample);
    for (unsigned r = 0; r < DIV_ROUND_UP(h, bh); r++) { /* row by row, so that row_bytes may be anything */
        uint8_t line[16384 * 16] __attribute__((aligned(64))), *const mine = rows + r * row_bytes;
        const unsigned n = DIV_ROUND_UP(w, bw), yy = y + r * bh;
        if (!t->tiled) {
            uint8_t *const p = image + (uint64_t)(yy / bh) * stride + (uint64_t)(x / bw) * size;
            store ? memcpy(p, mine, n * size) : memcpy(mine, p, n * size);
        } else if (store) memcpy(line, mine, n * size), pan_store_tiled_image(image, line, x, yy, n * bw, bh, stride, sizeof(line), t->format, PAN_INTERLEAVE_NONE);
        else pan_load_tiled_image(line, image, x, yy, n * bw, bh, sizeof(line), stride, t->format, PAN_INTERLEAVE_NONE), memcpy(mine, line, n * size);
    }
}

static uint32_t less(uint32_t size, unsigned level) { return MAX2(size >> level, 1); }
/* ---- a case ---- */

static unsigned bad, cases, nexts;
static char what[512];

#define DO(call) ({ enum mali_blit_result r_; for (unsigned i_ = 0; (r_ = (call)) == MALI_BLIT_FULL && i_ < 2; i_++) next(); r_; })
static void next(void) { finish(), nexts++; }
static void must(bool good, const char *why) {
    if (!good && bad++ < 20) printf("WRONG %s: %s\n", what, why);
}
static void end_case(void) {
    finish(), cases++;
    uint64_t i = 0;
    if (!dry && memcmp(real, model, at + 256)) {
        while (real[i] == model[i]) i++;
        if (bad++ < 20) printf("WRONG %s: byte %#llx is %#x and not %#x\n", what, (unsigned long long)i, real[i], model[i]);
    }
}

/* All sizes of texels, all sizes of blocks, both halves of a depth with stencil */
static const enum pipe_format FORMATS[] = {
    PIPE_FORMAT_R8_UNORM, PIPE_FORMAT_A8_UNORM, PIPE_FORMAT_S8_UINT, PIPE_FORMAT_R8G8_UNORM, PIPE_FORMAT_B5G6R5_UNORM, PIPE_FORMAT_Z16_UNORM, PIPE_FORMAT_R8G8B8A8_SRGB,
    PIPE_FORMAT_R11G11B10_FLOAT, PIPE_FORMAT_Z32_FLOAT, PIPE_FORMAT_R16G16B16A16_FLOAT, PIPE_FORMAT_R32G32_UINT, PIPE_FORMAT_R32G32B32A32_FLOAT,
    PIPE_FORMAT_ETC2_RGB8, PIPE_FORMAT_ETC2_RGBA8, PIPE_FORMAT_ETC2_R11_UNORM, PIPE_FORMAT_ETC2_RG11_UNORM,
    PIPE_FORMAT_ASTC_4x4, PIPE_FORMAT_ASTC_5x4, PIPE_FORMAT_ASTC_5x5, PIPE_FORMAT_ASTC_6x5, PIPE_FORMAT_ASTC_6x6, PIPE_FORMAT_ASTC_8x5_SRGB, PIPE_FORMAT_ASTC_8x6, PIPE_FORMAT_ASTC_8x8,
    PIPE_FORMAT_ASTC_10x5, PIPE_FORMAT_ASTC_10x6, PIPE_FORMAT_ASTC_10x8, PIPE_FORMAT_ASTC_10x10, PIPE_FORMAT_ASTC_12x10, PIPE_FORMAT_ASTC_12x12,
};
struct image { struct mali_texture t; uint64_t offset, bytes; };
static uint32_t levels_of(const struct mali_texture *t) { return util_logbase2(MAX3(t->width, t->height, t->dimension == MALI_TEXTURE_DIMENSION_3D ? t->depth : 1)) + 1; }
static void place_image(struct image *i) {
    struct mali_place level[16];
    i->bytes = mali_texture_layout(&i->t, level);
    if (!i->bytes) printf("%s: no layout\n", util_format_name(i->t.format)), exit(1);
    i->offset = room(i->bytes, 128);
}
static struct image image(enum pipe_format f, unsigned samples) {
    struct image i = {.t = {.format = f, .tiled = rnd(4) != 0, .width = between(1, 90), .height = between(1, 70), .depth = 1, .layers = 1, .levels = 1, .samples = samples}};
    const unsigned kind = samples > 1 ? 2 + rnd(2) : rnd(6);
    i.t.dimension = kind < 1 ? MALI_TEXTURE_DIMENSION_1D : kind < 4 ? MALI_TEXTURE_DIMENSION_2D : kind < 5 ? MALI_TEXTURE_DIMENSION_CUBE : MALI_TEXTURE_DIMENSION_3D;
    if (samples > 1) i.t.tiled = true;
    if (kind == 0) i.t.height = 1, i.t.tiled = false;
    if (kind == 1 || kind == 3) i.t.layers = between(1, 5);
    if (kind == 4) i.t.height = i.t.width, i.t.layers = 6 * between(1, 2);
    if (kind == 5) i.t.depth = between(1, 20);
    if (kind && samples == 1) i.t.levels = between(1, levels_of(&i.t));
    place_image(&i);
    return i;
}
static uint32_t depth_of(const struct mali_texture *t, unsigned level) { return t->dimension == MALI_TEXTURE_DIMENSION_3D ? less(t->depth, level) : t->layers; }
static struct mali_blit_side side(const struct image *i, unsigned level, const uint32_t origin[3]) {
    return (struct mali_blit_side){.memory = memory(i->offset, i->bytes), .texture = &i->t, .level = level, .origin = {origin[0], origin[1], origin[2]}};
}
/* A start that is a multiple of a block, and a size that is one as well or goes to the edge */
static void region(uint32_t most, uint32_t block, uint32_t *from, uint32_t *size) {
    *from = rnd(DIV_ROUND_UP(most, block)) * block;
    *size = rnd(3) ? between(1, DIV_ROUND_UP(most - *from, block)) * block : most - *from;
    if (*size > most - *from && rnd(2)) *size = most - *from;
}

static void rows_case(enum pipe_format f) {
    begin_case();
    const struct image i = image(f, 1);
    const uint32_t block[2] = {util_format_get_blockwidth(f), util_format_get_blockheight(f)}, bytes = util_format_get_blocksize(f), level = rnd(i.t.levels);
    uint32_t o[3], n[3];
    region(less(i.t.width, level), block[0], &o[0], &n[0]), region(less(i.t.height, level), block[1], &o[1], &n[1]), region(depth_of(&i.t, level), 1, &o[2], &n[2]);
    const uint32_t odd = rnd(3) ? bytes : 1, across = DIV_ROUND_UP(n[0], block[0]), down = DIV_ROUND_UP(n[1], block[1]);
    const uint64_t row = across * bytes + rnd(5) * odd, whole = down * row + rnd(5) * odd, size = (n[2] - 1) * whole + (down - 1) * row + across * bytes, start = room(size, 16) + rnd(5) * odd;
    at += 64, noise();
    const bool up = rnd(2);
    const struct mali_blit_side rows = {.memory = memory(start, size), .row_bytes = down == 1 && n[2] == 1 && rnd(2) ? 0 : row, .image_bytes = n[2] == 1 && rnd(2) ? 0 : whole}, t = side(&i, level, o);
    snprintf(what, sizeof(what), "%s %s, %ux%ux%u, %u layers, %s, level %u of %u, %u %u %u + %u %u %u, rows of %llu and %llu from %#llx", up ? "rows to" : "rows from", util_format_short_name(f), i.t.width,
             i.t.height, i.t.depth, i.t.layers, i.t.tiled ? "tiles" : "linear", level, i.t.levels, o[0], o[1], o[2], n[0], n[1], n[2], (unsigned long long)row, (unsigned long long)whole, (unsigned long long)start);
    must(DO(mali_blit_texels(&blit, up ? &t : &rows, up ? &rows : &t, n)) == MALI_BLIT_OK, "refused");
    for (uint32_t z = 0; z < n[2]; z++) move_rows(&i.t, model + i.offset, level, o[2] + z, 0, o[0], o[1], n[0], n[1], model + start + z * whole, row, up);
    /* one byte less, one layer or one block more, a level too many: refused, and nothing written */
    struct mali_blit_side less_ = rows, other = t;
    less_.memory.bytes--;
    uint32_t more[3] = {n[0], n[1], depth_of(&i.t, level) - o[2] + 1};
    other.level = i.t.levels;
    must(mali_blit_texels(&blit, up ? &t : &less_, up ? &less_ : &t, n) == MALI_BLIT_INVALID, "a byte too few was taken");
    must(mali_blit_texels(&blit, up ? &t : &rows, up ? &rows : &t, more) == MALI_BLIT_INVALID, "a layer too many was taken");
    must(mali_blit_texels(&blit, up ? &other : &rows, up ? &rows : &other, n) == MALI_BLIT_INVALID, "a level too many was taken");
    more[2] = n[2], more[0] = DIV_ROUND_UP(less(i.t.width, level), block[0]) * block[0] - o[0] + 1;
    must(mali_blit_texels(&blit, up ? &t : &rows, up ? &rows : &t, more) == MALI_BLIT_INVALID, "a column too many was taken");
    end_case();
}

static void texture_case(enum pipe_format f, unsigned samples) {
    begin_case();
    const struct image a = image(f, samples), b = image(f, samples);
    const uint32_t block[2] = {util_format_get_blockwidth(f), util_format_get_blockheight(f)}, bytes = util_format_get_blocksize(f), la = rnd(a.t.levels), lb = rnd(b.t.levels);
    uint32_t oa[3], ob[3], n[3], m[3];
    const uint32_t ea[3] = {less(a.t.width, la), less(a.t.height, la), depth_of(&a.t, la)}, eb[3] = {less(b.t.width, lb), less(b.t.height, lb), depth_of(&b.t, lb)};
    for (int i = 0; i < 3; i++) { /* the smaller one of both, in blocks */
        const uint32_t k = i < 2 ? block[i] : 1;
        region(ea[i], k, &oa[i], &n[i]), region(eb[i], k, &ob[i], &m[i]);
        n[i] = MIN2(DIV_ROUND_UP(n[i], k), DIV_ROUND_UP(m[i], k)) * k;
    }
    noise();
    snprintf(what, sizeof(what), "%s, %u samples, %s level %u of %ux%ux%u/%u, %u %u %u, to %s level %u of %ux%ux%u/%u, %u %u %u, size %u %u %u", util_format_short_name(f), samples, a.t.tiled ? "tiles" : "linear", la,
             a.t.width, a.t.height, a.t.depth, a.t.layers, oa[0], oa[1], oa[2], b.t.tiled ? "tiles" : "linear", lb, b.t.width, b.t.height, b.t.depth, b.t.layers, ob[0], ob[1], ob[2], n[0], n[1], n[2]);
    const struct mali_blit_side from = side(&a, la, oa), to = side(&b, lb, ob);
    must(DO(mali_blit_texels(&blit, &to, &from, n)) == MALI_BLIT_OK, "refused");
    static uint8_t rows[128 * 128 * 16];
    for (uint32_t z = 0; z < n[2]; z++)
        for (unsigned s = 0; s < samples; s++) {
            const uint32_t row = DIV_ROUND_UP(n[0], block[0]) * bytes;
            move_rows(&a.t, model + a.offset, la, oa[2] + z, s, oa[0], oa[1], n[0], n[1], rows, row, false);
            move_rows(&b.t, model + b.offset, lb, ob[2] + z, s, ob[0], ob[1], n[0], n[1], rows, row, true);
        }
    end_case();
}

/* mali_blit_reach: all bytes that the model touches are in it, and it does not go beyond the texture. For rows it is exact */
static void reach_case(enum pipe_format f, unsigned samples) {
    at = 0, cases++;
    const struct image i = image(f, samples);
    const uint32_t block[2] = {util_format_get_blockwidth(f), util_format_get_blockheight(f)}, bytes = util_format_get_blocksize(f), level = rnd(i.t.levels);
    uint32_t o[3], n[3];
    region(less(i.t.width, level), block[0], &o[0], &n[0]), region(less(i.t.height, level), block[1], &o[1], &n[1]), region(depth_of(&i.t, level), 1, &o[2], &n[2]);
    const struct mali_blit_side t = side(&i, level, o);
    snprintf(what, sizeof(what), "reach of %s, %ux%ux%u, %u layers, %u samples, level %u of %u, layers %u + %u", util_format_short_name(f), i.t.width, i.t.height, i.t.depth, i.t.layers, samples, level,
             i.t.levels, o[2], n[2]);
    const uint32_t across = DIV_ROUND_UP(n[0], block[0]) * bytes, down = DIV_ROUND_UP(n[1], block[1]);
    uint8_t *const pixels = calloc(1, i.bytes), *const rows = malloc((uint64_t)across * down);
    memset(rows, 0xff, (uint64_t)across * down);
    for (uint32_t z = 0; z < n[2]; z++)
        for (unsigned s = 0; s < samples; s++) move_rows(&i.t, pixels, level, o[2] + z, s, o[0], o[1], n[0], n[1], rows, across, true);
    uint64_t from, size, first = 0, end = i.bytes;
    while (first < i.bytes && !pixels[first]) first++;
    while (end > first && !pixels[end - 1]) end--;
    must(mali_blit_reach(&t, NULL, n, &from, &size), "refused");
    must(from <= first && from + size >= end, "bytes outside of it are touched");
    must(from + size <= i.bytes, "it goes beyond the texture");
    const uint64_t row = across + rnd(9), whole = row * down + rnd(9), want = (n[2] - 1) * whole + (down - 1) * row + across;
    struct mali_blit_side r = {.memory = memory(0, want), .row_bytes = row, .image_bytes = whole};
    must(mali_blit_reach(&r, &i.t, n, &from, &size) && from == 0 && size == want, "of rows");
    r.memory.bytes--;
    must(!mali_blit_reach(&r, &i.t, n, &from, &size), "of rows in a buffer that is too short");
    free(pixels), free(rows);
}

static void bytes_case(void) {
    begin_case();
    const uint32_t n = rnd(3) ? between(1, 80) : between(1, 5000);
    const uint64_t to = room(n + 40, 16) + rnd(33), from = room(n + 40, 16) + rnd(33);
    const bool fill = rnd(2);
    const uint8_t value = (uint8_t)rnd(256);
    const struct mali_blit_memory t = memory(to, n), f = memory(from, n), short_ = memory(from, n - 1);
    noise();
    snprintf(what, sizeof(what), "%s %u bytes, to %#llx from %#llx", fill ? "fill" : "copy", n, (unsigned long long)to, (unsigned long long)from);
    must(DO(fill ? mali_blit_fill(&blit, &t, value) : mali_blit_bytes(&blit, &t, &f)) == MALI_BLIT_OK, "refused");
    if (fill) memset(model + to, value, n);
    else memcpy(model + to, model + from, n);
    must(mali_blit_bytes(&blit, &t, &short_) == MALI_BLIT_INVALID, "a byte too few was taken");
    end_case();
}

/* ---- order ---- */

static void chain_case(void) { /* many copies among few places, some on top of one another. The model does them one by one */
    begin_case();
    struct image i = {.t = {.format = PIPE_FORMAT_R8G8B8A8_UNORM, .dimension = MALI_TEXTURE_DIMENSION_2D, .tiled = true, .width = 64, .height = 64, .depth = 1, .layers = 2, .levels = 3, .samples = 1}};
    place_image(&i);
    const uint64_t buffer = room(1 << 14, 16);
    noise();
    const unsigned n = between(2, 40);
    most_jobs = rnd(3) ? MOST_JOBS : between(1, 5), finish(); /* finish() makes the next recorder, which has to know the limit */
    snprintf(what, sizeof(what), "%u copies in a row", n);
    for (unsigned k = 0; k < n; k++) {
        const uint32_t bytes = between(1, 900), level = rnd(3), e = 64 >> level, w = between(1, e), h = between(1, e), o[3] = {rnd(e - w + 1), rnd(e - h + 1), rnd(2)}, size[3] = {w, h, 1};
        uint64_t to = rnd((1 << 14) - 900), from = rnd((1 << 14) - 900);
        const unsigned row = 4 * w, kind = rnd(4);
        if (kind > 1) from &= ~3ull, from = MIN2(from, (1 << 14) - h * row);
        const struct mali_blit_side t = side(&i, level, o), rows = {.memory = memory(buffer + from, (1 << 14) - from), .row_bytes = row};
        enum mali_blit_result r = MALI_BLIT_OK;
        if (kind == 0) {
            const struct mali_blit_memory m = memory(buffer + to, bytes);
            r = DO(mali_blit_fill(&blit, &m, (uint8_t)k)), memset(model + buffer + to, (int)k, bytes);
        } else if (kind == 1) {
            if (to < from + bytes && from < to + bytes) continue; /* Metal does not allow it */
            const struct mali_blit_memory m = memory(buffer + to, bytes), f = memory(buffer + from, bytes);
            r = DO(mali_blit_bytes(&blit, &m, &f)), memcpy(model + buffer + to, model + buffer + from, bytes);
        } else {
            r = DO(mali_blit_texels(&blit, kind == 2 ? &t : &rows, kind == 2 ? &rows : &t, size));
            move_rows(&i.t, model + i.offset, level, o[2], 0, o[0], o[1], w, h, model + buffer + from, row, kind == 2);
        }
        must(r == MALI_BLIT_OK, "refused");
    }
    most_jobs = MOST_JOBS, end_case();
}
static void count_barriers(const char *name, unsigned want) {
    snprintf(what, sizeof(what), "%s", name);
    if (counts && barriers != want && bad++ < 20) printf("WRONG %s: %u barriers and not %u\n", name, barriers, want);
    end_case();
}
static void order_cases(void) {
    struct image i = {.t = {.format = PIPE_FORMAT_R8G8B8A8_UNORM, .dimension = MALI_TEXTURE_DIMENSION_2D, .tiled = true, .width = 256, .height = 256, .depth = 1, .layers = 4, .levels = 9, .samples = 1}};
#define START(name) begin_case(), place_image(&i), noise(), barriers = 0, snprintf(what, sizeof(what), "%s", name)
    const uint32_t size[3] = {20, 20, 1};
    START("pieces beside each other");
    const uint64_t rows = room(1 << 16, 16);
    noise();
    for (unsigned k = 0; k < 36; k++) { /* an atlas: all in the same tiles, rows and bytes from first to last */
        const uint32_t o[3] = {20 * (k % 6), 20 * (k / 6), 1};
        const struct mali_blit_side t = side(&i, 0, o), r = {.memory = memory(rows + 1600 * k, 1600), .row_bytes = 80};
        must(mali_blit_texels(&blit, &t, &r, size) == MALI_BLIT_OK, "refused");
        move_rows(&i.t, model + i.offset, 0, 1, 0, o[0], o[1], 20, 20, model + rows + 1600 * k, 80, true);
    }
    for (unsigned k = 0; k < 6; k++) { /* other layers and levels; reading the same twice */
        const uint32_t o[3] = {0, 0, k % 3 ? 2 + k % 2 : 1};
        if (k == 4) continue;
        const struct mali_blit_side t = side(&i, k % 3 ? k : 1, o), r = {.memory = memory(rows, 1600), .row_bytes = 80};
        if (k == 3) continue;
        must(mali_blit_texels(&blit, &t, &r, (const uint32_t[3]){8, 8, 1}) == MALI_BLIT_OK, "refused");
        move_rows(&i.t, model + i.offset, k % 3 ? k : 1, o[2], 0, 0, 0, 8, 8, model + rows, 80, true);
    }
    const struct mali_blit_memory a = memory(rows + 60000, 7), c = memory(rows + 60007, 9);
    mali_blit_fill(&blit, &a, 1), mali_blit_fill(&blit, &c, 2), memset(model + rows + 60000, 1, 7), memset(model + rows + 60007, 2, 9);
    count_barriers("pieces beside each other", 0);

    START("one texel on top of another copy");
    const struct mali_blit_side t = side(&i, 0, (const uint32_t[3]){0, 0, 0}), u = side(&i, 0, (const uint32_t[3]){19, 19, 0}), v = side(&i, 0, (const uint32_t[3]){100, 100, 0});
    must(mali_blit_texels(&blit, &v, &t, size) == MALI_BLIT_OK && mali_blit_texels(&blit, &u, &v, size) == MALI_BLIT_OK, "refused"); /* reads what was written */
    static uint8_t line[1600];
    move_rows(&i.t, model + i.offset, 0, 0, 0, 0, 0, 20, 20, line, 80, false), move_rows(&i.t, model + i.offset, 0, 0, 0, 100, 100, 20, 20, line, 80, true);
    move_rows(&i.t, model + i.offset, 0, 0, 0, 19, 19, 20, 20, line, 80, true);
    count_barriers("one texel on top of another copy", 1);

    START("two addresses of the same bytes"); /* a surface that two textures show */
    const uint64_t p = room(64, 16);
    noise();
    struct mali_blit_memory x = memory(p, 32), y = memory(p, 32), z = memory(p + 32, 32);
    x.same = y.same = 1ull << 63, z.same = 5;
    must(mali_blit_fill(&blit, &x, 7) == MALI_BLIT_OK && mali_blit_bytes(&blit, &z, &y) == MALI_BLIT_OK, "refused");
    memset(model + p, 7, 64);
    count_barriers("two addresses of the same bytes", 1);
}

/* ---- mipmaps ---- */

static const enum pipe_format FILTERED[] = {
    PIPE_FORMAT_R8_UNORM, PIPE_FORMAT_R8_SNORM, PIPE_FORMAT_A8_UNORM, PIPE_FORMAT_R8G8_UNORM, PIPE_FORMAT_R16_UNORM, PIPE_FORMAT_R16_FLOAT, PIPE_FORMAT_B5G6R5_UNORM, PIPE_FORMAT_B5G5R5A1_UNORM,
    PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_FORMAT_R8G8B8A8_SRGB, PIPE_FORMAT_B8G8R8A8_UNORM, PIPE_FORMAT_B8G8R8A8_SRGB, PIPE_FORMAT_R8G8B8A8_SNORM, PIPE_FORMAT_R10G10B10A2_UNORM,
    PIPE_FORMAT_B10G10R10A2_UNORM, PIPE_FORMAT_R11G11B10_FLOAT, PIPE_FORMAT_R9G9B9E5_FLOAT, PIPE_FORMAT_R16G16_SNORM, PIPE_FORMAT_R16G16B16A16_UNORM, PIPE_FORMAT_R16G16B16A16_FLOAT,
    PIPE_FORMAT_R32_FLOAT, PIPE_FORMAT_R32G32B32A32_FLOAT,
};
/* How far 'got' is from 'want', in steps of the format. 'want' is not rounded */
/* Whole steps are rounded to the nearest one; but llvmpipe decodes sRGB with a polynomial, and the shared exponent and the 11 bit floats are cut off */
static double most_off(enum pipe_format f) { return util_format_is_float(f) || util_format_is_srgb(f) ? 1.01 : 0.6; }
static double off(enum pipe_format f, const uint8_t *got, const float want[4]) {
    const struct util_format_description *d = util_format_description(f);
    float g[4], most = 0;
    util_format_unpack_rgba(f, g, got, 1);
    for (int i = 0; i < 4; i++) {
        const int c = d->swizzle[i];
        if (c > 3) continue;
        double w = want[i], h = g[i], step;
        if (d->layout != UTIL_FORMAT_LAYOUT_PLAIN) step = MAX3(fabsf(want[0]), fabsf(want[1]), fabsf(want[2])) / (f == PIPE_FORMAT_R9G9B9E5_FLOAT ? 256 : 32) + 1e-5; /* they round down */
        else if (d->channel[c].type == UTIL_FORMAT_TYPE_FLOAT) step = fabs(w) * (d->channel[c].size == 16 ? 1.0 / 1024 : 1e-6) + (d->channel[c].size == 16 ? 6e-8 : 1e-12);
        else {
            step = 1.0 / ((1ull << (d->channel[c].size - (d->channel[c].type == UTIL_FORMAT_TYPE_SIGNED))) - 1);
            if (d->colorspace == UTIL_FORMAT_COLORSPACE_SRGB && i < 3) w = util_format_linear_to_srgb_float((float)w), h = util_format_linear_to_srgb_float((float)h);
        }
        most = MAX2(most, (float)(fabs(w - h) / step));
    }
    return most;
}
static double worst;
static void mipmap_case(enum pipe_format f) {
    begin_case();
    struct image i;
    do at = 0, i = image(f, 1); while (i.t.levels == 1 && i.t.width + i.t.height > 2);
    const uint32_t bytes = util_format_get_blocksize(f), first = rnd(i.t.levels), levels = between(1, i.t.levels - first), first_layer = rnd(i.t.layers), layers = between(1, i.t.layers - first_layer);
    const bool volume = i.t.dimension == MALI_TEXTURE_DIMENSION_3D;
    noise();
    snprintf(what, sizeof(what), "mipmaps of %s, %ux%ux%u, %s, levels %u + %u of %u, layers %u + %u of %u", util_format_short_name(f), i.t.width, i.t.height, i.t.depth, i.t.tiled ? "tiles" : "linear", first, levels,
             i.t.levels, first_layer, layers, i.t.layers);
    for (uint64_t k = 0; k + bytes <= i.bytes; k += bytes) { /* numbers, and not just any bits */
        float c[4];
        for (int n = 0; n < 4; n++) c[n] = (float)rnd(65536) / 65535;
        if (util_format_is_snorm(f)) for (int n = 0; n < 4; n++) c[n] = 2 * c[n] - 1;
        if (util_format_is_float(f)) for (int n = 0; n < 4; n++) c[n] *= (float)(1 << rnd(8));
        util_format_pack_rgba(f, real + i.offset + k, c, 1);
    }
    memcpy(model, real, at + 256);
    const struct mali_blit_memory m = memory(i.offset, i.bytes);
    const struct mali_view v = {.format = f, .dimension = i.t.dimension, .first_level = first, .levels = levels, .first_layer = volume ? 0 : first_layer, .layers = volume ? 1 : layers};
    must(DO(mali_blit_mipmaps(&blit, &m, &i.t, &v)) == MALI_BLIT_OK, "refused");
    finish();
    if (dry) return end_case();
    static uint8_t up[20][96 * 96 * 16], got[20][96 * 96 * 16];
    for (uint32_t l = first + 1; l < first + levels; l++) {
        const uint32_t s[3] = {less(i.t.width, l - 1), less(i.t.height, l - 1), volume ? less(i.t.depth, l - 1) : 1}, n[3] = {less(i.t.width, l), less(i.t.height, l), volume ? less(i.t.depth, l) : layers};
        const uint32_t base = volume ? 0 : first_layer, above = volume ? s[2] : layers;
        /* from what the kernels have made of the level above, so that no mistakes add up */
        for (uint32_t z = 0; z < above; z++) move_rows(&i.t, real + i.offset, l - 1, base + z, 0, 0, 0, s[0], s[1], up[z], s[0] * bytes, false);
        for (uint32_t z = 0; z < n[2]; z++) move_rows(&i.t, real + i.offset, l, base + z, 0, 0, 0, n[0], n[1], got[z], n[0] * bytes, false);
        for (uint32_t z = 0; z < n[2]; z++)
            for (uint32_t y = 0; y < n[1]; y++)
                for (uint32_t x = 0; x < n[0]; x++) {
                    const uint32_t a[3] = {x, y, z};
                    double lo[3], hi[3], sum[4] = {0};
                    for (int k = 0; k < 3; k++) lo[k] = (double)a[k] * s[k] / n[k], hi[k] = (double)(a[k] + 1) * s[k] / n[k];
                    if (!volume) lo[2] = z, hi[2] = z + 1;
                    for (uint32_t zz = (uint32_t)lo[2]; zz < hi[2] - 1e-9; zz++)
                        for (uint32_t yy = (uint32_t)lo[1]; yy < hi[1] - 1e-9; yy++)
                            for (uint32_t xx = (uint32_t)lo[0]; xx < hi[0] - 1e-9; xx++) {
                                const double part = (MIN2(hi[0], xx + 1.0) - MAX2(lo[0], xx)) * (MIN2(hi[1], yy + 1.0) - MAX2(lo[1], yy)) * (MIN2(hi[2], zz + 1.0) - MAX2(lo[2], zz)) /
                                                    ((hi[0] - lo[0]) * (hi[1] - lo[1]) * (hi[2] - lo[2]));
                                float c[4];
                                util_format_unpack_rgba(f, c, up[zz] + (yy * s[0] + xx) * bytes, 1);
                                for (int k = 0; k < 4; k++) sum[k] += part * c[k];
                            }
                    const float want[4] = {(float)sum[0], (float)sum[1], (float)sum[2], (float)sum[3]};
                    const double far = off(f, got[z] + (y * n[0] + x) * bytes, want);
                    worst = MAX2(worst, far);
                    if (far > most_off(f) && bad++ < 20) printf("WRONG %s: level %u at %u %u %u is %.2f steps off\n", what, l, x, y, z, far);
                }
        for (uint32_t z = 0; z < n[2]; z++) move_rows(&i.t, model + i.offset, l, base + z, 0, 0, 0, n[0], n[1], got[z], n[0] * bytes, true); /* all else has to be as before */
    }
    end_case();
}
static void mipmap_order(void) { /* make them, change the first level, make them again, and copy what came out */
    begin_case();
    struct image i = {.t = {.format = PIPE_FORMAT_R8_UNORM, .dimension = MALI_TEXTURE_DIMENSION_2D, .tiled = true, .width = 32, .height = 32, .depth = 1, .layers = 1, .levels = 6, .samples = 1}};
    place_image(&i);
    const uint64_t rows = room(1024, 16), one = room(1, 16);
    noise(), memset(real + rows, 200, 1024), memset(model + rows, 200, 1024);
    snprintf(what, sizeof(what), "mipmaps twice");
    nexts = 0;
    const struct mali_blit_memory m = memory(i.offset, i.bytes);
    const struct mali_view v = {.format = i.t.format, .dimension = i.t.dimension, .levels = 6, .layers = 1};
    const struct mali_blit_side t = side(&i, 0, (const uint32_t[3]){0}), last = side(&i, 5, (const uint32_t[3]){0}), r = {.memory = memory(rows, 1024), .row_bytes = 32}, o = {.memory = memory(one, 1)};
    must(DO(mali_blit_mipmaps(&blit, &m, &i.t, &v)) == MALI_BLIT_OK && DO(mali_blit_texels(&blit, &t, &r, (const uint32_t[3]){32, 32, 1})) == MALI_BLIT_OK && !nexts, "refused");
    must(DO(mali_blit_mipmaps(&blit, &m, &i.t, &v)) == MALI_BLIT_OK && nexts == 1, "read again in the same chain");
    must(DO(mali_blit_texels(&blit, &o, &last, (const uint32_t[3]){1, 1, 1})) == MALI_BLIT_OK, "refused");
    for (unsigned l = 0; l < 6; l++) {
        static uint8_t all[1024];
        memset(all, 200, sizeof(all)), move_rows(&i.t, model + i.offset, l, 0, 0, 0, 0, 32 >> l, 32 >> l, all, 32, true);
    }
    model[one] = 200;
    end_case();
    struct mali_texture samples = i.t, whole = i.t;
    samples.samples = 4, samples.levels = 1, whole.format = PIPE_FORMAT_R8_UINT;
    const struct mali_view w = {.format = whole.format, .dimension = i.t.dimension, .levels = 6, .layers = 1};
    must(mali_blit_mipmaps(&blit, &m, &whole, &w) == MALI_BLIT_INVALID, "mipmaps of whole numbers");
    const struct mali_blit_side s = {.memory = m, .texture = &samples};
    must(mali_blit_texels(&blit, &s, &r, (const uint32_t[3]){1, 1, 1}) == MALI_BLIT_INVALID, "rows to samples");
}

/* ---- all ---- */

static void all_cases(unsigned rounds) {
#define PART(name, run) do { const unsigned c_ = cases, b_ = bad; run; printf("%-28s %6u cases, %u wrong\n", name, cases - c_, bad - b_); } while (0)
    PART("bytes", for (unsigned i = 0; i < 40 * rounds; i++) bytes_case());
    PART("rows and textures", for (unsigned i = 0; i < rounds; i++) for (unsigned f = 0; f < ARRAY_SIZE(FORMATS); f++) rows_case(FORMATS[f]));
    PART("textures", for (unsigned i = 0; i < rounds; i++) for (unsigned f = 0; f < ARRAY_SIZE(FORMATS); f++) texture_case(FORMATS[f], 1));
    PART("4 samples", for (unsigned i = 0; i < rounds; i++) for (unsigned f = 0; f < ARRAY_SIZE(FORMATS); f++) if (!util_format_is_compressed(FORMATS[f])) texture_case(FORMATS[f], 4));
    PART("ranges", for (unsigned i = 0; i < 4 * rounds; i++) for (unsigned f = 0; f < ARRAY_SIZE(FORMATS); f++) reach_case(FORMATS[f], util_format_is_compressed(FORMATS[f]) || rnd(4) ? 1 : 4));
    PART("order", order_cases(); for (unsigned i = 0; i < 10 * rounds; i++) chain_case());
    PART("mipmaps", mipmap_order(); for (unsigned i = 0; i < rounds; i++) for (unsigned f = 0; f < ARRAY_SIZE(FILTERED); f++) mipmap_case(FILTERED[f]));
}
