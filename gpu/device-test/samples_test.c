/* Draws with 4 samples per pixel on the Mali-G57, and with depth and stencil in one texture, and checks every sample.
 * samples_test FOLDER: the folder has samples/NAME.ll assembled as NAME.air. What each sample should be is worked out here,
 * from the triangle and Metal's sample positions. Memory is laid out as the plug-in does it. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "air_stage_input.h"
#include "mfcs.h"
#include "panfrost_bo.h"

enum { W = 70, H = 45, A8 = 1, R8 = 10, BGRA8 = 80, BGRA8_SRGB = 81, RGBA16F = 115, R32F = 55, RGBA32F = 125, Z32F = 252, Z32F_S8 = 260, X32_S8 = 261, MS = 6 };
typedef struct { float c[4]; } px;
typedef struct { uint32_t bo; uint8_t *p; uint32_t pf, bpp, pitch, samples; } tex;
static const char *folder;
static int failures, only = 4; /* channels that count */
static const float at[4][2] = {{.375f, .125f}, {.875f, .375f}, {.125f, .625f}, {.625f, .875f}}; /* Metal's */
/* in pixels; no edge goes through a sample */
static const float big[3][2] = {{3.3f, 2.2f}, {66.1f, 9.7f}, {20.4f, 43.6f}}, small[3][2] = {{30.2f, 1.1f}, {60.7f, 40.3f}, {8.6f, 30.9f}};
static const px back = {{.2f, .4f, .6f, 1}}, one = {{1, 0, .5f, 1}}, two = {{0, .8f, .1f, 1}};

static int inside(const float t[3][2], int x, int y, int s, int n) {
    const float px_ = x + (n > 1 ? at[s][0] : .5f), py = y + (n > 1 ? at[s][1] : .5f);
    int sign = 0;
    for (int i = 0; i < 3; i++) {
        const float *a = t[i], *b = t[(i + 1) % 3];
        sign += (b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (px_ - a[0]) > 0 ? 1 : -1;
    }
    return abs(sign) == 3;
}

static void *air(const char *name, size_t *size) {
    char path[600];
    snprintf(path, sizeof(path), "%s/%s.air", folder, name);
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END), *size = (size_t)ftell(f), rewind(f);
    void *p = malloc(*size);
    if (fread(p, 1, *size, f) != *size) exit(2);
    fclose(f);
    return p;
}

static tex texture(uint32_t pf, uint32_t samples) {
    tex t = {.pf = pf, .samples = samples, .bpp = pf == RGBA32F ? 16 : pf == RGBA16F || pf == Z32F_S8 ? 8 : pf == A8 || pf == R8 ? 1 : 4};
    t.pitch = pf == Z32F_S8 ? mfrp_zs_pitch(W, H) : (W * t.bpp + 63) & ~63u;
    void *p;
    t.bo = bo_new((uint64_t)t.pitch * H * samples, &p), t.p = p;
    if (!t.bo) { perror("memory"); exit(2); }
    memset(t.p, 0xEE, (size_t)t.pitch * H * samples);
    return t;
}

static struct mfrp_attachment attach(const tex *t, int load, int store, px clear) {
    return (struct mfrp_attachment){.pixel_format = t->pf, .handle = t->bo, .width = W, .height = H, .pitch = t->pitch, .load = (uint8_t)load,
                                    .store = (uint8_t)store, .clear = {clear.c[0], clear.c[1], clear.c[2], clear.c[3]}};
}
static void resolve_to(struct mfrp_attachment *a, const tex *t) { a->resolve = 1, a->resolve_handle = t->bo, a->resolve_pitch = t->pitch; }

struct shape { const float (*t)[2]; float z; const char *fragment; px color; struct mfrp_draw_state state; int blend, coverage; float w; int only_reads; const float (*next)[2]; int instances; const char *vertex; };

static int pass(const char *test, struct mfrp_pass_desc d, const struct shape *shapes, int n) {
    char err[1024] = "";
    d.width = W, d.height = H, d.layers = 1;
    struct mfrp_pass *p = mfrp_pass_begin(&d, err, sizeof(err));
    int ok = p != NULL;
    for (int i = 0; ok && i < n; i++) {
        const struct shape *s = &shapes[i];
        struct mfrp_pipeline_desc pd = {.vs_name = s->vertex ? s->vertex : "place", .fs_name = s->fragment, .sample_count = d.samples, .rasterization_enabled = 1, .alpha_to_coverage = (uint8_t)s->coverage};
        pd.vs_bitcode = air(pd.vs_name, &pd.vs_size), pd.fs_bitcode = air(s->fragment, &pd.fs_size);
        if (d.color[0].pixel_format) pd.color[0] = (struct mfrp_color_desc){.pixel_format = d.color[0].pixel_format, .write_mask = s->only_reads ? 0 : 15};
        struct mfrp_draw_state st = s->state;
        if (!(st.pipeline = mfrp_pipeline_create(&pd, err, sizeof(err)))) { ok = 0; break; }
        st.viewport[2] = W, st.viewport[3] = H, st.viewport[5] = 1;
        float v[6][4];
        const int corners = s->next ? 6 : 3; /* two triangles in one draw */
        for (int k = 0; k < corners; k++) {
            const float *xy = k < 3 ? s->t[k] : s->next[k - 3];
            v[k][0] = xy[0] / W * 2 - 1, v[k][1] = 1 - xy[1] / H * 2, v[k][2] = s->z, v[k][3] = 1;
        }
        for (int k = 0; s->w && k < corners; k++) for (int c = 0; c < 4; c++) v[k][c] *= s->w;
        st.vs.buffers[0].bytes = v, st.vs.buffers[0].bytes_len = sizeof(v);
        st.fs.buffers[0].bytes = &s->color, st.fs.buffers[0].bytes_len = sizeof(px);
        const struct mfrp_draw dr = {.primitive = 3, .vertex_count = (uint32_t)corners, .instance_count = s->instances ? (uint32_t)s->instances : 1};
        ok = mfrp_draw(p, &st, &dr, err, sizeof(err));
    }
    uint64_t us;
    if (ok) ok = mfrp_pass_end(p, &us, err, sizeof(err));
    else if (p) mfrp_pass_abort(p);
    if (!ok) printf("FAIL %-44s %s\n", test, err), failures++;
    return ok;
}

/* what a shader reads: 4 values a pixel */
static px *shader_reads(const char *test, const char *kernel, const tex *t, uint32_t pf, uint32_t samples) {
    static uint32_t bo;
    static void *out;
    char err[1024] = "";
    size_t size;
    if (!bo && !(bo = bo_new(W * H * 4 * sizeof(px), &out))) exit(2);
    memset(out, 0xEE, W * H * 4 * sizeof(px));
    void *code = air(kernel, &size);
    struct mfcs_pipeline *p = mfcs_pipeline_create(code, size, kernel, NULL, err, sizeof(err));
    static struct mfcs_bindings b;
    const uint32_t width = W;
    memset(&b, 0, sizeof(b));
    b.buffers[0] = (struct mfcs_buffer){.handle = bo, .size = W * H * 4 * sizeof(px)};
    b.buffers[1] = (struct mfcs_buffer){.bytes = &width, .bytes_len = 4};
    b.textures[0] = (struct mfcs_texture){.handle = t->bo, .width = W, .height = H, .pitch = t->pitch, .pixel_format = pf, .layers = 1, .levels = 1, .kind = samples > 1 ? MS : 0};
    b.samplers[0] = (struct mfcs_sampler){.valid = 1, .min_linear = 1, .mag_linear = 1, .normalized = 1};
    if (p && mfcs_dispatch(p, &b, (const uint32_t[3]){W, H, samples}, (const uint32_t[3]){1, 1, 1}, NULL, err, sizeof(err))) return out;
    printf("FAIL %-44s %s\n", test, err), failures++;
    return NULL;
}

static float half(uint16_t h) { return (h >> 10 & 31) == 31 ? (h & 1023 ? NAN : h >> 15 ? -INFINITY : INFINITY) : (h >> 15 ? -1.f : 1.f) * ((h >> 10 & 31) ? ldexpf((float)((h & 1023) | 1024), (h >> 10 & 31) - 25) : ldexpf((float)(h & 1023), -24)); }
static float from_srgb(float v) { return v <= .04045f ? v / 12.92f : powf((v + .055f) / 1.055f, 2.4f); }
static px pixel(const tex *t, int x, int y) { /* of a texture with one sample; sRGB comes linear */
    const uint8_t *p = t->p + y * t->pitch + x * t->bpp;
    px r = {{0, 0, 0, 1}};
    if (t->pf == RGBA16F) for (int c = 0; c < 4; c++) r.c[c] = half(((const uint16_t *)p)[c]);
    else if (t->pf == Z32F || t->pf == R32F) memcpy(r.c, p, 4);
    else if (t->pf == RGBA32F) memcpy(r.c, p, 16);
    else {
        r = (px){{p[2] / 255.f, p[1] / 255.f, p[0] / 255.f, p[3] / 255.f}};
        if (t->pf == BGRA8_SRGB) for (int c = 0; c < 3; c++) r.c[c] = from_srgb(r.c[c]);
    }
    return r;
}

typedef px (*expected)(int x, int y, int s);
static px average(expected f, int x, int y) {
    px r = {{0}};
    for (int s = 0; s < 4; s++) for (int c = 0; c < 4; c++) r.c[c] += f(x, y, s).c[c] / 4;
    return r;
}
static void check(const char *test, const px *got, const tex *t, expected want, int averaged, int samples, float limit) {
    int wrong = 0, edges = 0;
    float worst = 0;
    char where[200] = "";
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            for (int s = 0; s < samples; s++) {
                const px w = averaged ? average(want, x, y) : want(x, y, s), g = got ? got[(y * W + x) * 4 + s] : pixel(t, x, y);
                float off = 0;
                for (int c = 0; c < only; c++) { const float d = fabsf(w.c[c] - g.c[c]); if (!(d <= off)) off = isnan(d) ? 1e9f : d; }
                if (averaged) edges += memcmp(&w, &(px){{want(x, y, 0).c[0], want(x, y, 0).c[1], want(x, y, 0).c[2], want(x, y, 0).c[3]}}, sizeof(w)) != 0;
                wrong += off > limit;
                if (off > worst) {
                    worst = off;
                    snprintf(where, sizeof(where), " at %d,%d sample %d: %g %g %g %g, not %g %g %g %g", x, y, s, g.c[0], g.c[1], g.c[2], g.c[3], w.c[0], w.c[1], w.c[2], w.c[3]);
                }
            }
    printf("%s %-44s %d wrong, %d mixed pixels, worst off by %.4f%s\n", wrong ? "FAIL" : "ok  ", test, wrong, edges, worst, wrong ? where : "");
    failures += wrong != 0;
}

static px e_one(int x, int y, int s) { return inside(big, x, y, s, 4) ? one : back; }
static px e_two(int x, int y, int s) { return inside(small, x, y, s, 4) ? two : e_one(x, y, s); }
static px e_near(int x, int y, int s) { return inside(big, x, y, s, 4) ? one : inside(small, x, y, s, 4) ? two : back; } /* one is nearer */
static px e_each(int x, int y, int s) { return inside(big, x, y, s, 4) ? (px){{s / 4.f, 1 - s / 4.f, s == 2, 1}} : back; }
static px e_depth(int x, int y, int s) { return (px){{inside(big, x, y, s, 4) ? .25f : inside(small, x, y, s, 4) ? .5f : 1, 0, 0, 1}}; }
/* [[position]]: the middle of the pixel, the depth, 1 / w. Each sample's own shader gets the middle, too */
static px e_where(int x, int y, int s) { return inside(big, x, y, 0, 1) ? (px){{x + .5f, y + .5f, .25f, .5f}} : back; }
static px e_where4(int x, int y, int s) { return inside(big, x, y, s, 4) ? (px){{x + .5f, y + .5f, .25f + s, .5f}} : back; }
static px e_cut(int x, int y, int s) { return x >= W / 2 && inside(big, x, y, 0, 1) ? one : back; }
static px e_which(int x, int y, int s) { return inside(small, x, y, 0, 1) ? (px){{1, .5f, 0, 1}} : inside(big, x, y, 0, 1) ? (px){{0, .5f, 0, 1}} : back; }
/* a shader that reads the colour of the target, stores it elsewhere, and returns nothing */
static px e_taken(int x, int y, int s) { return inside(big, x, y, 0, 1) ? (px){{x / 255.f, y / 255.f, .2f, 1}} : back; }
/* a shader that brings its depth nearer (0.4 to 0.2) or farther (0.2 to 0.6), behind or before what has 0.25 */
static px e_less(int x, int y, int s) { return inside(small, x, y, 0, 1) ? two : inside(big, x, y, 0, 1) ? one : back; }
static px e_less_z(int x, int y, int s) { return (px){{inside(small, x, y, 0, 1) ? .2f : inside(big, x, y, 0, 1) ? .25f : 1, 0, 0, 1}}; }
static px e_greater(int x, int y, int s) { return inside(big, x, y, 0, 1) ? one : inside(small, x, y, 0, 1) ? two : back; }
static px e_greater_z(int x, int y, int s) { return (px){{inside(big, x, y, 0, 1) ? .25f : inside(small, x, y, 0, 1) ? .6f : 1, 0, 0, 1}}; }
static px e_depth0(int x, int y, int s) { return e_depth(x, y, 0); }
static px e_depth1(int x, int y, int s) { return (px){{inside(big, x, y, 0, 1) ? .25f : 1, 0, 0, 1}}; }
static px e_stencil1(int x, int y, int s) { const float v = inside(big, x, y, 0, 1) ? 7 : 3; return (px){{v, 0, 0, 1}}; }
static px e_stencil4(int x, int y, int s) { const float v = inside(big, x, y, s, 4) ? 7 : 3; return (px){{v, 0, 0, 1}}; }
static px e_masked1(int x, int y, int s) { return inside(big, x, y, 0, 1) && inside(small, x, y, 0, 1) ? two : back; }
static px e_masked4(int x, int y, int s) { return inside(big, x, y, s, 4) && inside(small, x, y, s, 4) ? two : back; }

static tex wavy;
static px e_filtered(int x, int y, int s) { /* the kernel samples at (x + 0.5) / 64 of the whole */
    const float u = (x + .5f) / 64 * W - .5f, v = (y + .5f) / 64 * H - .5f;
    const int i = (int)floorf(u), j = (int)floorf(v);
    px r = {{0}};
    for (int k = 0; k < 4; k++) {
        const int cx = i + (k & 1), cy = j + (k >> 1);
        const float w = (k & 1 ? u - i : 1 - (u - i)) * (k >> 1 ? v - j : 1 - (v - j));
        const px p = pixel(&wavy, cx < 0 ? 0 : cx > W - 1 ? W - 1 : cx, cy < 0 ? 0 : cy > H - 1 ? H - 1 : cy);
        for (int c = 0; c < 4; c++) r.c[c] += w * p.c[c];
    }
    return r;
}

/* One element of a buffer in Metal's attribute format 'f', worked out from the names of the formats: 4 values, floats or integers */
static void attribute(unsigned f, const uint8_t *p, float *v, uint32_t *w) {
    static const char *const names[] = {[1] = "u8 2", "u8 3", "u8 4", "i8 2", "i8 3", "i8 4", "U8 2", "U8 3", "U8 4", "I8 2", "I8 3", "I8 4", "u1 2", "u1 3", "u1 4", "i1 2", "i1 3", "i1 4",
        "U1 2", "U1 3", "U1 4", "I1 2", "I1 3", "I1 4", "h1 2", "h1 3", "h1 4", "f3 1", "f3 2", "f3 3", "f3 4", "i3 1", "i3 2", "i3 3", "i3 4", "u3 1", "u3 2", "u3 3", "u3 4",
        [42] = "U8 4", [45] = "u8 1", "i8 1", "U8 1", "I8 1", "u1 1", "i1 1", "U1 1", "I1 1", "h1 1"};
    v[0] = v[1] = v[2] = 0, v[3] = 1, w[0] = w[1] = w[2] = 0, w[3] = 1;
    uint32_t word;
    memcpy(&word, p, 4);
    if (f == 40 || f == 41)
        for (int i = 0; i < 4; i++) {
            const int bits = i < 3 ? 10 : 2;
            const uint32_t x = word >> (10 * i) & ((1u << bits) - 1);
            v[i] = f == 41 ? x / (float)((1 << bits) - 1) : fmaxf(-1, ((int32_t)(x << (32 - bits)) >> (32 - bits)) / (float)((1 << (bits - 1)) - 1));
        }
    else if (f == 54)
        for (int i = 0; i < 3; i++) { /* 5 bits of exponent, 6, 6 and 5 of mantissa */
            const uint32_t x = i < 2 ? word >> (11 * i) & 2047 : word >> 22, m = i < 2 ? x & 63 : x & 31, e = i < 2 ? x >> 6 : x >> 5;
            v[i] = e == 31 ? (m ? NAN : INFINITY) : ldexpf(e ? 1 + m / (i < 2 ? 64.f : 32.f) : m / (i < 2 ? 64.f : 32.f), e ? (int)e - 15 : -14);
        }
    else if (f == 55)
        for (int i = 0; i < 3; i++) v[i] = ldexpf((float)(word >> (9 * i) & 511), (int)(word >> 27) - 24);
    else
        for (int i = 0; i < names[f][3] - '0'; i++) {
            const char t = names[f][0];
            const int size = names[f][1] == '8' ? 1 : names[f][1] == '1' ? 2 : 4;
            uint32_t x = 0;
            memcpy(&x, p + i * size, size);
            const int32_t sx = (int32_t)(x << (32 - 8 * size)) >> (32 - 8 * size);
            w[i] = t == 'i' ? (uint32_t)sx : x;
            if (t == 'f') memcpy(&v[i], &x, 4);
            else if (t == 'h') v[i] = half((uint16_t)x);
            else if (t == 'U') v[i] = x / (float)((1u << 8 * size) - 1);
            else if (t == 'I') v[i] = fmaxf(-1, sx / (float)((1 << (8 * size - 1)) - 1));
        }
    if (f == 42) { const float t = v[0]; v[0] = v[2], v[2] = t; }
}

static void stage_inputs(void) { /* a kernel that gets its inputs from buffers, in all formats */
    enum { N = 24, STRIDE = 20 };
    static const char *const steps[] = {"by thread", "by index, 16 bits", "by index, 32 bits", "constant"};
    void *in, *index, *out;
    const uint32_t bi = bo_new(4096, &in), bx = bo_new(4096, &index), bo = bo_new(4096, &out);
    size_t size;
    void *code = air("inputs", &size);
    uint32_t r = 7;
    for (int i = 0; i < 4096 / 4; i++) { r = r * 1664525u + 1013904223u; ((uint32_t *)in)[i] = r ^ r >> 13; }
    for (int i = 0; i < N * STRIDE / 4; i++) ((float *)in)[512 + i] = i * .37f - 20; /* for the 32-bit floats */
    for (int s = 0; s < 4; s++) {
        int wrong = 0, formats = 0;
        for (int i = 0; i < N; i++)
            if (s == 1) ((uint16_t *)index)[i] = (i * 7) % N; else ((uint32_t *)index)[i] = (i * 7) % N;
        for (unsigned f = 1; f <= 55; f++) {
            const int is_u = f <= 3 || (f >= 13 && f <= 15) || (f >= 36 && f <= 39) || f == 45 || f == 49;
            const int is_i = (f >= 4 && f <= 6) || (f >= 16 && f <= 18) || (f >= 32 && f <= 35) || f == 46 || f == 50;
            if (f == 43 || f == 44) continue;
            struct mf_air_stage_input d = {.index_buffer = 5, .index_32 = s == 2};
            const unsigned base = f >= 28 && f <= 31 ? 2048 : 0;
            d.attr[0].format = is_u || is_i ? 31 : f, d.attr[1].format = is_i ? f : 35, d.attr[2].format = is_u ? f : 39;
            for (int k = 0; k < 3; k++) d.attr[k].buffer = 3, d.attr[k].offset = 4;
            d.layout[3].stride = STRIDE, d.layout[3].rate = 1, d.layout[3].step = s == 0 ? 5 : s < 3 ? 7 : 0;
            char err[1024] = "";
            struct mfcs_pipeline *p = mfcs_pipeline_create_with_input(code, size, "inputs", NULL, NULL, 0, &d, err, sizeof(err));
            static struct mfcs_bindings b;
            memset(&b, 0, sizeof(b)), memset(out, 0xEE, 4096);
            b.buffers[0] = (struct mfcs_buffer){.handle = bo, .size = 4096}, b.buffers[5] = (struct mfcs_buffer){.handle = bx, .size = 4096};
            b.buffers[3] = (struct mfcs_buffer){.handle = bi, .offset = base, .size = 4096 - base};
            if (!p || !mfcs_dispatch(p, &b, (const uint32_t[3]){N, 1, 1}, (const uint32_t[3]){1, 1, 1}, NULL, err, sizeof(err))) {
                printf("FAIL stage inputs, format %u: %s\n", f, err), failures++;
                return;
            }
            formats++;
            for (int i = 0; i < N; i++) {
                const uint8_t *e = (uint8_t *)in + base + 4 + STRIDE * (s == 0 ? i : s < 3 ? (i * 7) % N : 0);
                float v[4], *g = (float *)out + 12 * i;
                uint32_t w[4];
                attribute(f, e, v, w);
                int bad = 0;
                for (int c = 0; c < 4; c++)
                    bad |= is_u || is_i ? memcmp(&w[c], &((uint32_t *)g)[(is_i ? 4 : 8) + c], 4) != 0
                                        : !(fabsf(v[c] - g[c]) <= 2e-7f + fabsf(v[c]) * 2e-7f) && !(isnan(v[c]) && isnan(g[c])) && v[c] != g[c];
                if (bad && !wrong++) printf("  format %u thread %d: %g %g %g %g, should be %g %g %g %g\n", f, i, g[0], g[1], g[2], g[3], v[0], v[1], v[2], v[3]);
            }
        }
        printf("%s stage inputs of a kernel, %-20s %d formats, %d values wrong\n", wrong ? "FAIL" : "ok  ", steps[s], formats, wrong), failures += wrong != 0;
    }
}

/* A block of one colour in a compressed format, made by the formats' published descriptions, and the colour it stands for */
static px coded(unsigned f, const uint8_t c[4], uint8_t *b) {
    const uint16_t rgb = (uint16_t)(c[0] >> 3 << 11 | c[1] >> 2 << 5 | c[2] >> 3);
    const px bc = {{(c[0] >> 3) / 31.f, (c[1] >> 2) / 63.f, (c[2] >> 3) / 31.f, 1}};
    static const uint8_t none[6] = {0x92, 0x49, 0x24, 0x92, 0x49, 0x24}; /* EAC's index 4 for all: no change, with table 13 */
    px v = bc;
    memset(b, 0, 16);
    if (f == 130 || f == 131) memcpy(b, &rgb, 2);
    else if (f == 132 || f == 133) memset(b, c[3] >> 4 | (c[3] & 0xF0), 8), memcpy(b + 8, &rgb, 2), v.c[3] = (c[3] >> 4) / 15.f;
    else if (f == 134 || f == 135) b[0] = c[3], memcpy(b + 8, &rgb, 2), v.c[3] = c[3] / 255.f;
    else if (f >= 140 && f <= 143) {
        const int s = f & 1;
        b[0] = s ? c[0] >> 1 : c[0], b[8] = f < 142 ? 0 : s ? (uint8_t)-(c[1] >> 1) : c[1];
        v = (px){{s ? b[0] / 127.f : b[0] / 255.f, f < 142 ? 0 : s ? (int8_t)b[8] / 127.f : b[8] / 255.f, 0, 1}};
    } else if (f == 150 || f == 151) { /* both ends 10 bits, all indices 0 */
        const int x[3] = {c[0] * 2 - 40, c[1] * 2, c[2]};
        uint64_t w[2] = {3, 0};
        for (int i = 0; i < 6; i++) {
            const uint64_t e = (uint64_t)((f == 151 ? abs(x[i % 3]) : x[i % 3]) & 1023);
            const int o = 5 + 10 * i;
            w[0] |= e << o;
            if (o > 54) w[1] |= e >> (64 - o);
        }
        memcpy(b, w, 16);
        for (int i = 0; i < 3; i++) {
            const int a = abs(x[i]);
            if (f == 151) v.c[i] = half((uint16_t)((a ? ((a << 16) + 0x8000) >> 10 : 0) * 31 >> 6));
            else v.c[i] = (x[i] < 0 ? -1 : 1) * half((uint16_t)((a ? a >= 511 ? 0x7FFF : ((a << 15) + 0x4000) >> 9 : 0) * 31 >> 5));
        }
    } else if (f == 152 || f == 153) { /* mode 6: 7 bits and a last one for each end, all indices 0 */
        uint64_t w[2] = {1 << 6, 0};
        for (int i = 0; i < 8; i++) w[0] |= (uint64_t)(c[i / 2] >> 1) << (7 + 7 * i);
        w[0] |= 1ull << 63, w[1] = 1;
        memcpy(b, w, 16);
        for (int i = 0; i < 4; i++) v.c[i] = (c[i] | 1) / 255.f;
    } else if (f >= 170 && f <= 176) {
        const int s = f == 172 || f == 176, n = f < 174 ? 1 : 2;
        v = (px){{0, 0, 0, 1}};
        for (int i = 0; i < n; i++) {
            const int x = s ? (int)c[i] - 128 + (c[i] == 0) : c[i];
            b[8 * i] = (uint8_t)x, b[8 * i + 1] = 0x1D, memcpy(b + 8 * i + 2, none, 6);
            v.c[i] = s ? fmaxf(-1, x * 8 / 1023.f) : (x * 8 + 4) / 2047.f;
        }
    } else if (f >= 178 && f <= 183) {
        uint8_t *e = b;
        if (f < 180) b[0] = c[3], b[1] = 0x1D, memcpy(b + 2, none, 6), e = b + 8, v.c[3] = c[3] / 255.f;
        for (int i = 0; i < 3; i++) {
            const int x = f < 182 ? c[i] >> 4 : c[i] >> 3, whole = f < 182 ? x * 17 : x << 3 | x >> 2;
            e[i] = (uint8_t)(f < 182 ? x * 17 : x << 3), v.c[i] = fminf(whole + 2, 255) / 255.f;
        }
        e[3] = f < 182 ? 0 : 2;
    } else { /* ASTC: a block of one colour, 16 bits a channel */
        memcpy(b, &(uint64_t){0xFFFFFFFFFFFFFDFC}, 8);
        for (int i = 0; i < 4; i++) b[8 + 2 * i] = b[9 + 2 * i] = c[i], v.c[i] = c[i] / 255.f;
    }
    const int srgb = f == 131 || f == 133 || f == 135 || f == 153 || f == 179 || f == 181 || f == 183 || (f >= 186 && f <= 200);
    for (int i = 0; i < 3 && srgb; i++) v.c[i] = v.c[i] <= .04045f ? v.c[i] / 12.92f : powf((v.c[i] + .055f) / 1.055f, 2.4f);
    return v;
}

static void compressed(void) { /* every compressed format, with mipmaps and slices, laid out as the plug-in does it */
    enum { TW = 61, TH = 47, LEVELS = 4, MAX = 1 << 20 };
    static const uint8_t astc[14][2] = {{4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6}, {8, 8}, {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12}};
    void *in, *out;
    const uint32_t bi = bo_new(MAX, &in), bo = bo_new(TW * TH * 16, &out);
    size_t size;
    char err[1024] = "";
    struct mfcs_pipeline *p[2];
    for (int i = 0; i < 2; i++) {
        const char *name = i ? "blocks" : "block"; /* the same for a texture2d and a texture2d_array */
        void *code = air(name, &size);
        if (!(p[i] = mfcs_pipeline_create(code, size, name, NULL, err, sizeof(err)))) { printf("FAIL compressed: %s\n", err), failures++; return; }
    }
    int formats = 0, wrong = 0;
    printf("     compressed formats that the GPU has not:");
    for (unsigned f = 130; f <= 218; f++) {
        if (f == 136 || f == 191 || f == 209 || (f > 143 && f < 150) || (f > 153 && f < 170) || (f > 135 && f < 140) || (f >= 170 && f < 178 && f & 1) || f == 184 || f == 185 || (f > 200 && f < 204)) continue;
        if (!mfcs_format_sampled(f)) { printf(" %u", f); continue; }
        if (getenv("ONE") && strtoul(getenv("ONE"), NULL, 0) != f) continue;
        formats++;
        const uint8_t *side = f >= 186 ? astc[f >= 204 ? f - 204 - (f > 209) : f - 186 - (f > 191)] : astc[0];
        const int bytes = f < 132 || f == 140 || f == 141 || f == 170 || f == 172 || (f >= 180 && f <= 183) ? 8 : 16;
        for (int slices = 1; slices <= 3; slices += 2) {
            struct mfcs_texture t = {.handle = bi, .width = TW, .height = TH, .pixel_format = f, .levels = LEVELS, .layers = slices, .kind = slices > 1 ? MFCS_TEX_2D_ARRAY : MFCS_TEX_2D};
            uint32_t at = 0;
            static px want[LEVELS][3][16][16];
            for (int l = 0; l < LEVELS; l++) {
                const int w = TW >> l, h = TH >> l, bw = (w + side[0] - 1) / side[0], bh = (h + side[1] - 1) / side[1], pitch = (bw * bytes + 63) & ~63;
                t.level_offset[l] = at, t.level_pitch[l] = pitch;
                if (!l) t.pitch = pitch;
                for (int s = 0; s < slices; s++)
                    for (int y = 0; y < bh; y++, at += pitch)
                        for (int x = 0; x < bw; x++) {
                            const uint8_t c[4] = {(uint8_t)(40 + x * 13), (uint8_t)(20 + y * 17), (uint8_t)(30 + l * 50 + s * 20), (uint8_t)(255 - x * 9 - y)};
                            want[l][s][y][x] = coded(f, c, (uint8_t *)in + at + x * bytes);
                        }
            }
            for (int l = 0; l < LEVELS; l++)
                for (int s = 0; s < slices; s++) {
                    const uint32_t w = TW >> l, h = TH >> l, args[4] = {w, l, s, 0};
                    static struct mfcs_bindings b;
                    memset(&b, 0, sizeof(b)), memset(out, 0xEE, TW * TH * 16);
                    b.buffers[0] = (struct mfcs_buffer){.handle = bo, .size = TW * TH * 16}, b.buffers[1] = (struct mfcs_buffer){.bytes = args, .bytes_len = 16};
                    b.textures[0] = t;
                    if (!mfcs_dispatch(p[slices > 1], &b, (const uint32_t[3]){(w + 7) / 8, (h + 7) / 8, 1}, (const uint32_t[3]){8, 8, 1}, (const uint32_t[3]){w, h, 1}, err, sizeof(err))) {
                        printf("\nFAIL compressed format %u: %s\n", f, err), failures++;
                        return;
                    }
                    int bad = 0;
                    for (uint32_t i = 0; i < w * h; i++) {
                        const px *g = (px *)out + i, *e = &want[l][s][i / w / side[1]][i % w / side[0]];
                        for (int c = 0; c < 4; c++) bad += !(fabsf(g->c[c] - e->c[c]) <= .006f + (f == 150 || f == 151) * fabsf(e->c[c]) * .01f);
                        if (bad && !wrong++) printf("\n  format %u level %d slice %d pixel %u: %g %g %g %g, should be %g %g %g %g", f, l, s, i, g->c[0], g->c[1], g->c[2], g->c[3], e->c[0], e->c[1], e->c[2], e->c[3]);
                        if (bad) { printf(" [%u]", f); break; }
                    }
                }
        }
    }
    printf("\n%s compressed formats: %d, %d pictures wrong\n", wrong ? "FAIL" : "ok  ", formats, wrong), failures += wrong != 0;
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    folder = argv[1];
    setvbuf(stdout, NULL, _IOLBF, 0);
    setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
    if (!mfcs_init(0)) { puts("FAIL no GPU"); return 1; }
    stage_inputs();
    compressed();
    const struct mfrp_draw_state plain = {.depth_compare = 7}, nearer = {.depth_compare = 1, .depth_write = 1};
    const struct shape first = {big, .25f, "paint", one, plain}, second = {small, .5f, "paint", two, plain};
    const px *got;
    const uint32_t formats[] = {BGRA8, BGRA8_SRGB, RGBA16F, R32F, RGBA32F};
    const char *names[] = {"BGRA8", "BGRA8 sRGB", "RGBA16F", "R32F", "RGBA32F"};
    for (int i = 0; i < 5; i++) {
        char name[4][100];
        const char *what[] = {"samples stored", "resolved, samples not stored", "samples stored and resolved", "loaded, drawn over, resolved"};
        for (int k = 0; k < 4; k++) snprintf(name[k], sizeof(name[k]), "%s: %s", names[i], what[k]);
        const float limit = formats[i] == BGRA8 ? .0045f : formats[i] == BGRA8_SRGB ? .012f : .002f;
        only = formats[i] == R32F ? 1 : 4;
        tex m = texture(formats[i], 4), r = texture(formats[i], 1), r2 = texture(formats[i], 1), r3 = texture(formats[i], 1);
        struct mfrp_pass_desc d = {.samples = 4};
        d.color[0] = attach(&m, 2, 1, back);
        if (pass(name[0], d, &first, 1) && (got = shader_reads(name[0], "read4", &m, m.pf, 4))) check(name[0], got, NULL, e_one, 0, 4, limit);
        d.color[0] = attach(&m, 1, 0, back), resolve_to(&d.color[0], &r3);
        if (pass(name[3], d, &second, 1)) check(name[3], NULL, &r3, e_two, 1, 1, limit);
        d.color[0] = attach(&m, 2, 0, back), resolve_to(&d.color[0], &r);
        if (pass(name[1], d, &first, 1)) check(name[1], NULL, &r, e_one, 1, 1, limit);
        d.color[0] = attach(&m, 2, 1, back), resolve_to(&d.color[0], &r2);
        if (pass(name[2], d, &first, 1)) {
            check(name[2], NULL, &r2, e_one, 1, 1, limit);
            if ((got = shader_reads(name[2], "read4", &m, m.pf, 4))) check(name[2], got, NULL, e_one, 0, 4, limit);
        }
    }
    only = 4;
    {
        tex m = texture(BGRA8, 4), r = texture(BGRA8, 1);
        struct mfrp_pass_desc d = {.samples = 4};
        const struct shape each = {big, .25f, "each", one, plain};
        d.color[0] = attach(&m, 2, 1, back);
        if (pass("a colour for each sample", d, &each, 1) && (got = shader_reads("a colour for each sample", "read4", &m, BGRA8, 4)))
            check("a colour for each sample", got, NULL, e_each, 0, 4, .0045f);
        d.color[0] = attach(&m, 2, 0, back), resolve_to(&d.color[0], &r);
        if (pass("a colour for each sample, resolved", d, &each, 1)) check("a colour for each sample, resolved", NULL, &r, e_each, 1, 1, .0045f);
    }
    for (int both = 0; both < 2; both++) {
        const char *name = both ? "4x depth and stencil: depth" : "4x depth", *seen = both ? "4x depth and stencil: colour" : "4x depth: colour";
        tex m = texture(BGRA8, 4), r = texture(BGRA8, 1), z = texture(both ? Z32F_S8 : Z32F, 4), z1 = texture(both ? Z32F_S8 : Z32F, 1);
        const struct shape shapes[] = {{big, .25f, "paint", one, nearer}, {small, .5f, "paint", two, nearer}};
        struct mfrp_pass_desc d = {.samples = 4};
        d.color[0] = attach(&m, 2, 0, back), resolve_to(&d.color[0], &r);
        d.depth = attach(&z, 2, 1, (px){{1}}), resolve_to(&d.depth, &z1);
        if (!pass(name, d, shapes, 2)) continue;
        check(seen, NULL, &r, e_near, 1, 1, .0045f);
        if ((got = shader_reads(name, "readz4", &z, z.pf, 4))) check(name, got, NULL, e_depth, 0, 4, 1e-6f);
        tex plain_z = z1; /* in one with a stencil, the rows of depth take half of the pitch */
        plain_z.pf = Z32F, plain_z.bpp = 4, plain_z.pitch = both ? z1.pitch / 2 : z1.pitch;
        check("  depth of sample 0, resolved", NULL, &plain_z, e_depth0, 0, 1, 1e-6f);
    }
    for (int samples = 1; samples <= 4; samples += 3) {
        const char *name = samples > 1 ? "[[position]], a shader for each sample" : "[[position]]";
        tex m = texture(RGBA32F, samples);
        const struct shape where = {big, .25f, samples > 1 ? "where4" : "where", one, plain, .w = 2};
        struct mfrp_pass_desc d = {.samples = samples};
        d.color[0] = attach(&m, 2, 1, back);
        if (!pass(name, d, &where, 1)) continue;
        if (samples == 1) check(name, NULL, &m, e_where, 0, 1, 1e-4f);
        else if ((got = shader_reads(name, "read4", &m, m.pf, 4))) check(name, got, NULL, e_where4, 0, 4, 1e-4f);
    }
    for (int instances = 1; instances <= 2; instances++) {
        const char *name = instances > 1 ? "[[primitive_id]] of a second instance" : "[[primitive_id]]";
        tex m = texture(RGBA32F, 1);
        const struct shape which = {big, .25f, "which", one, plain, .next = small, .instances = instances};
        struct mfrp_pass_desc d = {.samples = 1};
        d.color[0] = attach(&m, 2, 1, back);
        if (pass(name, d, &which, 1)) check(name, NULL, &m, e_which, 0, 1, 1e-4f);
    }
    {
        const char *name = "[[clip_distance]]";
        tex m = texture(BGRA8, 1);
        const struct shape cut = {big, .25f, "paint", one, plain, .vertex = "cut"};
        struct mfrp_pass_desc d = {.samples = 1};
        d.color[0] = attach(&m, 2, 1, back);
        if (pass(name, d, &cut, 1)) check(name, NULL, &m, e_cut, 0, 1, .0045f);
    }
    {
        const char *name = "a triangle as lines"; /* only pixels at an edge, and enough of them for each edge */
        tex m = texture(BGRA8, 1);
        struct shape edges = {big, .25f, "paint", one, plain};
        edges.state.fill_lines = 1;
        struct mfrp_pass_desc d = {.samples = 1};
        d.color[0] = attach(&m, 2, 1, back);
        if (pass(name, d, &edges, 1)) {
            int far = 0, at[3] = {0}, bad = 0;
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                if (fabsf(pixel(&m, x, y).c[0] - 1) > .01f) continue;
                int near = 0;
                for (int k = 0; k < 3; k++) {
                    const float *p = big[k], *q = big[(k + 1) % 3], dx = q[0] - p[0], dy = q[1] - p[1];
                    const int hit = fabsf(dx * (y + .5f - p[1]) - dy * (x + .5f - p[0])) <= fmaxf(fabsf(dx), fabsf(dy)) * 1.01f;
                    near |= hit, at[k] += hit;
                }
                far += !near;
            }
            for (int k = 0; k < 3; k++) bad += at[k] < .9f * fmaxf(fabsf(big[(k + 1) % 3][0] - big[k][0]), fabsf(big[(k + 1) % 3][1] - big[k][1]));
            printf("%s %-44s %d away from the edges, %d %d %d pixels at them\n", far || bad ? "FAIL" : "ok  ", name, far, at[0], at[1], at[2]), failures += far || bad;
        }
    }
    for (int alpha = 0; alpha < 2; alpha++) {
        const char *name = alpha ? "a kernel writes to A8" : "a kernel writes to R8";
        tex t = texture(alpha ? A8 : R8, 1);
        if (!shader_reads(name, "write", &t, t.pf, 1)) continue;
        int wrong = 0;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) wrong += t.p[y * t.pitch + x] != x * 3 + y + 3 * alpha && x * 3 + y + 3 * alpha < 256;
        printf("%s %-44s %d wrong, the first is %d\n", wrong ? "FAIL" : "ok  ", name, wrong, t.p[0]), failures += wrong != 0;
    }
    {
        const char *name = "a target that is only read";
        tex from = texture(BGRA8, 1), to = texture(RGBA32F, 1);
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            const uint8_t c[4] = {51, (uint8_t)y, (uint8_t)x, 255};
            memcpy(from.p + y * from.pitch + x * 4, c, 4), memcpy(to.p + y * to.pitch + x * 16, &back, 16);
        }
        struct shape take = {big, .25f, "take", one, plain, .only_reads = 1};
        take.state.fs.textures[0] = (struct mfcs_texture){.handle = to.bo, .width = W, .height = H, .pitch = to.pitch, .pixel_format = to.pf, .layers = 1, .levels = 1};
        struct mfrp_pass_desc d = {.samples = 1};
        d.color[0] = attach(&from, 1, 1, back);
        if (pass(name, d, &take, 1)) check(name, NULL, &to, e_taken, 0, 1, 1e-4f);
    }
    for (int far = 0; far < 2; far++) {
        const char *name = far ? "[[depth(greater)]]" : "[[depth(less)]]";
        tex m = texture(BGRA8, 1), z = texture(Z32F, 1);
        const struct shape shapes[] = {{big, .25f, "paint", one, nearer}, {small, far ? .2f : .4f, far ? "greater" : "less", two, nearer}};
        struct mfrp_pass_desc d = {.samples = 1};
        d.color[0] = attach(&m, 2, 1, back), d.depth = attach(&z, 2, 1, (px){{1}});
        if (!pass(name, d, shapes, 2)) continue;
        check(name, NULL, &m, far ? e_greater : e_less, 0, 1, .0045f);
        check("  the depth it leaves", NULL, &z, far ? e_greater_z : e_less_z, 0, 1, 1e-6f);
    }
    for (int samples = 1; samples <= 4; samples += 3) {
        const char *name = samples > 1 ? "4x stencil" : "stencil", *later = samples > 1 ? "4x stencil, in a later pass" : "stencil, in a later pass";
        tex m = texture(BGRA8, samples), r = texture(BGRA8, 1), z = texture(Z32F_S8, samples);
        struct mfrp_draw_state write = nearer, test = plain;
        write.stencil_enabled = test.stencil_enabled = 1, write.stencil_ref_front = write.stencil_ref_back = test.stencil_ref_front = test.stencil_ref_back = 7;
        write.stencil_front = write.stencil_back = (struct mfrp_stencil_face){.compare = 7, .pass = 2, .read_mask = 255, .write_mask = 255};
        test.stencil_front = test.stencil_back = (struct mfrp_stencil_face){.compare = 2, .read_mask = 255, .write_mask = 255};
        const struct shape writes = {big, .25f, "paint", one, write}, tests = {small, .5f, "paint", two, test};
        struct mfrp_pass_desc d = {.samples = samples};
        d.color[0] = attach(&m, 2, 0, back);
        d.depth = attach(&z, 2, 1, (px){{1}}), d.stencil = attach(&z, 2, 1, (px){{0, 3}});
        if (!pass(name, d, &writes, 1)) continue;
        if (samples > 1) {
            if ((got = shader_reads(name, "readu4", &z, X32_S8, 4))) {
                px *g = (px *)got;
                for (int i = 0; i < W * H * 4; i++) g[i].c[1] = g[i].c[2] = 0, g[i].c[3] = 1;
                check(name, got, NULL, e_stencil4, 0, 4, 0);
            }
        } else {
            if ((got = shader_reads(name, "readu", &z, X32_S8, 1))) {
                px *g = (px *)got;
                for (int i = 0; i < W * H * 4; i++) g[i].c[1] = g[i].c[2] = 0, g[i].c[3] = 1;
                check(name, got, NULL, e_stencil1, 0, 1, 0);
            }
            static px memory[W * H * 4]; /* as the plug-in copies it */
            uint8_t rows[W * H];
            mfrp_s8_move(z.p + (size_t)z.pitch / 2 * H, W, H, 0, 0, W, H, rows, W, 0);
            for (int i = 0; i < W * H; i++) memory[i * 4] = (px){{rows[i], 0, 0, 1}};
            check("stencil, in memory", memory, NULL, e_stencil1, 0, 1, 0);
            tex depth = z;
            depth.pf = Z32F, depth.bpp = 4, depth.pitch = z.pitch / 2;
            check("depth beside it, in memory", NULL, &depth, e_depth1, 0, 1, 1e-6f);
        }
        d.color[0] = attach(&m, 2, samples == 1, back);
        if (samples > 1) resolve_to(&d.color[0], &r);
        d.depth.load = d.stencil.load = 1, d.depth.store = d.stencil.store = 0;
        if (pass(later, d, &tests, 1)) check(later, NULL, samples > 1 ? &r : &m, samples > 1 ? e_masked4 : e_masked1, samples > 1, 1, .0045f);
    }
    for (int i = 0; i < 3; i++) { /* linear filtering of floats */
        const char *name = i == 0 ? "RGBA16F, filtered" : i == 1 ? "R32F, filtered" : "RGBA32F, filtered";
        wavy = texture(i == 0 ? RGBA16F : i == 1 ? R32F : RGBA32F, 1), only = i == 1 ? 1 : 4;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                uint8_t *p = wavy.p + y * wavy.pitch + x * wavy.bpp;
                const float v[4] = {(x * 7 + y * 3) % 5 * .25f, (x + y) & 1, y % 3 * .5f, 1};
                if (i == 0) for (int c = 0; c < 4; c++) ((uint16_t *)p)[c] = v[c] ? (uint16_t)((ilogbf(v[c]) + 15) << 10 | (int)(ldexpf(v[c], 10 - ilogbf(v[c])) - 1024)) : 0;
                else memcpy(p, v, wavy.bpp);
            }
        if ((got = shader_reads(name, "filter", &wavy, wavy.pf, 1))) check(name, got, NULL, e_filtered, 0, 1, .006f);
    }
    printf("%s\n", failures ? "there are failures" : "all right");
    return failures != 0;
}
