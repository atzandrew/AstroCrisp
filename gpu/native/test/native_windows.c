/* SPDX-License-Identifier: MIT */
/* Draws with Apple's own window server shaders, through the native driver, and checks every pixel. The cases are those of ../../device-test, and
 * what a pixel should be is worked out here on the CPU, from what each shader does according to its AIR.
 *
 * native_windows FOLDER: the folder has the functions as NAME.air (../../device-test/functions.py); they are Apple's and not in the repository */
#include "screen.h"

enum { W = 256, H = 128, TW = 64, TH = 64 };
typedef struct { float r, g, b, a; } px;
static struct picture target, texture;
static uint8_t before[H][W][4], got[H][W][4], texels[TH][TW][4];
static uint32_t vertex_words[MALI_WORDS + 1], fragment_words[MALI_WORDS + 1];
static const char *folder;

static float unorm(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static px of(const uint8_t *p) { return (px){p[2] / 255.f, p[1] / 255.f, p[0] / 255.f, p[3] / 255.f}; }
static px texel(int x, int y) { return of(texels[CLAMP(y, 0, TH - 1)][CLAMP(x, 0, TW - 1)]); }
static px mix4(px a, px b, float t) { return (px){a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t}; }
static px linear(float x, float y) { /* in texels */
    x -= .5f, y -= .5f;
    const int ix = (int)floorf(x), iy = (int)floorf(y);
    return mix4(mix4(texel(ix, iy), texel(ix + 1, iy), x - ix), mix4(texel(ix, iy + 1), texel(ix + 1, iy + 1), x - ix), y - iy);
}
static px old(int x, int y) { return of(before[y][x]); }

struct rect { float x, y, w, h; }; /* in pixels */
struct test {
    const char *name, *vertex, *fragment;
    struct rect to, from; /* the rectangle, and the part of the texture in texels */
    px (*expect)(int x, int y, float u, float v); /* the shader's result at a pixel; u and v in texels */
    float args[8];
    unsigned texture_slot;
    bool blend, nearest, load;
    int tolerance;
    bool pixels; /* the shader has its own sampler, which takes texels and not 0 to 1 */
    uint32_t constants; /* bit n: function constant n is true. All others are false */
    float w; /* for UberCompositeVertex: the texture's place comes multiplied by this */
};
static const struct test *now;

/* a colour for each corner that is a flat plane over the rectangle, so that both triangles give the same */
static px corner(float s, float t) { return (px){.1f + .5f * s + .3f * t, .9f - .6f * s, .2f + .7f * t, 1}; }
static px e_color(int x, int y, float u, float v) { return corner((x + .5f - now->to.x) / now->to.w, (y + .5f - now->to.y) / now->to.h); }
static px e_blend(int x, int y, float u, float v) {
    const px s = e_color(x, y, u, v), d = old(x, y);
    return (px){(s.r + d.r) * .5f, (s.g + d.g) * .5f, (s.b + d.b) * .5f, .5f + d.a * .5f};
}
static px e_nearest(int x, int y, float u, float v) { return texel((int)floorf(u), (int)floorf(v)); }
static px e_linear(int x, int y, float u, float v) { return linear(u, v); }
static px e_tint(int x, int y, float u, float v) {
    const px t = linear(u, v);
    const float *a = now->args;
    return (px){t.r * a[0] * a[4], t.g * a[1] * a[4], t.b * a[2] * a[4], t.a * a[3]};
}
static px e_fade(int x, int y, float u, float v) {
    const px t = u >= 0 && v >= 0 && u < TW && v < TH ? texel((int)floorf(u), (int)floorf(v)) : (px){0, 0, 0, 0}; /* its sampler gives 0 outside */
    const float a = now->args[0], b = now->args[1];
    return (px){t.r * a * b, t.g * a * b, t.b * a * b, t.a * a};
}
static px e_gray(int x, int y, float u, float v) {
    const px t = linear(u, v);
    const float l = t.r * 0.2125f + t.g * 0.7154f + t.b * 0.0721f;
    return (px){l, l, l, t.a};
}
static px e_over(int x, int y, float u, float v) {
    const px d = old(x, y);
    const float *a = now->args, k = 1 - a[3];
    return (px){a[0] + k * d.r, a[1] + k * d.g, a[2] + k * d.b, a[3] + k * d.a};
}
static px e_unpremultiply(int x, int y, float u, float v) {
    const px d = old(x, y);
    const float k = 1 / fmaxf(d.a, 0.001f);
    return (px){d.r * k, d.g * k, d.b * k, d.a};
}
enum { BRIGHT = 1, FADE = 2, CONST_ALPHA = 4, HDR = 8, INVERT = 16, MESH = 256 }; /* UberCompositeFragment's constants */
static px e_uber(int x, int y, float u, float v) {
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

static struct mali_pipeline *pipeline(const struct test *t, struct mali_function f[2]) {
    static struct mf_air_constants constants;
    memset(&constants, 0, sizeof(constants));
    for (unsigned i = 0; i < 18; i++) mf_air_constant_set(&constants, i, &(uint8_t){t->constants >> i & 1}, 1);
    struct mali_source v = source(folder, t->vertex), p = source(folder, t->fragment);
    if (t->w) v.constants = p.constants = &constants;
    const bool color = !strcmp(t->vertex, "SimpleColorVertex");
    const unsigned under = t->blend ? PIPE_BLENDFACTOR_INV_SRC_ALPHA : PIPE_BLENDFACTOR_ZERO;
    const struct mali_fixed fixed = {.samples = 1, .format = {PIPE_FORMAT_B8G8R8A8_UNORM}, .blend = {{.blend_enable = t->blend, .rgb_src_factor = PIPE_BLENDFACTOR_ONE,
        .rgb_dst_factor = under, .alpha_src_factor = PIPE_BLENDFACTOR_ONE, .alpha_dst_factor = under, .color_mask = 15}}};
    char err[1024] = "";
    if (!mali_compile_pair(&v, &p, &fixed, 1, &f[0], &f[1], err, sizeof(err))) DIE("%s: %s", t->name, err);
    /* 16 bytes for the first attribute and 8 for the second */
    const struct mali_pipeline_info info = {.vertex = &f[0], .fragment = &f[1], .fixed = &fixed, .layout = {{.stride = 28}},
        .attribute = {{color ? PIPE_FORMAT_R32G32B32A32_FLOAT : PIPE_FORMAT_R32G32_FLOAT}, {PIPE_FORMAT_R32G32_FLOAT, 16}, {t->w ? PIPE_FORMAT_R32_FLOAT : 0, 24}}};
    struct mali_pipeline *made = malloc(sizeof(*made));
    NEED(mali_pipeline_make(made, &info, &code, &descriptors));
    return made;
}
static void matrix(int w, int h) { /* pixels, from the top left */
    const float m[16] = {2.f / w, 0, 0, 0, 0, -2.f / h, 0, 0, 0, 0, 1, 0, -1, 1, 0, 1};
    set_buffer(vertex_words, 1, copied(m, sizeof(m)).gpu);
}
static void draw(const struct test *t, const struct mali_pipeline *p, int w, int h) {
    const bool color = !strcmp(t->vertex, "SimpleColorVertex");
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
    memset(vertex_words, 0, sizeof(vertex_words)), memset(fragment_words, 0, sizeof(fragment_words));
    for (unsigned i = 0; i < 31; i++) set_buffer(vertex_words, i, MALI_NULL_ADDRESS), set_buffer(fragment_words, i, MALI_NULL_ADDRESS);
    matrix(w, h), set_buffer(vertex_words, 0, copied(v, sizeof(v)).gpu), set_buffer(fragment_words, 0, copied(t->args, sizeof(t->args)).gpu);
    fragment_words[MALI_WORD_TEXTURE + t->texture_slot] = texture.handle;
    NEED(fragment_words[MALI_WORD_SAMPLER] = mali_sampler_describe(&tables, &(struct mali_sampler){.min_linear = !t->nearest, .mag_linear = !t->nearest, .normalized = 1, .lod_max = 31, .anisotropy = 1}, t->nearest));
    next_sampler = 2, own_samplers(p->fragment.function, fragment_words);
    NEED(mali_draw(&chain, &pass, &(struct mali_draw){.pipeline = p, .tables = &tables, .vertex_words = vertex_words, .fragment_words = fragment_words,
                                                      .vertex_size = (const uint32_t[31]){sizeof(v), 64}, .mode = MESA_PRIM_TRIANGLE_STRIP, .count = 4, .instances = 1,
                                                      .viewport = {0, 0, w, h, 0, 1}, .scissor = {0, 0, w, h}}));
}
static struct mali_target into(const struct picture *p, bool load) {
    struct mali_target t = target_of(p);
    return t.load = load, t.clear = !load, memcpy(t.color, (float[4]){.25, .5, .75, 1}, 16), t;
}

static void run(const struct test *t) {
    now = t;
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        uint8_t *p = before[y][x];
        if (t->load) { /* something for the shader to read: premultiplied, all alphas */
            const int a = x;
            p[3] = (uint8_t)a, p[2] = (uint8_t)(a * y / 127), p[1] = (uint8_t)(a * (127 - y) / 127), p[0] = (uint8_t)(a * ((x ^ y) & 63) / 63);
        } else memcpy(p, (uint8_t[4]){191, 128, 64, 255}, 4); /* the clear colour */
    }
    picture_move(&target, before, 0, true);
    struct mali_function f[2];
    const struct mali_pipeline *p = pipeline(t, f);
    pass_start(&(struct mali_pass){.width = W, .height = H, .targets = 1, .target = {into(&target, t->load)}});
    draw(t, p, W, H);
    const char *fault = pass_run();
    if (fault) { printf("  WRONG  %-26s %s\n", t->name, fault), bad = 1; return; }
    if (dry) { printf("  dry    %s\n", t->name); return; }
    picture_move(&target, got, 0, false);
    int worst = 0, wrong = 0, wx = 0, wy = 0, inside = 0;
    uint8_t want_at[4] = {0};
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        uint8_t want[4];
        memcpy(want, before[y][x], 4);
        const float s = (x + .5f - t->to.x) / t->to.w, u = (y + .5f - t->to.y) / t->to.h;
        const bool in = s > 0 && s < 1 && u > 0 && u < 1;
        if (in) {
            const px e = t->expect(x, y, t->from.x + s * t->from.w, t->from.y + u * t->from.h);
            want[0] = (uint8_t)lrintf(unorm(e.b) * 255), want[1] = (uint8_t)lrintf(unorm(e.g) * 255), want[2] = (uint8_t)lrintf(unorm(e.r) * 255), want[3] = (uint8_t)lrintf(unorm(e.a) * 255);
            inside++;
        }
        int off = 0;
        for (int c = 0; c < 4; c++) off = MAX2(off, abs(want[c] - got[y][x][c]));
        wrong += off > (in ? t->tolerance : 0);
        if (off > worst) worst = off, wx = x, wy = y, memcpy(want_at, want, 4);
    }
    const uint8_t *g = got[wy][wx];
    printf("  %s %-26s %5d pixels drawn, %d wrong, worst off by %d", wrong ? "WRONG " : "ok    ", t->name, inside, wrong, worst);
    if (wrong) printf(" at %d,%d: %d %d %d %d, not %d %d %d %d (bgra)", wx, wy, g[0], g[1], g[2], g[3], want_at[0], want_at[1], want_at[2], want_at[3]);
    putchar('\n'), bad |= wrong != 0;
}

/* The whole panel, 60 times */
static void speed(const struct test *t) {
    enum { PW = 1080, PH = 2340 };
    static struct picture panel;
    if (!panel.handle) panel = picture_make(PIPE_FORMAT_B8G8R8A8_UNORM, PW, PH, 1, target.texture.tiled);
    struct test full = *t;
    full.to = (struct rect){0, 0, PW, PH};
    struct mali_function f[2];
    const struct mali_pipeline *p = pipeline(&full, f);
    const double start = now_ms();
    for (int i = 0; i < 60; i++) {
        pass_start(&(struct mali_pass){.width = PW, .height = PH, .targets = 1, .target = {into(&panel, false)}});
        draw(&full, p, PW, PH);
        const char *fault = pass_run();
        if (fault) { printf("  WRONG  full panel: %s\n", fault), bad = 1; return; }
    }
    printf("  info   full panel, %-15s %.2f ms a frame\n", t->name, (now_ms() - start) / 60);
}

/* Each pixel gets two triangles of its own, in as many draws as is said. Twice, as a second pass has to draw as well */
static void many(int draws) {
    static struct memory corners;
    const struct test t = {.name = "many", .vertex = "SimpleColorVertex", .fragment = "SimpleColorFragment", .to = {0, 0, W, H}};
    now = &t;
    if (!corners.at.gpu) NEED((corners = gpu_memory(W * H * 6 * 28, 0)).at.gpu);
    float (*v)[7] = corners.at.cpu;
    for (int i = 0; i < W * H * 6; i++) {
        static const uint8_t cx[6] = {0, 1, 0, 1, 1, 0}, cy[6] = {0, 0, 1, 0, 1, 1};
        const float x = (float)(i / 6 % W + cx[i % 6]), y = (float)(i / 6 / W + cy[i % 6]);
        const px c = corner(x / W, y / H);
        memcpy(v[i], (float[7]){c.r, c.g, c.b, 1, x, y}, 28);
    }
    struct mali_function f[2];
    const struct mali_pipeline *p = pipeline(&t, f);
    for (int turn = 1; turn <= 2; turn++) {
        memset(target.memory.at.cpu, 0, target.memory.size), memset(vertex_words, 0, sizeof(vertex_words)), memset(fragment_words, 0, sizeof(fragment_words));
        pass_start(&(struct mali_pass){.width = W, .height = H, .targets = 1, .target = {into(&target, false)}});
        set_buffer(vertex_words, 0, corners.at.gpu), matrix(W, H);
        set_buffer(fragment_words, 0, copied(t.args, sizeof(t.args)).gpu);
        struct mali_draw d = {.pipeline = p, .tables = &tables, .vertex_words = vertex_words, .fragment_words = fragment_words,
                              .vertex_size = (const uint32_t[31]){W * H * 6 * 28}, .mode = MESA_PRIM_TRIANGLES, .count = W * H * 6 / draws,
                              .instances = 1, .viewport = {0, 0, W, H, 0, 1}, .scissor = {0, 0, W, H}};
        const double start = now_ms();
        for (int i = 0; i < draws; i++) NEED(mali_draw(&chain, &pass, &d)), d.first += d.count;
        const double took = now_ms() - start;
        const char *fault = pass_run();
        const double ran = now_ms() - start - took;
        int wrong = 0;
        picture_move(&target, got, 0, false);
        for (int i = 0; i < W * H && !fault && !dry; i++) {
            const px e = e_color(i % W, i / W, 0, 0);
            const uint8_t *g = got[i / W][i % W];
            wrong += abs(g[0] - (int)lrintf(e.b * 255)) > 1 || abs(g[1] - (int)lrintf(e.g * 255)) > 1 || abs(g[2] - (int)lrintf(e.r * 255)) > 1;
        }
        printf("  %s 65,536 triangles in %5d draws, pass %d: %d wrong %s (CPU %.2f us a draw, GPU %.1f ms)\n", fault || wrong ? "WRONG " : dry ? "dry   " : "ok    ", draws, turn, wrong, fault ? fault : "", took * 1000 / draws, ran);
        fflush(stdout), bad |= fault || wrong;
    }
}

static void all(void) {
    uint32_t r = 1;
    for (int i = 0; i < TW * TH; i++) {
        r = r * 1664525u + 1013904223u;
        const uint32_t alpha = 128 + (r >> 25);
        memcpy(texels[i / TW][i % TW], (uint8_t[4]){(r >> 8 & 255) * alpha / 255, (r >> 16 & 255) * alpha / 255, (i % TW) * alpha / 64, alpha}, 4);
    }
    picture_move(&texture, texels, 0, true);
    const struct rect all = {0, 0, TW, TH}, same = {32, 16, TW, TH}, wide = {8, 4, 236, 118}, screen = {0, 0, W, H};
    const struct test tests[] = {
        {"color", "SimpleColorVertex", "SimpleColorFragment", wide, all, e_color, .tolerance = 1},
        {"color, blended", "SimpleColorVertex", "SimpleColorFragment", wide, all, e_blend, .blend = 1, .load = 1, .tolerance = 1},
        {"texture, same size", "SimpleVertex", "SimpleTextureFragment", same, all, e_nearest, .nearest = 1, .tolerance = 0},
        {"texture, enlarged", "SimpleVertex", "SimpleTextureFragment", wide, all, e_linear, .tolerance = 3},
        {"texture, tinted", "SimpleVertex", "SimpleTextureTintFragment", same, all, e_tint, {.9f, .5f, .25f, 1, .8f}, .pixels = 1, .tolerance = 1},
        {"texture, tinted, enlarged", "SimpleVertex", "SimpleTextureTintFragment", wide, all, e_tint, {.9f, .5f, .25f, 1, .8f}, .pixels = 1, .tolerance = 3},
        {"group fade", "SimpleVertex", "GroupFadeTextureFragment", same, all, e_fade, {.6f, .7f}, .texture_slot = 7, .pixels = 1, .tolerance = 1},
        {"group fade, past the edge", "SimpleVertex", "GroupFadeTextureFragment", {16, 8, 96, 96}, {-16, -16, 96, 96}, e_fade, {.6f, .7f}, .texture_slot = 7, .pixels = 1, .tolerance = 1},
        {"grayscale", "SimpleVertex", "SimpleGrayscale", same, all, e_gray, .texture_slot = 1, .pixels = 1, .tolerance = 1},
        {"over, in place", "SimpleVertex", "InPlaceSover", screen, all, e_over, {.3f, .1f, .2f, .4f}, .load = 1, .tolerance = 1},
        {"unpremultiply, in place", "SimpleVertex", "InPlaceAlphaUnpremultiply", screen, all, e_unpremultiply, .load = 1, .tolerance = 1},
        {"window", "UberCompositeVertex", "UberCompositeFragment", wide, all, e_uber, .w = 1, .tolerance = 3},
        {"window, with effects", "UberCompositeVertex", "UberCompositeFragment", wide, all, e_uber, {.05f, .7f, .8f}, .w = 1, .constants = BRIGHT | FADE | CONST_ALPHA | HDR | INVERT, .tolerance = 3},
        {"window, warped", "UberCompositeVertex", "UberCompositeFragment", wide, all, e_uber, .w = 2, .constants = MESH, .tolerance = 3},
    };
    for (unsigned i = 0; i < ARRAY_SIZE(tests); i++) run(&tests[i]), fflush(stdout);
    many(1), many(1 << 10), many(1 << 14), many(1 << 15), many(1 << 16);
    speed(&tests[0]), speed(&tests[3]), speed(&tests[12]);
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    folder = argv[1];
    glsl_type_singleton_init_or_ref();
    int wrong = 0;
    const char *only = getenv("ONLY"); /* linear or tiles */
    for (int tiled = 0; tiled < 2; tiled++) {
        if (only && (only[0] == 't') != tiled) continue;
        printf("%s\n", tiled ? "in tiles" : "linear"), fflush(stdout);
        const pid_t pid = fork();
        if (!pid) {
            alarm(60), screen_open();
            target = picture_make(PIPE_FORMAT_B8G8R8A8_UNORM, W, H, 1, tiled), texture = picture_make(PIPE_FORMAT_B8G8R8A8_UNORM, TW, TH, 1, tiled);
            all(), exit(bad);
        }
        int status;
        waitpid(pid, &status, 0);
        if (WIFSIGNALED(status)) printf("  WRONG  died of signal %d\n", WTERMSIG(status));
        wrong += status != 0;
    }
    return wrong != 0;
}
