/* Draws with Apple's own window server shaders on the Mali-G57 and checks every pixel.
 *
 * The way is the one macOS will take: AIR from SkyLightShaders.air64.metallib, Malum's translator and render code, Mesa's
 * Panfrost for Valhall v9. Only the kernel is Linux's (panfrost_bo.c). What a pixel should be is worked out here on the
 * CPU, from what each shader does according to its AIR.
 *
 * device_test FOLDER: the folder has the functions as NAME.air (functions.py). Writes a picture of each case next to them
 * when PICTURES=1. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "mfcs.h"
#include "mfcs_fill_buffer_air.h"
#include "panfrost_bo.h"

#define W 256
#define H 128
#define TW 64
#define TH 64
enum { BGRA8 = 80, FLOAT1 = 28, FLOAT2 = 29, FLOAT4 = 31, ONE = 1, ONE_MINUS_SOURCE_ALPHA = 5, STRIP = 4 };
typedef struct { float r, g, b, a; } px;

static const char *folder;
static uint32_t target, texture;
static uint8_t *target_px, *texture_px;
static uint8_t before[H][W][4];
static int failures;

static float unorm(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static px texel(int x, int y) {
    x = x < 0 ? 0 : x >= TW ? TW - 1 : x, y = y < 0 ? 0 : y >= TH ? TH - 1 : y;
    const uint8_t *p = texture_px + 4 * (y * TW + x);
    return (px){p[2] / 255.f, p[1] / 255.f, p[0] / 255.f, p[3] / 255.f};
}
static px mix4(px a, px b, float t) {
    return (px){a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}
static px linear(float x, float y) { /* in texels */
    x -= .5f, y -= .5f;
    const int ix = (int)floorf(x), iy = (int)floorf(y);
    return mix4(mix4(texel(ix, iy), texel(ix + 1, iy), x - ix), mix4(texel(ix, iy + 1), texel(ix + 1, iy + 1), x - ix), y - iy);
}
static px old(int x, int y) {
    const uint8_t *p = before[y][x];
    return (px){p[2] / 255.f, p[1] / 255.f, p[0] / 255.f, p[3] / 255.f};
}

static void *air(const char *name, size_t *size) {
#ifdef EMBEDDED_AIR
    return EMBEDDED_AIR(name, size);
#else
    char path[600];
    snprintf(path, sizeof(path), "%s/%s.air", folder, name);
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END), *size = (size_t)ftell(f), rewind(f);
    void *p = malloc(*size);
    if (fread(p, 1, *size, f) != *size) exit(2);
    fclose(f);
    return p;
#endif
}

struct rect { float x, y, w, h; };              /* in pixels */
struct test {
    const char *name, *vertex, *fragment;
    struct rect to, from;                       /* the rectangle, and the part of the texture in texels */
    px (*expect)(int x, int y, float u, float v); /* the shader's result at a pixel; u and v in texels */
    float args[8];
    unsigned texture_slot;
    int blend, nearest, load, tolerance;
    int pixels; /* the shader has its own sampler, which takes texels and not 0 to 1 */
    uint32_t constants; /* bit n: function constant n is true. All others are false */
    float w;            /* for UberCompositeVertex: the texture's place comes multiplied by this */
};
static const struct test *now;

/* 1: a colour for each corner that is a flat plane over the rectangle, so that both triangles give the same */
static px corner(float s, float t) { return (px){.1f + .5f * s + .3f * t, .9f - .6f * s, .2f + .7f * t, 1}; }
static px e_color(int x, int y, float u, float v) {
    (void)u, (void)v;
    return corner((x + .5f - now->to.x) / now->to.w, (y + .5f - now->to.y) / now->to.h);
}
static px e_blend(int x, int y, float u, float v) {
    px s = e_color(x, y, u, v), d = old(x, y);
    s.r *= .5f, s.g *= .5f, s.b *= .5f, s.a = .5f;
    return (px){s.r + d.r * .5f, s.g + d.g * .5f, s.b + d.b * .5f, s.a + d.a * .5f};
}
static px e_nearest(int x, int y, float u, float v) { (void)x, (void)y; return texel((int)floorf(u), (int)floorf(v)); }
static px e_linear(int x, int y, float u, float v) { (void)x, (void)y; return linear(u, v); }
static px e_tint(int x, int y, float u, float v) {
    (void)x, (void)y;
    const px t = linear(u, v);
    const float *a = now->args;
    return (px){t.r * a[0] * a[4], t.g * a[1] * a[4], t.b * a[2] * a[4], t.a * a[3]};
}
static px e_fade(int x, int y, float u, float v) {
    (void)x, (void)y;
    const int in = u >= 0 && v >= 0 && u < TW && v < TH; /* its sampler gives 0 outside */
    const px t = in ? texel((int)floorf(u), (int)floorf(v)) : (px){0, 0, 0, 0};
    const float a = now->args[0], b = now->args[1];
    return (px){t.r * a * b, t.g * a * b, t.b * a * b, t.a * a};
}
static px e_gray(int x, int y, float u, float v) {
    (void)x, (void)y;
    const px t = linear(u, v);
    const float l = t.r * 0.2125f + t.g * 0.7154f + t.b * 0.0721f;
    return (px){l, l, l, t.a};
}
static px e_over(int x, int y, float u, float v) {
    (void)u, (void)v;
    const px d = old(x, y);
    const float *a = now->args, k = 1 - a[3];
    return (px){a[0] + k * d.r, a[1] + k * d.g, a[2] + k * d.b, a[3] + k * d.a};
}
static px e_unpremultiply(int x, int y, float u, float v) {
    (void)u, (void)v;
    const px d = old(x, y);
    const float k = 1 / fmaxf(d.a, 0.001f);
    return (px){d.r * k, d.g * k, d.b * k, d.a};
}

enum { BRIGHT = 1, FADE = 2, CONST_ALPHA = 4, HDR = 8, INVERT = 16, MESH = 256 }; /* UberCompositeFragment's constants */
static px e_uber(int x, int y, float u, float v) {
    (void)x, (void)y;
    px t = linear(u, v);
    const float *a = now->args;
    const uint32_t c = now->constants;
    if (c & CONST_ALPHA) t.a = 1;
    if (c & BRIGHT) t.r += a[0] * t.a, t.g += a[0] * t.a, t.b += a[0] * t.a;
    if (c & FADE) t.r *= a[1], t.g *= a[1], t.b *= a[1], t.a *= a[1];
    if (c & HDR) t.r *= a[2], t.g *= a[2], t.b *= a[2];
    if (c & INVERT) t.r = 1 - t.r, t.g = 1 - t.g, t.b = 1 - t.b;
    return t;
}

static struct mfrp_pipeline *pipeline(const struct test *t, char *err, size_t n) {
    struct mfrp_pipeline_desc d = {.vs_name = t->vertex, .fs_name = t->fragment, .sample_count = 1, .rasterization_enabled = 1, .has_vertex_desc = 1};
    const int color = !strcmp(t->vertex, "SimpleColorVertex");
    d.vs_bitcode = air(t->vertex, &d.vs_size), d.fs_bitcode = air(t->fragment, &d.fs_size);
    d.color[0] = (struct mfrp_color_desc){.pixel_format = BGRA8, .blend = (uint8_t)t->blend, .src_rgb = ONE, .src_a = ONE,
                                          .dst_rgb = ONE_MINUS_SOURCE_ALPHA, .dst_a = ONE_MINUS_SOURCE_ALPHA, .write_mask = 15};
    /* 16 bytes for the first attribute and 8 for the second */
    d.attr[0] = (struct mfrp_vertex_attr){.format = color ? FLOAT4 : FLOAT2, .buffer = 0, .offset = 0};
    d.attr[1] = (struct mfrp_vertex_attr){.format = FLOAT2, .buffer = 0, .offset = 16};
    if (t->w) d.attr[2] = (struct mfrp_vertex_attr){.format = FLOAT1, .buffer = 0, .offset = 24};
    static struct mfcs_constants constants;
    constants.set[0] = 0x3FFFF;
    for (int i = 0; i < 18; i++) constants.bytes[i][0] = t->constants >> i & 1;
    if (t->w) d.vs_constants = d.fs_constants = &constants;
    d.layout[0] = (struct mfrp_vertex_layout){.stride = 28, .step_function = 1, .step_rate = 1};
    return mfrp_pipeline_create(&d, err, n);
}

static int draw(const struct test *t, struct mfrp_pipeline *p, uint32_t to, int w, int h, uint64_t *us, char *err, size_t n) {
    struct mfrp_pass_desc pd = {.width = w, .height = h, .samples = 1, .layers = 1};
    pd.color[0] = (struct mfrp_attachment){.pixel_format = BGRA8, .handle = to, .width = w, .height = h, .pitch = (uint32_t)(4 * w + 63) & ~63u,
                                           .load = t->load ? 1 : 2, .store = 1, .clear = {.25, .5, .75, 1}};
    struct mfrp_pass *pass = mfrp_pass_begin(&pd, err, n);
    if (!pass) return 0;
    const int color = !strcmp(t->vertex, "SimpleColorVertex");
    float v[4][7] = {{0}};
    for (int i = 0; i < 4; i++) {
        const float s = i & 1, u = i >> 1, x = t->to.x + s * t->to.w, y = t->to.y + u * t->to.h;
        if (color) {
            const px c = corner(s, u);
            const float k = t->blend ? .5f : 1;
            v[i][0] = c.r * k, v[i][1] = c.g * k, v[i][2] = c.b * k, v[i][3] = k, v[i][4] = x, v[i][5] = y;
        } else {
            v[i][0] = x, v[i][1] = y;
            v[i][4] = (t->from.x + s * t->from.w) / (t->pixels ? 1 : TW), v[i][5] = (t->from.y + u * t->from.h) / (t->pixels ? 1 : TH);
            if (t->w) v[i][4] *= t->w, v[i][5] *= t->w, v[i][6] = t->w;
        }
    }
    const float matrix[16] = {2.f / w, 0, 0, 0, 0, -2.f / h, 0, 0, 0, 0, 1, 0, -1, 1, 0, 1}; /* pixels, from the top left */
    struct mfrp_draw_state s = {.pipeline = p, .viewport = {0, 0, w, h, 0, 1}, .depth_compare = 7};
    s.vs.buffers[0].bytes = v, s.vs.buffers[0].bytes_len = sizeof(v);
    s.vs.buffers[1].bytes = matrix, s.vs.buffers[1].bytes_len = sizeof(matrix);
    s.fs.buffers[0].bytes = t->args, s.fs.buffers[0].bytes_len = sizeof(t->args);
    s.fs.textures[t->texture_slot] = (struct mfcs_texture){.handle = texture, .width = TW, .height = TH, .pitch = 4 * TW, .pixel_format = BGRA8, .layers = 1, .levels = 1};
    s.fs.samplers[0] = (struct mfcs_sampler){.valid = 1, .min_linear = !t->nearest, .mag_linear = !t->nearest, .normalized = 1};
    const struct mfrp_draw d = {.primitive = STRIP, .vertex_count = 4, .instance_count = 1};
    if (!mfrp_draw(pass, &s, &d, err, n)) { mfrp_pass_abort(pass); return 0; }
    return mfrp_pass_end(pass, us, err, n);
}

static void picture(const char *name) {
    char path[600];
    snprintf(path, sizeof(path), "%s/%s.ppm", folder, name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) fputc(target_px[4 * i + 2], f), fputc(target_px[4 * i + 1], f), fputc(target_px[4 * i], f);
    fclose(f);
}

static void run(const struct test *t) {
    now = t;
    char err[1024] = "";
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint8_t *p = before[y][x];
            if (t->load) { /* something for the shader to read: premultiplied, all alphas */
                const int a = x;
                p[3] = (uint8_t)a, p[2] = (uint8_t)(a * y / 127), p[1] = (uint8_t)(a * (127 - y) / 127), p[0] = (uint8_t)(a * ((x ^ y) & 63) / 63);
            } else p[0] = 191, p[1] = 128, p[2] = 64, p[3] = 255; /* the clear colour */
        }
    memcpy(target_px, before, sizeof(before));
    struct mfrp_pipeline *p = pipeline(t, err, sizeof(err));
    uint64_t us = 0;
    if (!p || !draw(t, p, target, W, H, &us, err, sizeof(err))) {
        printf("FAIL %-28s %s\n", t->name, err), failures++;
        return;
    }
    static uint8_t got[H][W][4];
    memcpy(got, target_px, sizeof(got));
    int worst = 0, wrong = 0, wx = 0, wy = 0, inside = 0;
    uint8_t want_at[4] = {0};
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint8_t want[4];
            memcpy(want, before[y][x], 4);
            const float s = (x + .5f - t->to.x) / t->to.w, u = (y + .5f - t->to.y) / t->to.h;
            const int in = s > 0 && s < 1 && u > 0 && u < 1;
            if (in) {
                const px e = t->expect(x, y, t->from.x + s * t->from.w, t->from.y + u * t->from.h);
                want[0] = (uint8_t)lrintf(unorm(e.b) * 255), want[1] = (uint8_t)lrintf(unorm(e.g) * 255);
                want[2] = (uint8_t)lrintf(unorm(e.r) * 255), want[3] = (uint8_t)lrintf(unorm(e.a) * 255);
                inside++;
            }
            int off = 0;
            for (int c = 0; c < 4; c++) if (abs(want[c] - got[y][x][c]) > off) off = abs(want[c] - got[y][x][c]);
            if (off > (in ? t->tolerance : 1)) wrong++;
            if (off > worst) worst = off, wx = x, wy = y, memcpy(want_at, want, 4);
        }
    const uint8_t *g = got[wy][wx];
    printf("%s %-28s %5d pixels drawn, %d wrong, worst off by %d", wrong ? "FAIL" : "ok  ", t->name, inside, wrong, worst);
    if (wrong) printf(" at %d,%d: %d %d %d %d, not %d %d %d %d (bgra)", wx, wy, g[0], g[1], g[2], g[3], want_at[0], want_at[1], want_at[2], want_at[3]);
    printf(", %u us\n", (unsigned)us);
    failures += wrong != 0;
    if (getenv("PICTURES")) picture(t->name);
}

static void fill(void) {
    char err[1024] = "";
    struct mfcs_pipeline *p = mfcs_pipeline_create(kMfcsFillAir, sizeof(kMfcsFillAir), MFCS_FILL_KERNEL, NULL, err, sizeof(err));
    memset(target_px, 0xEE, 4096);
    const uint32_t args[4] = {3, 2001, 0x5A5A5A5A, 0}; /* bytes 3 to 2004 */
    static struct mfcs_bindings b;
    b.buffers[0] = (struct mfcs_buffer){.handle = target, .size = 4096};
    b.buffers[1] = (struct mfcs_buffer){.bytes = args, .bytes_len = sizeof(args)};
    if (!p || !mfcs_dispatch(p, &b, (const uint32_t[3]){8, 1, 1}, (const uint32_t[3]){64, 1, 1}, NULL, err, sizeof(err))) {
        printf("FAIL %-28s %s\n", "compute", err), failures++;
        return;
    }
    int wrong = 0;
    for (int i = 0; i < 4096; i++) wrong += target_px[i] != (i >= 3 && i < 2004 ? 0x5A : 0xEE);
    printf("%s %-28s 4096 bytes checked, %d wrong\n", wrong ? "FAIL" : "ok  ", "compute", wrong), failures += wrong != 0;
}

static void speed(const struct test *t) { /* the whole panel, 60 times */
    enum { PW = 1080, PH = 2340 };
    void *memory;
    char err[1024] = "";
    const uint32_t panel = bo_new((uint64_t)((4 * PW + 63) & ~63) * PH, &memory);
    struct test full = *t;
    full.to = (struct rect){0, 0, PW, PH};
    struct mfrp_pipeline *p = pipeline(&full, err, sizeof(err));
    uint64_t us = 0, total = 0;
    struct timespec a, z;
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (int i = 0; i < 60; i++, total += us)
        if (!p || !draw(&full, p, panel, PW, PH, &us, err, sizeof(err))) { printf("FAIL full panel: %s\n", err), failures++; return; }
    clock_gettime(CLOCK_MONOTONIC, &z);
    printf("     full panel, %-15s %.2f ms a frame\n", t->name, ((z.tv_sec - a.tv_sec) * 1e3 + (z.tv_nsec - a.tv_nsec) / 1e6) / 60);
}

/* Each pixel of the target gets two triangles of its own, TIMES over, in one draw: about 200000 corners each time, and all of them are in
 * the tiler's memory at once */
static int triangles(uint32_t corners, struct mfrp_pipeline *p, int times, uint64_t *us, char *err, size_t n) {
    struct mfrp_pass_desc pd = {.width = W, .height = H, .samples = 1, .layers = 1};
    pd.color[0] = (struct mfrp_attachment){.pixel_format = BGRA8, .handle = target, .width = W, .height = H, .pitch = 4 * W, .load = 2, .store = 1, .clear = {.25, .5, .75, 1}};
    struct mfrp_pass *pass = mfrp_pass_begin(&pd, err, n);
    if (!pass) return 0;
    const float matrix[16] = {2.f / W, 0, 0, 0, 0, -2.f / H, 0, 0, 0, 0, 1, 0, -1, 1, 0, 1};
    static const float args[8] = {0};
    struct mfrp_draw_state s = {.pipeline = p, .viewport = {0, 0, W, H, 0, 1}, .depth_compare = 7};
    s.vs.buffers[0] = (struct mfcs_buffer){.handle = corners, .size = W * H * 6 * 28};
    s.vs.buffers[1].bytes = matrix, s.vs.buffers[1].bytes_len = sizeof(matrix);
    s.fs.buffers[0].bytes = args, s.fs.buffers[0].bytes_len = sizeof(args);
    const struct mfrp_draw d = {.primitive = 3, .vertex_count = W * H * 6, .instance_count = (uint32_t)times};
    if (!mfrp_draw(pass, &s, &d, err, n)) return mfrp_pass_abort(pass), 0;
    return mfrp_pass_end(pass, us, err, n);
}

static void two_for_each_pixel(float (*v)[7]) {
    for (int i = 0; i < W * H * 6; i++) {
        static const uint8_t cx[6] = {0, 1, 0, 1, 1, 0}, cy[6] = {0, 0, 1, 0, 1, 1};
        const float x = (float)(i / 6 % W + cx[i % 6]), y = (float)(i / 6 / W + cy[i % 6]);
        const px c = corner(x / W, y / H);
        v[i][0] = c.r, v[i][1] = c.g, v[i][2] = c.b, v[i][3] = 1, v[i][4] = x, v[i][5] = y, v[i][6] = 0;
    }
}

/* The same pipeline and the same buffer in two passes: the second one has to draw as well */
static void again(void) {
    void *memory;
    char err[1024] = "";
    const uint32_t corners = bo_new(W * H * 6 * 28, &memory);
    const struct test color = {.vertex = "SimpleColorVertex", .fragment = "SimpleColorFragment", .to = {0, 0, W, H}};
    now = &color;
    two_for_each_pixel(memory);
    struct mfrp_pipeline *p = pipeline(&color, err, sizeof(err));
    for (int pass = 1; pass <= 2; pass++) {
        uint64_t us = 0;
        memset(target_px, 0, 4 * W * H);
        const int good = p && triangles(corners, p, 1, &us, err, sizeof(err));
        int wrong = 0;
        for (int i = 0; i < W * H; i++) {
            const px e = e_color(i % W, i / W, 0, 0);
            const uint8_t *g = target_px + 4 * i;
            wrong += abs(g[0] - (int)lrintf(e.b * 255)) > 1 || abs(g[1] - (int)lrintf(e.g * 255)) > 1 || abs(g[2] - (int)lrintf(e.r * 255)) > 1;
        }
        printf("%s 65536 triangles, pass %d        %d wrong %s, %u us\n", good && !wrong ? "ok  " : "FAIL", pass, wrong, good ? "" : err, (unsigned)us);
        failures += !good || wrong;
    }
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    folder = argv[1];
    setvbuf(stdout, NULL, _IOLBF, 0);
    setenv("MESA_SHADER_CACHE_DISABLE", "true", 0);
    void *a, *b;
    target = bo_new(4 * W * H, &a), texture = bo_new(4 * TW * TH, &b);
    if (!target || !texture) { perror("panfrost"); return 2; }
    target_px = a, texture_px = b;
    uint32_t r = 1;
    for (int i = 0; i < TW * TH; i++) {
        r = r * 1664525u + 1013904223u;
        const uint32_t alpha = 128 + (r >> 25);
        texture_px[4 * i] = (uint8_t)((r >> 8 & 255) * alpha / 255), texture_px[4 * i + 1] = (uint8_t)((r >> 16 & 255) * alpha / 255);
        texture_px[4 * i + 2] = (uint8_t)((i % TW) * alpha / 64), texture_px[4 * i + 3] = (uint8_t)alpha;
    }
    if (!mfcs_init(0)) { puts("FAIL no GPU"); return 1; }
    const struct rect all = {0, 0, TW, TH}, same = {32, 16, TW, TH}, wide = {8, 4, 236, 118}, screen = {0, 0, W, H};
    const struct test tests[] = {
        {"color", "SimpleColorVertex", "SimpleColorFragment", wide, all, e_color, .tolerance = 1},
        {"color, blended", "SimpleColorVertex", "SimpleColorFragment", wide, all, e_blend, .blend = 1, .load = 1, .tolerance = 1},
        {"texture, same size", "SimpleVertex", "SimpleTextureFragment", same, all, e_nearest, .nearest = 1, .tolerance = 0},
        {"texture, enlarged", "SimpleVertex", "SimpleTextureFragment", wide, all, e_linear, .tolerance = 3},
        {"texture, tinted", "SimpleVertex", "SimpleTextureTintFragment", same, all, e_tint, {.9f, .5f, .25f, 1, .8f}, .pixels = 1, .tolerance = 1},
        {"texture, tinted, enlarged", "SimpleVertex", "SimpleTextureTintFragment", wide, all, e_tint, {.9f, .5f, .25f, 1, .8f}, .pixels = 1, .tolerance = 3},
        {"group fade", "SimpleVertex", "GroupFadeTextureFragment", same, all, e_fade, {.6f, .7f}, .texture_slot = 7, .pixels = 1, .tolerance = 1},
        {"group fade, past the edge", "SimpleVertex", "GroupFadeTextureFragment", (struct rect){16, 8, 96, 96}, (struct rect){-16, -16, 96, 96}, e_fade, {.6f, .7f}, .texture_slot = 7, .pixels = 1, .tolerance = 1},
        {"grayscale", "SimpleVertex", "SimpleGrayscale", same, all, e_gray, .texture_slot = 1, .pixels = 1, .tolerance = 1},
        {"over, in place", "SimpleVertex", "InPlaceSover", screen, all, e_over, {.3f, .1f, .2f, .4f}, .load = 1, .tolerance = 1},
        {"unpremultiply, in place", "SimpleVertex", "InPlaceAlphaUnpremultiply", screen, all, e_unpremultiply, .load = 1, .tolerance = 1},
        {"window", "UberCompositeVertex", "UberCompositeFragment", wide, all, e_uber, .w = 1, .tolerance = 3},
        {"window, with effects", "UberCompositeVertex", "UberCompositeFragment", wide, all, e_uber, {.05f, .7f, .8f}, .w = 1,
         .constants = BRIGHT | FADE | CONST_ALPHA | HDR | INVERT, .tolerance = 3},
        {"window, warped", "UberCompositeVertex", "UberCompositeFragment", wide, all, e_uber, .w = 2, .constants = MESH, .tolerance = 3},
    };
    fill();
    for (unsigned i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) run(&tests[i]);
    again();
    speed(&tests[0]), speed(&tests[3]), speed(&tests[12]);
    printf("%s\n", failures ? "there are failures" : "all right");
    return failures != 0;
}
