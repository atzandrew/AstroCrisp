/* SPDX-License-Identifier: MIT */
/* What a pipeline and a pass can be set to: blending, depth, stencil, 4 samples, resolves, attributes, interpolation, counting, clipping.
 * Every sample is compared with what it should be, which is worked out here from the triangle and Metal's sample positions.
 *
 * native_states FOLDER: where the functions are (shaders/ and ../../device-test/samples) */
#include "screen.h"

enum { W = 70, H = 45 };
typedef struct { float c[4]; } px;
static const char *folder;
static const float at[4][2] = {{.375f, .125f}, {.875f, .375f}, {.125f, .625f}, {.625f, .875f}}; /* Metal's */
/* in pixels; no edge goes through a sample */
static const float big[3][2] = {{3.3f, 2.2f}, {66.1f, 9.7f}, {20.4f, 43.6f}}, small[3][2] = {{30.2f, 1.1f}, {60.7f, 40.3f}, {8.6f, 30.9f}};
static const px back = {{.2f, .4f, .6f, 1}}, one = {{1, 0, .5f, 1}}, two = {{0, .8f, .1f, 1}};
static int samples = 1; /* of the pass that is looked at */

static bool inside(const float t[3][2], int x, int y, int s) {
    const float px_ = x + (samples > 1 ? at[s][0] : .5f), py = y + (samples > 1 ? at[s][1] : .5f);
    int sign = 0;
    for (int i = 0; i < 3; i++) {
        const float *a = t[i], *b = t[(i + 1) % 3];
        sign += (b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (px_ - a[0]) > 0 ? 1 : -1;
    }
    return abs(sign) == 3;
}

/* ---- drawing ---- */

struct shape {
    const float (*t)[2];
    float z;
    const char *fragment; /* NULL: none */
    px color;
    const struct mali_depth *depth;
    uint8_t reference;
    struct pan_blend_equation blend; /* all 0: it only writes */
    const char *vertex; /* NULL: place */
    const float (*next)[2]; /* a second triangle in the same draw */
    float w, near, far; /* 0: 1, 0, 1 */
    int instances;
    bool coverage, opaque /* alpha to one */, cull_front, cull_back, reads_only;
    enum mali_count counts;
    uint64_t counter;
    float constant[4];
    uint32_t texture;
};
static const struct mali_depth nearer = {.compare = 1, .write = true}, writes = {.compare = 1, .write = true, .stencil = true, .front = {7, 0, 0, 2, 255, 255}, .back = {7, 0, 0, 2, 255, 255}},
                               tests = {.compare = 7, .stencil = true, .front = {2, 0, 0, 0, 255, 255}, .back = {2, 0, 0, 0, 255, 255}};

static void wrong(const char *test, const char *why) { printf("  WRONG  %-46s %s\n", test, why), bad = 1, fflush(stdout); }
static struct mali_pipeline *pipeline(const char *test, const struct mali_pass *p, const struct shape *s) {
    struct mali_source v = source(folder, s->vertex ? s->vertex : "place"), f = {0};
    if (s->fragment) f = source(folder, s->fragment);
    struct mali_fixed *fixed = calloc(1, sizeof(*fixed));
    fixed->samples = MAX2(p->samples, 1), fixed->alpha_to_coverage = s->coverage, fixed->alpha_to_one = s->opaque;
    for (unsigned i = 0; i < p->targets; i++) {
        fixed->format[i] = p->target[i].texture.format, fixed->blend[i] = s->blend;
        if (!s->blend.blend_enable && !s->blend.color_mask) fixed->blend[i].color_mask = s->reads_only ? 0 : 15;
    }
    struct mali_function *code_of = calloc(2, sizeof(*code_of));
    struct mali_pipeline *made = calloc(1, sizeof(*made));
    char err[1024] = "";
    if (!mali_compile_pair(&v, s->fragment ? &f : NULL, fixed, 0, &code_of[0], &code_of[1], err, sizeof(err))) return wrong(test, err), NULL;
    NEED(mali_pipeline_make(made, &(struct mali_pipeline_info){.vertex = &code_of[0], .fragment = &code_of[1], .fixed = fixed}, &code, &descriptors));
    return made;
}
static uint32_t *words_new(void) {
    static uint32_t room[16][MALI_WORDS + 1], next;
    uint32_t *w = room[next++ % 16];
    memset(w, 0, sizeof(room[0]));
    for (unsigned i = 0; i < 31; i++) set_buffer(w, i, MALI_NULL_ADDRESS);
    return w;
}
static bool run(const char *test, struct mali_pass p, const struct shape *shapes, int n) {
    p.width = W, p.height = H, samples = MAX2(p.samples, 1);
    const struct mali_pipeline *made[4];
    for (int i = 0; i < n; i++) if (!(made[i] = pipeline(test, &p, &shapes[i]))) return false;
    pass_start(&p);
    for (int i = 0; i < n; i++) {
        const struct shape *s = &shapes[i];
        float v[6][4];
        const int corners = s->next ? 6 : 3;
        for (int k = 0; k < corners; k++) {
            const float *xy = k < 3 ? s->t[k] : s->next[k - 3], w = s->w ? s->w : 1;
            v[k][0] = (xy[0] / W * 2 - 1) * w, v[k][1] = (1 - xy[1] / H * 2) * w, v[k][2] = s->z * w, v[k][3] = w;
        }
        uint32_t *vertex = words_new(), *fragment = words_new();
        set_buffer(vertex, 0, copied(v, sizeof(v)).gpu), set_buffer(fragment, 0, copied(&s->color, sizeof(px)).gpu);
        fragment[MALI_WORD_TEXTURE] = s->texture;
        struct mali_draw d = {.pipeline = made[i], .tables = &tables, .vertex_words = vertex, .fragment_words = fragment, .mode = MESA_PRIM_TRIANGLES, .count = corners,
                              .instances = MAX2(s->instances, 1), .viewport = {0, 0, W, H, s->near, s->far ? s->far : 1}, .scissor = {0, 0, W, H}, .depth = s->depth,
                              .reference = {s->reference, s->reference}, .counts = s->counts, .counter = s->counter, .cull_front = s->cull_front, .cull_back = s->cull_back};
        memcpy(d.blend_constant, s->constant, 16);
        NEED(mali_draw(&chain, &pass, &d));
    }
    const char *fault = pass_run();
    if (fault) return wrong(test, fault), false;
    if (dry) printf("  dry    %s\n", test), fflush(stdout);
    return !dry;
}

/* ---- looking ---- */

static bool tiled;
static struct picture make(enum pipe_format format, int n) {
    struct picture p = picture_make(format, W, H, n, tiled);
    return memset(p.memory.at.cpu, 0xEE, p.memory.size), p;
}
static struct mali_target to(const struct picture *p, int load /* 0 nothing, 1 load, 2 clear */, bool store, px clear) {
    struct mali_target t = target_of(p);
    return t.load = load == 1, t.clear = load == 2, t.store = store, t.stencil = (uint8_t)clear.c[3], memcpy(t.color, clear.c, 16), t;
}
static void resolve_to(struct mali_target *t, const struct picture *p) { t->resolve_texture = p->texture, t->resolved = p->memory.at.gpu; }
/* One sample of all pixels as 4 floats. sRGB comes linear */
static px *values(const struct picture *p, unsigned s) {
    static px all[W * H];
    static uint8_t raw[W * H * 16];
    const enum pipe_format f = p->texture.format;
    picture_move(p, raw, s, false);
    for (int i = 0; i < W * H; i++) {
        all[i] = (px){{0, 0, 0, 1}};
        if (f == PIPE_FORMAT_Z32_FLOAT) memcpy(&all[i], raw + 4 * i, 4);
        else if (f == PIPE_FORMAT_Z16_UNORM) all[i].c[0] = ((uint16_t *)raw)[i] / 65535.f;
        else if (f == PIPE_FORMAT_S8_UINT) all[i].c[0] = raw[i];
        else util_format_unpack_rgba(f, &all[i], raw + i * util_format_get_blocksize(f), 1);
    }
    return all;
}
typedef px (*expected)(int x, int y, int s);
enum { AVERAGED = -1 }; /* one sample that is the average of what each should be */
static int only = 4; /* channels that count */
static void look(const char *test, const struct picture *p, expected want, int n, float limit) {
    int off_by = 0;
    float worst = 0;
    char where[200] = "";
    for (int s = 0; s < abs(n); s++) {
        const px *got = values(p, s);
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            px w = {{0}};
            if (n > 0) w = want(x, y, s);
            else for (int k = 0; k < samples; k++) for (int c = 0; c < 4; c++) w.c[c] += want(x, y, k).c[c] / samples;
            const px g = got[y * W + x];
            float off = 0;
            for (int c = 0; c < only; c++) { const float d = fabsf(w.c[c] - g.c[c]); if (!(d <= off)) off = isnan(d) ? 1e9f : d; }
            off_by += off > limit;
            if (off > worst) {
                worst = off;
                snprintf(where, sizeof(where), " at %d,%d sample %d: %g %g %g %g, not %g %g %g %g", x, y, s, g.c[0], g.c[1], g.c[2], g.c[3], w.c[0], w.c[1], w.c[2], w.c[3]);
            }
        }
    }
    printf("  %s %-46s %d wrong, worst off by %.5f%s\n", off_by ? "WRONG " : "ok    ", test, off_by, worst, off_by ? where : ""), bad |= off_by != 0, fflush(stdout);
}

static px e_one(int x, int y, int s) { return inside(big, x, y, s) ? one : back; }
static px e_two(int x, int y, int s) { return inside(small, x, y, s) ? two : e_one(x, y, s); }
static px e_near(int x, int y, int s) { return inside(big, x, y, s) ? one : inside(small, x, y, s) ? two : back; } /* one is nearer */
static px e_each(int x, int y, int s) { return inside(big, x, y, s) ? (px){{s / 4.f, 1 - s / 4.f, s == 2, 1}} : back; }
static px e_depth(int x, int y, int s) { return (px){{inside(big, x, y, s) ? .25f : inside(small, x, y, s) ? .5f : 1, 0, 0, 1}}; }
static px e_depth0(int x, int y, int s) { return e_depth(x, y, 0); }
static px e_where(int x, int y, int s) { return inside(big, x, y, s) ? (px){{x + .5f, y + .5f, .25f, .5f}} : back; }
static px e_where4(int x, int y, int s) { return inside(big, x, y, s) ? (px){{x + .5f, y + .5f, .25f + s, .5f}} : back; }
static px e_cut(int x, int y, int s) { return x >= W / 2 && inside(big, x, y, 0) ? one : back; }
static px e_which(int x, int y, int s) { return inside(small, x, y, 0) ? (px){{1, .5f, 0, 1}} : inside(big, x, y, 0) ? (px){{0, .5f, 0, 1}} : back; }
static px e_back(int x, int y, int s) { return back; }
static px e_taken(int x, int y, int s) { return inside(big, x, y, 0) ? (px){{x / 255.f, y / 255.f, .2f, 1}} : back; }
static px e_less(int x, int y, int s) { return inside(small, x, y, 0) ? two : inside(big, x, y, 0) ? one : back; }
static px e_less_z(int x, int y, int s) { return (px){{inside(small, x, y, 0) ? .2f : inside(big, x, y, 0) ? .25f : 1, 0, 0, 1}}; }
static px e_greater(int x, int y, int s) { return inside(big, x, y, 0) ? one : inside(small, x, y, 0) ? two : back; }
static px e_greater_z(int x, int y, int s) { return (px){{inside(big, x, y, 0) ? .25f : inside(small, x, y, 0) ? .6f : 1, 0, 0, 1}}; }
static px e_range(int x, int y, int s) { return (px){{inside(big, x, y, s) ? .375f : 1, 0, 0, 1}}; }
static px e_stencil(int x, int y, int s) { return (px){{inside(big, x, y, s) ? 7 : 3, 0, 0, 1}}; }
static px e_masked(int x, int y, int s) { return inside(big, x, y, s) && inside(small, x, y, s) ? two : back; }

/* ---- the tests ---- */

static void four_samples(void) {
    static const struct { enum pipe_format format; const char *name; float limit; int channels; } formats[] = {
        {PIPE_FORMAT_B8G8R8A8_UNORM, "BGRA8", .0045f, 4}, {PIPE_FORMAT_B8G8R8A8_SRGB, "BGRA8 sRGB", .012f, 4}, {PIPE_FORMAT_R16G16B16A16_FLOAT, "RGBA16F", .002f, 4},
        {PIPE_FORMAT_R10G10B10A2_UNORM, "RGB10A2", .0015f, 4}, {PIPE_FORMAT_R32_FLOAT, "R32F", .002f, 1}, {PIPE_FORMAT_R32G32B32A32_FLOAT, "RGBA32F", .002f, 4}};
    const struct shape first = {big, .25f, "paint", one}, second = {small, .5f, "paint", two};
    for (unsigned i = 0; i < ARRAY_SIZE(formats); i++) {
        char name[4][100];
        static const char *const what[] = {"samples stored", "loaded, drawn over, resolved", "resolved, samples not stored", "samples stored and resolved"};
        for (int k = 0; k < 4; k++) snprintf(name[k], sizeof(name[k]), "4x %s: %s", formats[i].name, what[k]);
        const float limit = formats[i].limit;
        only = formats[i].channels;
        struct picture m = make(formats[i].format, 4), r[3];
        for (int k = 0; k < 3; k++) r[k] = make(formats[i].format, 1);
        struct mali_pass p = {.samples = 4, .targets = 1, .target = {to(&m, 2, true, back)}};
        if (run(name[0], p, &first, 1)) look(name[0], &m, e_one, 4, limit);
        p.target[0] = to(&m, 1, false, back), resolve_to(&p.target[0], &r[0]);
        if (run(name[1], p, &second, 1)) look(name[1], &r[0], e_two, AVERAGED, limit);
        p.target[0] = to(&m, 2, false, back), resolve_to(&p.target[0], &r[1]);
        if (run(name[2], p, &first, 1)) look(name[2], &r[1], e_one, AVERAGED, limit);
        p.target[0] = to(&m, 2, true, back), resolve_to(&p.target[0], &r[2]);
        if (run(name[3], p, &first, 1)) look(name[3], &r[2], e_one, AVERAGED, limit), look("  the samples", &m, e_one, 4, limit);
    }
    only = 4;
    struct picture m = make(PIPE_FORMAT_B8G8R8A8_UNORM, 4), r = make(PIPE_FORMAT_B8G8R8A8_UNORM, 1);
    struct mali_pass p = {.samples = 4, .targets = 1, .target = {to(&m, 2, true, back)}};
    resolve_to(&p.target[0], &r);
    if (run("a colour for each sample", p, &(struct shape){big, .25f, "each"}, 1)) look("a colour for each sample", &m, e_each, 4, .0045f), look("  resolved", &r, e_each, AVERAGED, .0045f);
    for (int k = 0; k < 3; k++) { /* alpha 0, half, 1 as coverage */
        struct shape s = {big, .25f, "paint", one, .coverage = true};
        s.color.c[3] = k / 2.f;
        if (!run("alpha to coverage", p, &s, 1)) continue;
        int in = 0, hit = 0;
        for (int i = 0; i < 4; i++) {
            const px *v = values(&m, i);
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) if (inside(big, x, y, i)) in++, hit += v[y * W + x].c[0] > .9f;
        }
        const bool right = k == 0 ? !hit : k == 2 ? hit == in : abs(2 * hit - in) < in / 10;
        printf("  %s alpha to coverage, alpha %.1f: %d of %d samples\n", right ? "ok    " : "WRONG ", k / 2.f, hit, in), bad |= !right;
    }
}

static void depth_and_stencil(void) {
    for (int n = 1; n <= 4; n += 3) for (int k = 0; k < 2; k++) {
        const enum pipe_format zf = k ? PIPE_FORMAT_Z16_UNORM : PIPE_FORMAT_Z32_FLOAT;
        char name[100];
        snprintf(name, sizeof(name), "%dx depth, %s", n, k ? "Z16" : "Z32F");
        struct picture m = make(PIPE_FORMAT_B8G8R8A8_UNORM, n), z = make(zf, n), z1 = make(zf, 1);
        const struct shape both[] = {{big, .25f, "paint", one, &nearer}, {small, .5f, "paint", two, &nearer}};
        struct mali_pass p = {.samples = n, .targets = 1, .target = {to(&m, 2, true, back)}, .depth = to(&z, 2, true, (px){{1}})};
        if (n > 1) resolve_to(&p.depth, &z1);
        if (run(name, p, both, 2)) {
            look(name, &m, e_near, n, .0045f), look("  the depth", &z, e_depth, n, k ? 1e-5f : 1e-6f);
            if (n > 1) look("  the depth of sample 0, resolved", &z1, e_depth0, 1, k ? 1e-5f : 1e-6f);
        }
        /* the same with the nearer one in an earlier pass, and nothing to write colours with */
        snprintf(name, sizeof(name), "%dx depth, %s, in two passes", n, k ? "Z16" : "Z32F");
        const struct shape before = {big, .25f, NULL, .depth = &nearer};
        struct mali_pass q = {.samples = n, .depth = to(&z, 2, true, (px){{1}})};
        if (!run(name, q, &before, 1) && !dry) continue;
        p.target[0] = to(&m, 2, true, back), p.depth = to(&z, 1, true, back);
        if (run(name, p, &both[1], 1)) look(name, &z, e_depth, n, k ? 1e-5f : 1e-6f);
    }
    for (int n = 1; n <= 4; n += 3) {
        const char *name = n > 1 ? "4x stencil" : "1x stencil", *later = n > 1 ? "4x stencil, in a later pass" : "1x stencil, in a later pass";
        struct picture m = make(PIPE_FORMAT_B8G8R8A8_UNORM, n), z = make(PIPE_FORMAT_Z32_FLOAT, n), s = make(PIPE_FORMAT_S8_UINT, n);
        const struct shape put = {big, .25f, "paint", one, &writes, 7}, test = {small, .5f, "paint", two, &tests, 7};
        struct mali_pass p = {.samples = n, .targets = 1, .target = {to(&m, 2, false, back)}, .depth = to(&z, 2, true, (px){{1}}), .stencil = to(&s, 2, true, (px){{0, 0, 0, 3}})};
        if (run(name, p, &put, 1)) look(name, &s, e_stencil, n, 0);
        p.target[0] = to(&m, 2, true, back), p.depth = to(&z, 1, false, back), p.stencil = to(&s, 1, false, back);
        if (run(later, p, &test, 1)) look(later, &m, e_masked, n, .0045f);
    }
    struct picture m = make(PIPE_FORMAT_B8G8R8A8_UNORM, 1), z = make(PIPE_FORMAT_Z32_FLOAT, 1);
    struct mali_pass p = {.targets = 1, .target = {to(&m, 2, true, back)}, .depth = to(&z, 2, true, (px){{1}})};
    for (int far = 0; far < 2; far++) {
        const char *name = far ? "[[depth(greater)]]" : "[[depth(less)]]";
        const struct shape both[] = {{big, .25f, "paint", one, &nearer}, {small, far ? .2f : .4f, far ? "greater" : "less", two, &nearer}};
        if (run(name, p, both, 2)) look(name, &m, far ? e_greater : e_less, 1, .0045f), look("  the depth it leaves", &z, far ? e_greater_z : e_less_z, 1, 1e-6f);
    }
    if (run("a viewport from 0.25 to 0.75", p, &(struct shape){big, .25f, "paint", one, &nearer, .near = .25f, .far = .75f}, 1)) look("a viewport from 0.25 to 0.75", &z, e_range, 1, 1e-6f);
    /* 'big' goes clockwise on the screen, which is the front for Metal */
    if (run("only backs, culled", p, &(struct shape){big, .25f, "paint", one, .cull_front = true}, 1)) look("only backs, culled", &m, e_back, 1, .0045f);
    if (run("only fronts, kept", p, &(struct shape){big, .25f, "paint", one, .cull_back = true}, 1)) look("only fronts, kept", &m, e_one, 1, .0045f);
}

static void inputs(void) {
    for (int n = 1; n <= 4; n += 3) {
        const char *name = n > 1 ? "[[position]], a shader for each sample" : "[[position]]";
        struct picture m = make(PIPE_FORMAT_R32G32B32A32_FLOAT, n);
        if (run(name, (struct mali_pass){.samples = n, .targets = 1, .target = {to(&m, 2, true, back)}}, &(struct shape){big, .25f, n > 1 ? "where4" : "where", .w = 2}, 1))
            look(name, &m, n > 1 ? e_where4 : e_where, n, 1e-4f);
    }
    struct picture m = make(PIPE_FORMAT_R32G32B32A32_FLOAT, 1), from = make(PIPE_FORMAT_B8G8R8A8_UNORM, 1);
    struct mali_pass p = {.targets = 1, .target = {to(&m, 2, true, back)}};
    for (int i = 1; i <= 2; i++) {
        const char *name = i > 1 ? "[[primitive_id]] of a second instance" : "[[primitive_id]]";
        if (run(name, p, &(struct shape){big, .25f, "which", .next = small, .instances = i}, 1)) look(name, &m, e_which, 1, 1e-4f);
    }
    if (run("[[clip_distance]]", p, &(struct shape){big, .25f, "paint", one, .vertex = "cut"}, 1)) look("[[clip_distance]]", &m, e_cut, 1, 1e-4f);
    if (run("only the clear", p, NULL, 0)) look("only the clear", &m, e_back, 1, 1e-4f);

    static uint8_t pixels[H][W][4];
    static px under[H][W];
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) memcpy(pixels[y][x], (uint8_t[4]){51, (uint8_t)y, (uint8_t)x, 255}, 4), under[y][x] = back;
    picture_move(&from, pixels, 0, true), picture_move(&m, under, 0, true);
    if (run("a target that is only read", (struct mali_pass){.targets = 1, .target = {to(&from, 1, true, back)}}, &(struct shape){big, .25f, "take", .reads_only = true, .texture = m.handle}, 1))
        look("a target that is only read", &m, e_taken, 1, 1e-4f);
}

/* Attributes of all kinds, and outputs of all kinds, into two targets */
static const float corner[3][2] = {{0, 0}, {1, .25f}, {.5f, 2}}, depths[3] = {1, 2, 4}, shift[2][2] = {{0, 0}, {.25f, -.125f}};
static const uint8_t tint[2][4] = {{255, 51, 102, 9}, {0, 204, 153, 9}};
static int first_instance, first_vertex, part; /* 'part': which of the two targets */
static px e_spread(int x, int y, int s) {
    px r = back;
    for (int i = 0; i < 2; i++) {
        const float *move = shift[(first_instance + i) % 2];
        float t[3][2];
        for (int k = 0; k < 3; k++) t[k][0] = small[k][0] + move[0] * W / 2, t[k][1] = small[k][1] - move[1] * H / 2;
        if (!inside(t, x, y, 0)) continue;
        const float qx = x + .5f, qy = y + .5f, whole = (t[1][0] - t[0][0]) * (t[2][1] - t[0][1]) - (t[1][1] - t[0][1]) * (t[2][0] - t[0][0]);
        float l[3], sum = 0;
        for (int k = 0; k < 3; k++) {
            const float *a = t[(k + 1) % 3], *b = t[(k + 2) % 3];
            l[k] = ((b[0] - a[0]) * (qy - a[1]) - (b[1] - a[1]) * (qx - a[0])) / whole, sum += l[k] / depths[k];
        }
        r = (px){{0}};
        const uint8_t *c = tint[(first_instance + i / 2) % 2];
        if (part) r = (px){{first_vertex, c[0] / 255.f, c[1] / 255.f, c[2] / 255.f}};
        else for (int k = 0; k < 3; k++) for (int j = 0; j < 2; j++) r.c[j] += corner[k][j] * l[k] / depths[k] / sum, r.c[2 + j] += corner[k][j] * l[k];
    }
    return r;
}
static void attributes(void) {
    struct mali_source v = source(folder, "spread"), f = source(folder, "gather");
    const struct mali_fixed fixed = {.samples = 1, .format = {PIPE_FORMAT_R32G32B32A32_FLOAT, PIPE_FORMAT_R32G32B32A32_FLOAT}, .blend = {{.color_mask = 15}, {.color_mask = 15}}};
    struct mali_function made[2];
    char err[1024] = "";
    /* buffer 1: position and corner for each vertex; 4: the shift for each instance; 2: the tint for each two instances */
    const struct mali_pipeline_info info = {.vertex = &made[0], .fragment = &made[1], .fixed = &fixed, .layout = {[1] = {24}, [4] = {8, 1, MALI_STEP_INSTANCE}, [2] = {4, 2, MALI_STEP_INSTANCE}},
        .attribute = {{PIPE_FORMAT_R32G32B32A32_FLOAT, 0, 1}, {PIPE_FORMAT_R32G32_FLOAT, 16, 1}, {PIPE_FORMAT_R32G32_FLOAT, 0, 4}, [4] = {PIPE_FORMAT_R8G8B8A8_UNORM, 0, 2}}};
    struct mali_pipeline pipe;
    if (!mali_compile_pair(&v, &f, &fixed, 1 << 1 | 1 << 2 | 1 << 4, &made[0], &made[1], err, sizeof(err))) { wrong("attributes", err); return; }
    NEED(mali_pipeline_make(&pipe, &info, &code, &descriptors));
    float corners[6][6] = {{0}};
    for (int k = 0; k < 6; k++) {
        const int c = k % 3;
        const float w = depths[c];
        memcpy(corners[k], (float[6]){(small[c][0] / W * 2 - 1) * w, (1 - small[c][1] / H * 2) * w, .5f * w, w, corner[c][0], corner[c][1]}, 24);
    }
    float shifts[4][2];
    uint8_t tints[4][4];
    for (int i = 0; i < 4; i++) memcpy(shifts[i], shift[i % 2], 8), memcpy(tints[i], tint[i % 2], 4);
    for (int k = 0; k < 2; k++) {
        const char *name = k ? "attributes, with a first vertex and instance" : "attributes, and how they get to the pixels";
        struct picture a = make(PIPE_FORMAT_R32G32B32A32_FLOAT, 1), b = make(PIPE_FORMAT_R32G32B32A32_FLOAT, 1);
        first_vertex = 3 * k, first_instance = k, samples = 1;
        pass_start(&(struct mali_pass){.width = W, .height = H, .targets = 2, .target = {to(&a, 2, true, back), to(&b, 2, true, back)}});
        uint32_t *vw = words_new(), *fw = words_new();
        set_buffer(vw, 1, copied(corners, sizeof(corners)).gpu), set_buffer(vw, 4, copied(shifts, sizeof(shifts)).gpu), set_buffer(vw, 2, copied(tints, sizeof(tints)).gpu);
        NEED(mali_draw(&chain, &pass, &(struct mali_draw){.pipeline = &pipe, .tables = &tables, .vertex_words = vw, .fragment_words = fw, .vertex_size = (const uint32_t[31]){[1] = 144, [4] = 32, [2] = 16},
            .mode = MESA_PRIM_TRIANGLES, .count = 3, .first = first_vertex, .instances = 2, .first_instance = first_instance, .viewport = {0, 0, W, H, 0, 1}, .scissor = {0, 0, W, H}}));
        const char *fault = pass_run();
        if (fault) { wrong(name, fault); continue; }
        if (dry) { printf("  dry    %s\n", name); continue; }
        part = 0, look(name, &a, e_spread, 1, 2e-3f), part = 1, look("  the second target", &b, e_spread, 1, 2e-3f);
    }
}

/* ---- blending ---- */

static px under[4][H][W], ink;
static struct pan_blend_equation equation;
static float constant[4] = {.3f, .9f, .45f, .7f};
static bool clamps;
static float clamped(float v) { return clamps ? CLAMP(v, 0, 1) : v; }
static float factor(enum pipe_blendfactor f, const float *s, const float *d, int c) {
    switch (f) {
    case PIPE_BLENDFACTOR_ONE: return 1;
    case PIPE_BLENDFACTOR_ZERO: return 0;
    case PIPE_BLENDFACTOR_SRC_COLOR: return s[c];
    case PIPE_BLENDFACTOR_SRC_ALPHA: return s[3];
    case PIPE_BLENDFACTOR_DST_COLOR: return d[c];
    case PIPE_BLENDFACTOR_DST_ALPHA: return d[3];
    case PIPE_BLENDFACTOR_CONST_COLOR: return constant[c];
    case PIPE_BLENDFACTOR_CONST_ALPHA: return constant[3];
    case PIPE_BLENDFACTOR_INV_SRC_COLOR: return 1 - s[c];
    case PIPE_BLENDFACTOR_INV_SRC_ALPHA: return 1 - s[3];
    case PIPE_BLENDFACTOR_INV_DST_COLOR: return 1 - d[c];
    case PIPE_BLENDFACTOR_INV_DST_ALPHA: return 1 - d[3];
    case PIPE_BLENDFACTOR_INV_CONST_COLOR: return 1 - constant[c];
    case PIPE_BLENDFACTOR_INV_CONST_ALPHA: return 1 - constant[3];
    case PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE: return c == 3 ? 1 : MIN2(s[3], 1 - d[3]);
    case PIPE_BLENDFACTOR_SRC1_COLOR: return s[(const int[4]){3, 2, 0, 1}[c]]; /* two_colors.ll: color.wzxy */
    case PIPE_BLENDFACTOR_INV_SRC1_COLOR: return 1 - factor(PIPE_BLENDFACTOR_SRC1_COLOR, s, d, c);
    case PIPE_BLENDFACTOR_SRC1_ALPHA: return s[1];
    case PIPE_BLENDFACTOR_INV_SRC1_ALPHA: return 1 - s[1];
    default: DIE("factor %d", f);
    }
}
static px e_blended(int x, int y, int s) {
    const px d = under[s][y][x];
    if (!inside(big, x, y, s)) return d;
    px r = d, i;
    for (int c = 0; c < 4; c++) i.c[c] = clamped(ink.c[c]);
    for (int c = 0; c < 4; c++) {
        if (!(equation.color_mask >> c & 1)) continue;
        const enum pipe_blend_func f = c < 3 ? equation.rgb_func : equation.alpha_func;
        const float a = i.c[c] * factor(c < 3 ? equation.rgb_src_factor : equation.alpha_src_factor, i.c, d.c, c), b = d.c[c] * factor(c < 3 ? equation.rgb_dst_factor : equation.alpha_dst_factor, i.c, d.c, c);
        r.c[c] = clamped(f == PIPE_BLEND_ADD ? a + b : f == PIPE_BLEND_SUBTRACT ? a - b : f == PIPE_BLEND_REVERSE_SUBTRACT ? b - a : f == PIPE_BLEND_MIN ? MIN2(i.c[c], d.c[c]) : MAX2(i.c[c], d.c[c]));
    }
    return r;
}
static void blending(void) {
#define F(x) PIPE_BLENDFACTOR_##x
#define EQ(name, op, s, d, aop, as, ad, mask) {name, {.blend_enable = 1, .rgb_func = PIPE_BLEND_##op, .rgb_src_factor = F(s), .rgb_dst_factor = F(d), .alpha_func = PIPE_BLEND_##aop, .alpha_src_factor = F(as), .alpha_dst_factor = F(ad), .color_mask = mask}}
#define TWO(name, op, s, d, aop, as, ad) {name, {.blend_enable = 1, .rgb_func = PIPE_BLEND_##op, .rgb_src_factor = F(s), .rgb_dst_factor = F(d), .alpha_func = PIPE_BLEND_##aop, .alpha_src_factor = F(as), .alpha_dst_factor = F(ad), .color_mask = 15}, "two_colors"}
    static const struct { const char *name; struct pan_blend_equation e; const char *shader; /* NULL: paint */ } cases[] = {
        EQ("over", ADD, ONE, INV_SRC_ALPHA, ADD, ONE, INV_SRC_ALPHA, 15),
        EQ("over, not premultiplied", ADD, SRC_ALPHA, INV_SRC_ALPHA, ADD, ONE, INV_SRC_ALPHA, 15),
        EQ("under", ADD, INV_DST_ALPHA, ONE, ADD, INV_DST_ALPHA, ONE, 15),
        EQ("plus", ADD, ONE, ONE, ADD, ONE, ONE, 15),
        EQ("minus", SUBTRACT, ONE, ONE, ADD, ONE, ZERO, 15),
        EQ("minus, the other way", REVERSE_SUBTRACT, SRC_ALPHA, ONE, ADD, ZERO, ONE, 15),
        EQ("multiply", ADD, DST_COLOR, ZERO, ADD, DST_ALPHA, ZERO, 15),
        EQ("screen", ADD, ONE, INV_SRC_COLOR, ADD, ONE, INV_SRC_ALPHA, 15),
        EQ("keep where it was", ADD, DST_ALPHA, ZERO, ADD, ZERO, ONE, 15),
        EQ("only green and alpha", ADD, ONE, INV_SRC_ALPHA, ADD, ONE, INV_SRC_ALPHA, 10),
        EQ("only red, no blending", ADD, ONE, ZERO, ADD, ONE, ZERO, 1),
        {"only blue, blending off", {.rgb_src_factor = F(ONE), .rgb_dst_factor = F(ZERO), .alpha_src_factor = F(ONE), .alpha_dst_factor = F(ZERO), .color_mask = 4}},
        {"two channels of a shader that has two", {.rgb_src_factor = F(ONE), .rgb_dst_factor = F(ZERO), .alpha_src_factor = F(ONE), .alpha_dst_factor = F(ZERO), .color_mask = 3}, "pair"},
        EQ("min", MIN, ONE, ONE, MIN, ONE, ONE, 15),
        EQ("max, over", MAX, ONE, ONE, ADD, ONE, INV_SRC_ALPHA, 15),
        EQ("a constant colour", ADD, CONST_COLOR, INV_CONST_COLOR, ADD, CONST_ALPHA, INV_CONST_ALPHA, 15),
        EQ("a constant alpha", ADD, CONST_ALPHA, INV_CONST_ALPHA, ADD, CONST_ALPHA, INV_CONST_ALPHA, 15),
        EQ("saturated", ADD, SRC_ALPHA_SATURATE, ONE, ADD, ONE, ONE, 15),
        EQ("both factors different", ADD, DST_COLOR, SRC_ALPHA, ADD, ONE, INV_SRC_ALPHA, 15),
        /* two colours for one target */
        TWO("text with a coverage for each channel", ADD, ONE, INV_SRC1_COLOR, ADD, ONE, INV_SRC1_ALPHA),
        TWO("times the second, plus what is there", ADD, SRC1_COLOR, ONE, ADD, SRC1_ALPHA, ONE),
        TWO("the second's alpha between both", ADD, SRC1_ALPHA, INV_SRC1_ALPHA, ADD, SRC1_ALPHA, INV_SRC1_ALPHA),
        TWO("what is there times the second", REVERSE_SUBTRACT, ZERO, SRC1_COLOR, ADD, ZERO, SRC1_ALPHA),
    };
    static const struct { enum pipe_format format; const char *name; float limit; bool clamps; int samples; } formats[] = {
        {PIPE_FORMAT_B8G8R8A8_UNORM, "BGRA8", 1.6f / 255, true, 1}, {PIPE_FORMAT_B8G8R8A8_UNORM, "4x BGRA8", 1.6f / 255, true, 4}, {PIPE_FORMAT_R16G16B16A16_FLOAT, "RGBA16F", .003f, false, 1},
        {PIPE_FORMAT_R32G32B32A32_FLOAT, "RGBA32F", 1e-4f, false, 1}, {PIPE_FORMAT_R32G32B32A32_FLOAT, "4x RGBA32F", 1e-4f, false, 4}};
    ink = (px){{.8f, .3f, .5f, .6f}};
    for (unsigned k = 0; k < ARRAY_SIZE(formats); k++) {
        struct picture m = make(formats[k].format, formats[k].samples);
        clamps = formats[k].clamps;
        for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
            char name[100];
            static uint8_t raw[W * H * 16];
            equation = cases[i].e;
            for (int s = 0; s < formats[k].samples; s++) {
                for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                    const px v = {{(x * 5 + s * 40) % 256 / 255.f, y * 5 % 256 / 255.f, (x ^ y) * 3 % 256 / 255.f, (x + y * 2 + s * 50) % 256 / 255.f}};
                    util_format_pack_rgba(formats[k].format, raw + (y * W + x) * util_format_get_blocksize(formats[k].format), &v, 1);
                }
                picture_move(&m, raw, s, true), memcpy(under[s], values(&m, s), sizeof(under[s]));
            }
            const struct mali_fixed fixed = {.samples = 1, .format = {formats[k].format}, .blend = {equation}};
            const bool code_ = mali_blends_in_code(formats[k].format, mali_blend_equation(&fixed, 0));
            snprintf(name, sizeof(name), "%s: %s%s", formats[k].name, cases[i].name, code_ ? " (in the shader)" : "");
            struct shape s = {big, .25f, cases[i].shader ? cases[i].shader : "paint", ink, .blend = equation};
            memcpy(s.constant, constant, 16);
            if (run(name, (struct mali_pass){.samples = formats[k].samples, .targets = 1, .target = {to(&m, 1, true, back)}}, &s, 1)) look(name, &m, e_blended, formats[k].samples, formats[k].limit);
        }
    }
}

/* Alpha as coverage, and then replaced by 1, where the hardware blends and where the shader does */
static void alpha(void) {
    static const struct { const char *name; struct pan_blend_equation e; } ways[] = {
        {"no blending", {.color_mask = 15}},
        EQ("over", ADD, SRC_ALPHA, INV_SRC_ALPHA, ADD, SRC_ALPHA, INV_SRC_ALPHA, 15),
        EQ("max", MAX, ONE, ONE, MAX, ONE, ONE, 15),
        EQ("without alpha", ADD, SRC_ALPHA, INV_SRC_ALPHA, ADD, SRC_ALPHA, INV_SRC_ALPHA, 7)};
    static const struct { enum pipe_format format; const char *name; float limit; } formats[] = {
        {PIPE_FORMAT_B8G8R8A8_UNORM, "BGRA8", 1.6f / 255}, {PIPE_FORMAT_R32G32B32A32_FLOAT, "RGBA32F", 1e-4f}};
    for (int n = 1; n <= 4; n += 3) for (int k = 0; k < 2; k++) for (unsigned i = 0; i < ARRAY_SIZE(ways); i++) for (int opaque = 0; opaque < 2; opaque++) for (int cover = 0; cover < 2; cover++) {
        if (!opaque && !cover) continue;
        struct picture m = make(formats[k].format, n);
        char name[120];
        snprintf(name, sizeof(name), "%dx %s, %s: alpha%s%s", n, formats[k].name, ways[i].name, cover ? " to coverage" : "", opaque ? cover ? ", then to one" : " to one" : "");
        bool right = true;
        for (int a = 0; a <= 4 && right; a++) { /* in quarters, to compare with the number of samples */
            const px color = {{.8f, .3f, .5f, a / 4.f}};
            struct shape s = {big, .25f, "paint", color, .blend = ways[i].e, .coverage = cover, .opaque = opaque};
            if (!run(name, (struct mali_pass){.samples = n, .targets = 1, .target = {to(&m, 2, true, back)}}, &s, 1)) { right = false; break; }
            /* what a sample gets that is covered: blended by hand with its own alpha, or with 1 */
            clamps = k == 0, equation = ways[i].e, ink = color;
            if (!equation.blend_enable) equation.rgb_src_factor = equation.alpha_src_factor = PIPE_BLENDFACTOR_ONE, equation.rgb_dst_factor = equation.alpha_dst_factor = PIPE_BLENDFACTOR_ZERO;
            if (opaque) ink.c[3] = 1;
            for (int j = 0; j < n; j++) for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) under[j][y][x] = back;
            int in = 0, hit = 0, neither = 0;
            for (int j = 0; j < n; j++) {
                const px *v = values(&m, j);
                for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                    const px e = e_blended(x, y, j), g = v[y * W + x];
                    float on = 0, off = 0;
                    for (int c = 0; c < 4; c++) on = MAX2(on, fabsf(g.c[c] - e.c[c])), off = MAX2(off, fabsf(g.c[c] - back.c[c]));
                    if (!inside(big, x, y, j)) { neither += off > formats[k].limit; continue; }
                    in++, hit += on <= formats[k].limit, neither += on > formats[k].limit && off > formats[k].limit;
                }
            }
            /* alpha 0 in "over" leaves what was there, which looks like both */
            const bool same = !opaque && a == 0 && ways[i].e.rgb_src_factor == PIPE_BLENDFACTOR_SRC_ALPHA;
            const bool share = !cover ? hit == in : same ? true : n == 1 ? (a == 0 ? !hit : a == 4 ? hit == in : true) : abs(4 * hit - a * in) < in / 5;
            right = !neither && share;
            if (!right) printf("  WRONG  %s, alpha %.2f: %d of %d samples, %d with a wrong colour\n", name, a / 4.f, hit, in, neither), bad = 1;
            else if (n == 1 && cover && a == 2) printf("  info   %s, alpha 0.50: %d of %d pixels\n", name, hit, in);
        }
        if (right) printf("  ok     %s\n", name);
        fflush(stdout);
    }
}

/* ---- a pass with other targets than the pipeline is made for ---- */
static px e_clear_two(int x, int y, int s) { return two; }
static px e_same(int x, int y, int s) { return inside(big, x, y, s) ? one : back; }
static void other_targets(void) {
    struct picture m = make(PIPE_FORMAT_B8G8R8A8_UNORM, 1), n = make(PIPE_FORMAT_R16G16B16A16_FLOAT, 1);
    struct mali_source v = source(folder, "place"), f[2] = {source(folder, "two_targets"), source(folder, "paint")};
    for (int k = 0; k < 2; k++) { /* the pipeline has a second target and the pass none; the other way around */
        static struct mali_function code_of[2][2];
        const struct mali_fixed fixed = {.samples = 1, .format = {PIPE_FORMAT_B8G8R8A8_UNORM, k ? 0 : PIPE_FORMAT_R16G16B16A16_FLOAT}, .blend = {{.color_mask = 15}, {.color_mask = k ? 0 : 15}}};
        const char *const name = k ? "a target that the pipeline doesn't know" : "a target of the pipeline that isn't there";
        char err[1024] = "";
        struct mali_pipeline pipe;
        if (!mali_compile_pair(&v, &f[k], &fixed, 0, &code_of[k][0], &code_of[k][1], err, sizeof(err))) { wrong(name, err); return; }
        NEED(mali_pipeline_make(&pipe, &(struct mali_pipeline_info){.vertex = &code_of[k][0], .fragment = &code_of[k][1], .fixed = &fixed}, &code, &descriptors));
        if (pipe.written != (k ? 1 : 3)) wrong(name, "the pipeline doesn't write what it should");
        NEED(mali_pipeline_fit(&pipe, k ? 3 : 1, &descriptors));
        struct mali_pass p = {.width = W, .height = H, .targets = k ? 2 : 1, .target = {to(&m, 2, true, back), to(&n, 2, true, two)}};
        samples = 1, pass_start(&p);
        float at_[3][4];
        for (int i = 0; i < 3; i++) memcpy(at_[i], (float[4]){big[i][0] / W * 2 - 1, 1 - big[i][1] / H * 2, .5f, 1}, 16);
        uint32_t *vw = words_new(), *fw = words_new();
        set_buffer(vw, 0, copied(at_, sizeof(at_)).gpu), set_buffer(fw, 0, copied(&one, sizeof(one)).gpu);
        NEED(mali_draw(&chain, &pass, &(struct mali_draw){.pipeline = &pipe, .tables = &tables, .vertex_words = vw, .fragment_words = fw, .mode = MESA_PRIM_TRIANGLES, .count = 3, .instances = 1,
            .viewport = {0, 0, W, H, 0, 1}, .scissor = {0, 0, W, H}}));
        const char *fault = pass_run();
        if (!fault && pipe.written != 1) fault = "a target is written that only one of both has";
        if (!fault && k && pipe.kills) fault = "what is below may be left out, but the second target needs it";
        if (fault) { wrong(name, fault); continue; }
        if (dry) { printf("  dry    %s\n", name); continue; }
        look(name, &m, e_same, 1, .0045f);
        if (k) look("  it keeps its colour", &n, e_clear_two, 1, .0045f);
    }
}

/* ---- as many attributes as Metal has ---- */
static px tint_should;
static px e_tint(int x, int y, int s) { return inside(big, x, y, s) ? tint_should : back; }
static void all_attributes(void) {
    struct mali_source v = source(folder, "many_in"), f = source(folder, "tint");
    const struct mali_fixed fixed = {.samples = 1, .format = {PIPE_FORMAT_R32G32B32A32_FLOAT}, .blend = {{.color_mask = 15}}};
    static struct mali_function made[2];
    char err[1024] = "";
    if (!mali_compile_pair(&v, &f, &fixed, 0x7fffffff, &made[0], &made[1], err, sizeof(err))) { wrong("31 attributes", err); return; }
    for (int k = 0; k < 2; k++) { /* each from a buffer of its own; all from one */
        struct mali_pipeline_info info = {.vertex = &made[0], .fragment = &made[1], .fixed = &fixed, .attribute = {{PIPE_FORMAT_R32G32B32A32_FLOAT, 0, 0}}};
        struct mali_pipeline pipe;
        uint32_t *vw = words_new(), *fw = words_new(), size[31] = {0};
        float data[31][3][36] = {{{0}}};
        tint_should = (px){{0, 0, 0, 1}};
        for (int a = 0; a < 31; a++) {
            const int b = k ? 0 : a;
            info.layout[b].stride = sizeof(data[0][0]), size[b] = sizeof(data[0]);
            if (a) info.attribute[a] = (struct mali_attribute){PIPE_FORMAT_R32_FLOAT, (k ? 3 + a : a % 7) * 4, (uint8_t)b}, tint_should.c[(a - 1) / 10] += a * (a * 7 % 31 / 8.f);
            for (int i = 0; i < 3; i++) {
                if (a) data[b][i][info.attribute[a].offset / 4] = a * 7 % 31 / 8.f;
                else memcpy(data[0][i], (float[4]){big[i][0] / W * 2 - 1, 1 - big[i][1] / H * 2, .5f, 1}, 16);
            }
        }
        for (int b = 0; b < 31; b++) set_buffer(vw, b, size[b] ? copied(data[b], sizeof(data[b])).gpu : MALI_NULL_ADDRESS);
        NEED(mali_pipeline_make(&pipe, &info, &code, &descriptors));
        const char *const name = k ? "31 attributes from one buffer" : "31 attributes from 31 buffers";
        if (pipe.attributes != 31 || pipe.buffers != (k ? 1 : 31)) wrong(name, "the pipeline doesn't have them all");
        struct picture p = make(PIPE_FORMAT_R32G32B32A32_FLOAT, 1);
        samples = 1, pass_start(&(struct mali_pass){.width = W, .height = H, .targets = 1, .target = {to(&p, 2, true, back)}});
        NEED(mali_draw(&chain, &pass, &(struct mali_draw){.pipeline = &pipe, .tables = &tables, .vertex_words = vw, .fragment_words = fw, .vertex_size = size, .mode = MESA_PRIM_TRIANGLES, .count = 3, .instances = 1,
            .viewport = {0, 0, W, H, 0, 1}, .scissor = {0, 0, W, H}}));
        const char *fault = pass_run();
        if (fault) wrong(name, fault);
        else if (dry) printf("  dry    %s\n", name);
        else look(name, &p, e_tint, 1, 1e-3f);
    }
}

/* ---- may the GPU change the order of triangles? ---- */
/* The same draws with and without the bit that allows it: the same picture, and how long both take. Only this test can switch it */
static void reordering(void) {
    enum { N = 30000, TIMES = 5 };
    struct picture m = make(PIPE_FORMAT_B8G8R8A8_UNORM, 1), z = make(PIPE_FORMAT_Z32_FLOAT, 1);
    struct mali_pass p = {.width = W, .height = H, .samples = 1, .targets = 1, .target = {to(&m, 2, true, back)}, .depth = to(&z, 2, false, (px){{1}})};
    const struct shape shape = {big, .25f, "paint", one, &nearer};
    struct mali_pipeline *const pipe = pipeline("reordering", &p, &shape);
    if (!pipe) return;
    if (!pipe->reorders) { wrong("reordering", "this pipeline should allow it"); return; }
    float (*const v)[4] = malloc(N * sizeof(*v));
    uint32_t luck = 1;
    for (unsigned i = 0; i < N; i++) {
        static float x, y;
        float move[3];
        for (int k = 0; k < 3; k++) luck = luck * 1664525 + 1013904223, move[k] = (float)(luck >> 8) / (1 << 24);
        if (i % 3 == 0) x = move[0] * 2 - 1, y = move[1] * 2 - 1;
        v[i][0] = x + (move[0] - .5f) * (i % 3 ? .5f : 0), v[i][1] = y + (move[1] - .5f) * (i % 3 ? .5f : 0), v[i][2] = .1f + .8f * move[2], v[i][3] = 1;
    }
    const struct mali_ptr corners = copied(v, N * sizeof(*v));
    static uint8_t picture[2][W * H * 4];
    double ms[2] = {1e9, 1e9};
    bool bit[2];
    const char *fault = NULL;
    for (unsigned i = 0; i < 2 * TIMES && !fault; i++) {
        pipe->reorders = i % 2, pass_start(&p);
        for (unsigned c = 0; c < 4; c++) { /* four colours over one another: depth alone decides */
            uint32_t *vw = words_new(), *fw = words_new();
            const px color = {{c / 3.f, 1 - c / 3.f, .5f, 1}};
            set_buffer(vw, 0, corners.gpu), set_buffer(fw, 0, copied(&color, sizeof(color)).gpu);
            NEED(mali_draw(&chain, &pass, &(struct mali_draw){.pipeline = pipe, .tables = &tables, .vertex_words = vw, .fragment_words = fw, .mode = MESA_PRIM_TRIANGLES, .count = N / 4 / 3 * 3, .first = N / 4 * c,
                .instances = 1, .viewport = {0, 0, W, H, 0, 1}, .scissor = {0, 0, W, H}, .depth = &nearer}));
        }
        const struct mali_malloc_vertex_job_packed *const job = (const void *)chain.last;
        pan_section_unpack(job, MALLOC_VERTEX_JOB, DRAW, d);
        bit[i % 2] = d.flags_0.allow_primitive_reorder;
        const double from = now_ms();
        fault = pass_run(), ms[i % 2] = MIN2(ms[i % 2], now_ms() - from);
        if (!dry) picture_move(&m, picture[i % 2], 0, false);
    }
    if (!fault && (bit[0] || !bit[1])) fault = "the bit isn't as it should be";
    if (!fault && !dry && memcmp(picture[0], picture[1], sizeof(picture[0]))) fault = "another picture with the bit";
    if (fault) wrong("10,000 triangles in any order", fault);
    else printf("  %s 10,000 triangles: the same picture in order (%.2f ms) and in any order (%.2f ms)\n", dry ? "dry   " : "ok    ", ms[0], ms[1]);
    free(v);
}

static void counting(void) {
    for (int n = 1; n <= 4; n += 3) {
        struct picture m = make(PIPE_FORMAT_B8G8R8A8_UNORM, n), z = make(PIPE_FORMAT_Z32_FLOAT, n);
        const unsigned cores = gpu.core_range;
        const struct mali_ptr count = mali_take(&pool, 4 * 8 * cores, 64);
        NEED(count.gpu), memset(count.cpu, 0, 32 * cores);
#define AT(i) count.gpu + 8 * cores * (i)
        const struct shape shapes[] = {{big, .25f, "paint", one, &nearer, .counts = MALI_COUNT_SAMPLES, .counter = AT(0)}, {small, .5f, "paint", two, &nearer, .counts = MALI_COUNT_SAMPLES, .counter = AT(1)},
                                       {small, .4f, "paint", two, &nearer, .counts = MALI_COUNT_ANY, .counter = AT(2)}, {big, .9f, "paint", two, &nearer, .counts = MALI_COUNT_ANY, .counter = AT(3)}};
        if (!run("counting samples", (struct mali_pass){.samples = n, .targets = 1, .target = {to(&m, 2, true, back)}, .depth = to(&z, 2, false, (px){{1}})}, shapes, 4)) continue;
        uint64_t sum[4] = {0}, want[4] = {0};
        for (unsigned i = 0; i < 4 * cores; i++) sum[i / cores] += ((uint64_t *)count.cpu)[i];
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) for (int s = 0; s < n; s++) want[0] += inside(big, x, y, s), want[1] += !inside(big, x, y, s) && inside(small, x, y, s);
        const bool right = sum[0] == want[0] && sum[1] == want[1] && sum[2] && !sum[3];
        printf("  %s counting, %dx: %llu and %llu, should be %llu and %llu; any: %s, %s, should be yes, no\n", right ? "ok    " : "WRONG ", n, (unsigned long long)sum[0], (unsigned long long)sum[1],
               (unsigned long long)want[0], (unsigned long long)want[1], sum[2] ? "yes" : "no", sum[3] ? "yes" : "no"), bad |= !right;
    }
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    folder = argv[1];
    glsl_type_singleton_init_or_ref();
    int failed = 0;
    static void (*const tests_[])(void) = {four_samples, depth_and_stencil, inputs, attributes, blending, alpha, counting, other_targets, all_attributes, reordering};
    const char *only_ = getenv("ONLY"); /* linear or tiles */
    for (int t = 0; t < 2; t++) {
        if (only_ && (only_[0] == 't') != t) continue;
        printf("%s\n", t ? "in tiles" : "linear");
        for (unsigned i = 0; i < ARRAY_SIZE(tests_); i++) { /* each in a process of its own: after a fault the next one still starts clean */
            fflush(stdout);
            const pid_t pid = fork();
            if (!pid) alarm(60), tiled = t, screen_open(), tests_[i](), exit(bad);
            int status;
            waitpid(pid, &status, 0);
            if (WIFSIGNALED(status)) printf("  WRONG  died of signal %d\n", WTERMSIG(status));
            failed += status != 0;
        }
    }
    puts(failed ? "there are mistakes" : "all right");
    return failed != 0;
}
