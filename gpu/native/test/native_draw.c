/* SPDX-License-Identifier: MIT */
/* Rectangles with a texture, drawn by the native driver's jobs and checked pixel by pixel. The fragment function reads the texture and the sampler from
 * an argument buffer behind another one (shaders/picture.ll).
 *
 * native_draw FOLDER: where the functions are */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "kernel.h"
#include "mali_builtin.h"
#include "mali_recorder.h"
#include "native_on_cpu.h"

#include "compiler/glsl_types.h"
#include "compiler/shader_enums.h"
#include "genxml/gen_macros.h"
#include "pan_tiling.h"
#include "util/format/u_formats.h"

enum { W = 300, H = 170, TW = 64, TH = 48, TEXTURES = 256, SAMPLERS = 64 };
static struct mali_gpu gpu;
static unsigned plain = 0, code_flags = MEMORY_CODE, local_flags = MEMORY_GPU_ONLY, read_flags = MEMORY_READ;
static struct mali_pool pool = {cpu_block_of, &plain}, code = {cpu_block_of, &code_flags}, local = {cpu_block_of, &local_flags}, descriptors = {cpu_block_of, &read_flags};
static struct mali_frame_shaders frame = {PTHREAD_MUTEX_INITIALIZER, &code, &descriptors};
static struct mali_tables tables;
static struct mali_program arrange, fill, sum, copy, edge[MALI_EDGES];
static const struct mali_program *const edges[MALI_EDGES] = {&edge[0], &edge[1], &edge[2], &edge[3], &edge[4], &edge[5], &edge[6]};
static struct mali_pipeline picture;
static struct mali_heap heap;
static struct memory target_memory, texture_memory;
static uint32_t vertex_words[MALI_WORDS + 1], fragment_words[MALI_WORDS + 1], kernel_words[MALI_WORDS + 1];
static struct mali_texture target;
static struct mali_place target_place;
static uint8_t texels[TH][TW][4], want[H][W][4], got[H][W][4];
static bool dry;
static int bad;

#define DIE(...) do { printf("  WRONG  "), printf(__VA_ARGS__), putchar('\n'), exit(1); } while (0)
static void need(bool there, int line) { if (!there) DIE("no memory, line %d", line); }
#define NEED(x) need(x, __LINE__)

static void *file(const char *folder, const char *name, size_t *size) {
    char path[600];
    snprintf(path, sizeof(path), "%s/%s.air", folder, name);
    FILE *f = fopen(path, "rb");
    if (!f) DIE("no %s", path);
    fseek(f, 0, SEEK_END), *size = (size_t)ftell(f), rewind(f);
    void *p = malloc(*size);
    if (fread(p, 1, *size, f) != *size) DIE("%s", path);
    return fclose(f), p;
}
static struct mali_program builtin(nir_shader *nir) {
    struct mali_function *const f = calloc(1, sizeof(*f));
    struct mali_program p;
    char err[400];
    nir_shader *const kept = cpu_keep(nir);
    if (!mali_builtin_compile(nir, f, err, sizeof(err))) DIE("%s", err);
    NEED(mali_program_make(&p, f, &code, &descriptors));
    return cpu_add(&p, kept), p;
}
static void prepare(const char *folder, bool tiled) {
    static struct mali_function v, f, k;
    char err[512] = "";
    if (!gpu_open(&gpu)) DIE("no GPU");
    struct mali_source corner = {.name = "corner"}, picture_source = {.name = "picture"}, arrange_source = {.name = "arrange"};
    corner.air = file(folder, "corner", &corner.size), picture_source.air = file(folder, "picture", &picture_source.size), arrange_source.air = file(folder, "arrange", &arrange_source.size);
    const struct mali_fixed fixed = {.samples = 1, .format = {PIPE_FORMAT_R8G8B8A8_UNORM}, .blend = {{.color_mask = 15}}};
    if (!mali_compile_pair(&corner, &picture_source, &fixed, 0, &v, &f, err, sizeof(err))) DIE("corner and picture: %s", err);
    if (!mali_compile(&arrange_source, &(struct mali_air_cs_config){.local_size = {1, 1, 1}}, &k, err, sizeof(err))) DIE("arrange: %s", err);
    NEED(mali_program_make(&arrange, &k, &code, &descriptors));
    cpu_gpu = gpu, fill = builtin(mali_helper_draw(NULL)), sum = builtin(mali_helper_sum(NULL)), copy = builtin(mali_helper_copy(NULL));
    for (uint32_t i = 0; i < MALI_EDGES; i++) edge[i] = builtin(mali_helper_edges(&i));
    NEED(mali_pipeline_make(&picture, &(struct mali_pipeline_info){.vertex = &v, .fragment = &f, .fixed = &fixed}, &code, &descriptors));
    NEED(mali_tables_make(&tables, &descriptors, gpu_memory(32 * TEXTURES, MEMORY_READ).at, TEXTURES, gpu_memory(32 * SAMPLERS, MEMORY_READ).at, SAMPLERS));
    NEED((heap = gpu_heap(64 << 20)).gpu);

    struct mali_place level[16];
    target = (struct mali_texture){.format = PIPE_FORMAT_R8G8B8A8_UNORM, .dimension = MALI_TEXTURE_DIMENSION_2D, .tiled = tiled, .width = W, .height = H, .depth = 1, .layers = 1, .levels = 1, .samples = 1};
    NEED((target_memory = gpu_memory(mali_texture_layout(&target, level), 0)).at.gpu);
    target_place = level[0];

    struct mali_texture t = target;
    t.width = TW, t.height = TH;
    NEED((texture_memory = gpu_memory(mali_texture_layout(&t, level), 0)).at.gpu);
    for (unsigned y = 0; y < TH; y++) for (unsigned x = 0; x < TW; x++) memcpy(texels[y][x], (uint8_t[4]){x * 4 + 1, y * 5 + 2, (x * 7 + y * 13) & 255, 255 - x}, 4);
    if (tiled) pan_store_tiled_image(texture_memory.at.cpu, texels, 0, 0, TW, TH, level[0].row_bytes, TW * 4, t.format, PAN_INTERLEAVE_NONE);
    else for (unsigned y = 0; y < TH; y++) memcpy((uint8_t *)texture_memory.at.cpu + y * level[0].row_bytes, texels[y], TW * 4);
    /* args -> inner -> texture 77, sampler 9 (nearest) */
    const struct mali_ptr args = mali_take(&pool, 32, 16), inner = mali_take(&pool, 16, 16);
    NEED(args.gpu && inner.gpu);
    const uint64_t handles[2] = {mali_texture_describe(&tables, &descriptors, &t, texture_memory.at.gpu, 77), mali_sampler_describe(&tables, &(struct mali_sampler){.normalized = 1, .lod_max = 31}, 9)};
    NEED(handles[0] && handles[1]);
    static const float one[4] = {1, 1, 1, 1};
    memcpy(inner.cpu, handles, 16), memcpy(args.cpu, &inner.gpu, 8), memcpy((uint8_t *)args.cpu + 16, one, 16);
    memcpy(&fragment_words[MALI_WORD_BUFFER], &args.gpu, 8);
}

struct corner { float at[4], uv[2], pad[2]; };
/* a rectangle of the target with a part of the texture, in pixels and texels */
static void rectangle(struct corner v[4], int x, int y, int w, int h, float u, float t, float uw, float th) {
    for (int i = 0; i < 4; i++) {
        const int right = i & 1, low = i >> 1;
        v[i] = (struct corner){{(x + right * w) * 2.f / W - 1, 1 - (y + low * h) * 2.f / H, 0.5f, 1}, {(u + right * uw) / TW, (t + low * th) / TH}};
    }
}
static void expect(int x, int y, int w, int h, float u, float t, float uw, float th) { /* what it should be */
    for (int j = MAX2(y, 0); j < MIN2(y + h, H); j++) for (int i = MAX2(x, 0); i < MIN2(x + w, W); i++) {
        const int a = (int)floorf(u + (i - x + .5f) * uw / w), b = (int)floorf(t + (j - y + .5f) * th / h);
        memcpy(want[j][i], texels[CLAMP(b, 0, TH - 1)][CLAMP(a, 0, TW - 1)], 4);
    }
}

static struct mali_pass pass;
static struct mali_chain chain;
static void begin(void) {
    chain = (struct mali_chain){.gpu = &gpu, .pool = &pool, .descriptors = &descriptors, .local = &local, .frame = &frame};
    pass = (struct mali_pass){.width = W, .height = H, .targets = 1, .heap = heap,
                              .target = {{.texture = target, .pixels = target_memory.at.gpu, .clear = true, .store = true, .color = {51 / 255.f, 102 / 255.f, 153 / 255.f, 1}}}};
    NEED(mali_pass_begin(&chain, &pass));
    for (int i = 0; i < W * H; i++) memcpy(want[i / W][i % W], (uint8_t[4]){51, 102, 153, 255}, 4);
    memset(target_memory.at.cpu, 0xab, target_memory.size);
}
static void finish(const char *what, bool judged) {
    struct mali_work work;
    NEED(mali_pass_end(&chain, &pass, &work));
    const char *fault = gpu_run(&work, 5000);
    if (fault) { printf("  WRONG  %s: %s\n", what, fault), bad = 1; return; }
    if (dry) { printf("  dry    %s\n", what); return; }
    if (target.tiled) pan_load_tiled_image(got, target_memory.at.cpu, 0, 0, W, H, W * 4, target_place.row_bytes, target.format, PAN_INTERLEAVE_NONE);
    else for (int y = 0; y < H; y++) memcpy(got[y], (uint8_t *)target_memory.at.cpu + y * target_place.row_bytes, W * 4);
    int wrong = 0, first = 0;
    for (int i = 0; i < W * H; i++) if (memcmp(want[i / W][i % W], got[i / W][i % W], 4) && !wrong++) first = i;
    const uint8_t *g = got[first / W][first % W], *w = want[first / W][first % W];
    if (wrong) printf("  %-6s %s: %d of %d pixels, the first at %d,%d is %u %u %u %u and not %u %u %u %u\n", judged ? "WRONG" : "info", what, wrong, W * H, first % W, first / W, g[0], g[1], g[2], g[3], w[0], w[1], w[2], w[3]);
    else printf("  ok     %s: all %d pixels\n", what, W * H);
    if (judged) bad |= wrong != 0;
}
static struct mali_draw rectangles(const struct corner *v, unsigned n) { /* n rectangles as instances */
    const struct mali_ptr at = mali_take(&pool, 4 * n * sizeof(*v), 16);
    NEED(at.gpu);
    memcpy(at.cpu, v, 4 * n * sizeof(*v)), memcpy(&vertex_words[MALI_WORD_BUFFER], &at.gpu, 8);
    return (struct mali_draw){.pipeline = &picture, .tables = &tables, .vertex_words = vertex_words, .fragment_words = fragment_words,
                              .mode = MESA_PRIM_TRIANGLE_STRIP, .count = 4, .instances = n, .viewport = {0, 0, W, H, 0, 1}, .scissor = {0, 0, W, H}};
}

static struct mali_pool seen = {cpu_block_of, &plain}; /* in place of 'local': the CPU has to see the indices that helpers make */
static void all(void) {
    struct corner v[4 * 64];
    begin(), finish("only the clear", true);

    begin(), rectangle(v, 20, 30, TW, TH, 0, 0, TW, TH), expect(20, 30, TW, TH, 0, 0, TW, TH);
    struct mali_draw d = rectangles(v, 1);
    NEED(mali_draw(&chain, &pass, &d)), finish("a rectangle, texel by texel", true);

    begin(), rectangle(v, -40, -20, 4 * TW, 4 * TH, 0, 0, TW, TH), expect(-40, -20, 4 * TW, 4 * TH, 0, 0, TW, TH);
    d = rectangles(v, 1), NEED(mali_draw(&chain, &pass, &d)), finish("four times as large, over the edges", true);

    begin(), rectangle(v, 0, 0, W, H, 0, 0, TW, TH), expect(0, 0, W, H, 0, 0, TW, TH);
    for (int i = 0; i < W * H; i++) if (i % W < 33 || i % W >= 33 + 101 || i / W < 17 || i / W >= 17 + 59) memcpy(want[i / W][i % W], (uint8_t[4]){51, 102, 153, 255}, 4);
    d = rectangles(v, 1), memcpy(d.scissor, (uint32_t[4]){33, 17, 101, 59}, 16), NEED(mali_draw(&chain, &pass, &d)), finish("cut by the scissor", true);

    begin();
    for (int i = 0; i < 64; i++) rectangle(v + 4 * i, i * 3, i * 2, TW, TH, 0, 0, TW, TH), expect(i * 3, i * 2, TW, TH, 0, 0, TW, TH);
    d = rectangles(v, 64), NEED(mali_draw(&chain, &pass, &d)), finish("64 instances, one over the other", true);

    begin(), rectangle(v, 0, 0, 9, 9, 0, 0, TW, TH), rectangle(v + 4, 50, 60, TW, TH, 0, 0, TW, TH), expect(50, 60, TW, TH, 0, 0, TW, TH);
    const struct mali_ptr index = mali_take(&pool, 12, 4);
    NEED(index.gpu), memcpy(index.cpu, (uint16_t[6]){2, 3, 4, 4, 3, 5}, 12); /* + 2 */
    d = rectangles(v, 2), d.instances = 1, d.mode = MESA_PRIM_TRIANGLES, d.index = MALI_INDEX_16, d.indices = index.gpu, d.count = 6, d.first = 2;
    NEED(mali_draw(&chain, &pass, &d)), finish("with indices and a first vertex", true);

    for (unsigned indirectly = 0; indirectly < 2; indirectly++) { /* in Metal the first vertex can be less than 0 */
        begin(), rectangle(v, 50, 60, TW, TH, 0, 0, TW, TH), expect(50, 60, TW, TH, 0, 0, TW, TH);
        const struct mali_ptr up = mali_take(&pool, 12, 4), words = mali_take(&pool, 20, 4);
        NEED(up.gpu && words.gpu), memcpy(up.cpu, (uint16_t[6]){5, 6, 7, 7, 6, 8}, 12), memcpy(words.cpu, (uint32_t[5]){6, 1, 0, (uint32_t)-5, 0}, 20);
        d = rectangles(v, 1), d.mode = MESA_PRIM_TRIANGLES, d.index = MALI_INDEX_16, d.indices = up.gpu, d.count = 6, d.first = (uint32_t)-5;
        struct mali_recorder r = {.chain = chain, .number = 1, .number_end = MALI_NUMBERS + 1};
        r.chain.local = &seen;
        if (indirectly) d.indirect = words.gpu, d.helper = &fill, d.count = d.first = 0;
        NEED(mali_record_draw(&r, &pass, &d)), chain = r.chain;
        finish(indirectly ? "indirect, with a first vertex of -5" : "with a first vertex of -5", true);
        uint64_t job = 0;
        cpu_draws(chain.first, &job, 1);
        const char *fault = dry ? cpu_run(chain.first, NULL) : NULL;
        const uint32_t *const h = cpu_at(job, 384);
        if (dry && (fault || !h || h[9] != (uint32_t)-5)) printf("  WRONG  the first vertex is %d and not -5%s%s\n", h ? (int)h[9] : 0, fault ? ": " : "", fault ? fault : ""), bad = 1;
    }

    begin(); /* one rectangle as the CPU makes it, and three when the kernel has been there. How many vertices it has also stands in the program's words: this kernel leaves that alone */
    for (int i = 0; i < 3; i++) rectangle(v + 4 * i, 10 + i * 90, 40 + i * 20, TW, TH, 0, 0, TW, TH), expect(10 + i * 90, 40 + i * 20, TW, TH, 0, 0, TW, TH);
    const struct mali_ptr args = mali_take(&pool, 16, 8);
    NEED(args.gpu), memcpy(args.cpu, (uint32_t[2]){4, 3}, 8), memcpy(&kernel_words[MALI_WORD_BUFFER], &args.gpu, 8);
    const uint32_t one[3] = {1, 1, 1};
    mali_words_grid(kernel_words, one, one, NULL);
    NEED(mali_dispatch(&chain, &(struct mali_dispatch){.program = &arrange, .tables = &tables, .words = kernel_words, .groups = {1, 1, 1}, .number = 1, .fills_next = true}) == MALI_ADDED);
    const uint32_t *const header = chain.last;
    d = rectangles(v, 3), d.instances = 1, d.after[0] = 1;
    NEED(mali_draw(&chain, &pass, &d)), memcpy((uint8_t *)args.cpu + 8, header + 6, 8); /* the next job's address */
    finish("a kernel fills in a draw that waits for it", true);

    begin(), rectangle(v, 0, 0, 9, 9, 0, 0, TW, TH), rectangle(v + 4, 50, 60, TW, TH, 0, 0, TW, TH), rectangle(v + 8, 150, 90, TW, TH, 0, 0, TW, TH);
    expect(150, 90, TW, TH, 0, 0, TW, TH); /* vertices 4 to 7 of instance 1 */
    d = rectangles(v, 3), d.first = 4, d.instances = 1, d.first_instance = 1;
    NEED(mali_draw(&chain, &pass, &d)), finish("with a first vertex and a first instance, no indices", true);

    for (int wait = 1; wait >= 0; wait--) { /* is the order of the draws kept if they do not wait for each other? */
        begin();
        for (int i = 0; i < 64; i++) {
            const int x = i * 37 % 200, y = i * 23 % 110;
            rectangle(v, x, y, TW, TH, 0, 0, TW, TH), expect(x, y, TW, TH, 0, 0, TW, TH), d = rectangles(v, 1), d.number = i + 1, d.after[0] = wait ? i : 0;
            NEED(mali_draw(&chain, &pass, &d) == MALI_ADDED);
        }
        finish(wait ? "64 draws, each waits for the one before" : "64 draws that do not wait", wait);
    }
}

/* ---- draws as Metal has them ---- */

static uint32_t luck = 1;
static uint32_t any(uint32_t below) { return luck = luck * 1664525 + 1013904223, (uint32_t)((uint64_t)luck * below >> 32); }
static struct mali_recorder rec;
static void record_begin(void) { begin(), rec = (struct mali_recorder){.chain = chain, .number = 1, .number_end = MALI_NUMBERS + 1}, rec.chain.local = &seen; }
/* What is in 'chain' into 'to'. NULL or the fault */
static const char *paint(uint8_t (*to)[W][4]) {
    struct mali_work work;
    NEED(mali_pass_end(&chain, &pass, &work));
    const char *const fault = gpu_run(&work, 10000);
    if (fault || dry) return fault;
    if (target.tiled) pan_load_tiled_image(to, target_memory.at.cpu, 0, 0, W, H, W * 4, target_place.row_bytes, target.format, PAN_INTERLEAVE_NONE);
    else for (int y = 0; y < H; y++) memcpy(to[y], (uint8_t *)target_memory.at.cpu + y * target_place.row_bytes, W * 4);
    return NULL;
}
static struct { uint64_t job; uint32_t count; } turn[4096]; /* what each draw was when its turn came */
static unsigned turns;
static void take_turn(uint32_t type, uint64_t job, void *cpu) { if (turns < ARRAY_SIZE(turn)) turn[turns].job = job, turn[turns++].count = ((uint32_t *)cpu)[11]; }
/* 'made' through the recorder has to be the same as 'plain' without it: on the phone by the picture, here by the jobs after the helpers have run */
static void same(const char *what, const struct mali_draw *made, const struct mali_draw *plain_, unsigned n) {
    static uint64_t a[4096], b[4096];
    static uint8_t right[H][W][4]; /* 'want' is for begin() */
    begin();
    for (unsigned i = 0; i < n; i++) NEED(mali_draw(&chain, &pass, &plain_[i]));
    const unsigned others = cpu_draws(chain.first, b, ARRAY_SIZE(b));
    const char *fault = paint(right);
    record_begin();
    for (unsigned i = 0; i < n; i++) NEED(mali_record_draw(&rec, &pass, &made[i]));
    const unsigned draws = cpu_draws(rec.chain.first, a, ARRAY_SIZE(a));
    unsigned helpers = 0;
    bool early = false, before = false; /* does the job before keep the GPU from reading this one? */
    for (uint64_t at = rec.chain.first; at;) { pan_unpack((const struct mali_job_header_packed *)cpu_at(at, 32), JOB_HEADER, h); helpers += h.type == MALI_JOB_TYPE_COMPUTE;
        if (h.type == MALI_JOB_TYPE_MALLOC_VERTEX && !((const uint32_t *)cpu_at(at, 384))[11]) early |= !before;
        before = h.suppress_prefetch, at = h.next; }
    chain = rec.chain;
    if (!fault && early) fault = "an indirect draw could be read before its helper has written it";
    if (!fault) fault = paint(got);
    char text[300] = "";
    const bool differs = !fault && !dry && memcmp(right, got, sizeof(right)); /* then say whether the jobs that the GPU has filled in are right */
    if (differs || (!fault && dry && !(turns = 0, fault = cpu_run(chain.first, take_turn)))) {
        unsigned k = 0;
        for (unsigned i = 0; i < draws && !fault; i++) {
            const uint32_t *const h = cpu_at(a[i], 384);
            if ((h[4] >> 1 & 127) == MALI_JOB_TYPE_NULL) continue;
            if (k == others) { fault = "more draws than there should be"; break; }
            /* lines of which none is left are as good as no draw */
            const char *const why = cpu_differ(a[i], b[k++], made[0].pipeline);
            if (why) snprintf(text, sizeof(text), "draw %u: %s", i, why), fault = text;
            for (unsigned t = 0; t < turns; t++) if (turn[t].job == a[i] && turn[t].count != h[11]) fault = "a draw came before its helper";
        }
        if (!fault && k != others) fault = "fewer draws than there should be";
    }
    if (differs && !fault) fault = "another picture, and the jobs are right";
    else if (differs && fault != text) snprintf(text, sizeof(text), "another picture: %s", fault), fault = text;
    printf("  %-6s %s, %u helpers%s%s\n", fault ? "WRONG" : dry ? "cpu" : "ok", what, helpers, fault ? ": " : "", fault ? fault : ""), fflush(stdout);
    bad |= fault != NULL;
}
static void indirect(void) {
    enum { N = 1000 };
    static struct corner v[4 * 64];
    static struct mali_draw a[N], b[N];
    for (int i = 0; i < 64; i++) rectangle(v + 4 * i, (int)any(W) - 10, (int)any(H) - 10, 5 + (int)any(40), 5 + (int)any(40), 0, 0, TW, TH);
    const struct mali_draw d = rectangles(v, 64);
    const struct mali_ptr args = mali_take(&pool, N * 20, 4), index = mali_take(&pool, 3 * 4096 * 4, 4);
    NEED(args.gpu && index.gpu);
    for (unsigned kind = 0; kind < 3; kind++) { /* without indices, with 16 and 32 bits */
        for (unsigned i = 0; i < 4096; i++) { /* the numbers are those of vertices 0 to 3, and of 7 less for a first vertex of 7 */
            const uint32_t k = (uint32_t[6]){0, 1, 2, 2, 1, 3}[i % 6];
            if (kind == 1) ((uint16_t *)index.cpu)[i] = (uint16_t)k;
            else if (kind) ((uint32_t *)index.cpu)[i] = k;
        }
        for (unsigned i = 0; i < N; i++) {
            uint32_t *const w = (uint32_t *)args.cpu + 5 * i;
            const uint32_t count = kind ? 6 * any(3) : any(8) ? 4 : 0, instances = any(6), first = i % 3 ? any(20) * 4 : 0, first_instance = i % 5 ? any(20) : 0, start = kind ? 6 * any(600) : 0;
            a[i] = b[i] = d;
            b[i].count = count, b[i].instances = instances, b[i].first = first, b[i].first_instance = first_instance;
            if (kind) {
                b[i].mode = MESA_PRIM_TRIANGLES, b[i].index = (enum mali_index)kind, b[i].indices = index.gpu + start * 2 * kind;
                memcpy(w, (uint32_t[5]){count, instances, start, first, first_instance}, 20);
            } else memcpy(w, (uint32_t[5]){count, instances, first, first_instance, 0xdddddddd}, 20);
            if (i % 7 == 3) { a[i] = b[i]; continue; } /* some that aren't indirect, in between */
            a[i] = d, a[i].mode = b[i].mode, a[i].index = b[i].index, a[i].indices = kind ? index.gpu : 0;
            a[i].count = a[i].instances = a[i].first = a[i].first_instance = 0xdead, a[i].indirect = args.gpu + 20 * i, a[i].helper = &fill;
        }
        same((const char *[]){"1000 indirect draws, no indices", "1000 indirect draws, 16-bit indices", "1000 indirect draws, 32-bit indices"}[kind], a, b, N);
    }
    a[0] = b[0] = d, a[0].helper = &fill, a[0].indirect = args.gpu; /* first instance 3 and first vertex 7 */
    a[0].mode = b[0].mode = MESA_PRIM_TRIANGLES, a[0].index = b[0].index = MALI_INDEX_32, a[0].indices = index.gpu;
    memcpy(args.cpu, (uint32_t[5]){12, 2, 6, 7, 3}, 20);
    b[0].count = 12, b[0].instances = 2, b[0].indices = index.gpu + 24, b[0].first = 7, b[0].first_instance = 3;
    same("first instance 3 with base vertex 7", a, b, 1);
}

/* The edges of triangles, one after the other, as they come out of a list with restarts. 'from' NULL: 0, 1, 2... */
static uint32_t edges_of(const uint32_t *from, uint32_t count, bool strip, uint32_t *to) {
    uint32_t n = 0, run = 0, x = 0, y = 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t v = from ? from[i] : i;
        if (v == ~0u) { run = 0; continue; }
        if (++run >= 3) memcpy(to + n, (uint32_t[6]){x, y, y, v, v, x}, 24), n += 6, run = strip ? 2 : 0;
        x = y, y = v;
    }
    return n;
}
static void wires(void) {
    enum { N = 1000 };
    static struct corner v[4 * 64];
    for (int i = 0; i < 64; i++) rectangle(v + 4 * i, (int)any(W) - 10, (int)any(H) - 10, 5 + (int)any(60), 5 + (int)any(60), 0, 0, TW, TH);
    struct mali_draw d = rectangles(v, 64);
    d.instances = 1, d.edges = edges;
    for (unsigned indirectly = 0; indirectly < 2; indirectly++) for (unsigned strip = 0; strip < 2; strip++) for (unsigned index = 0; index < 3; index++) {
        static struct mali_draw a[40], b[40];
        for (unsigned i = 0; i < 40; i++) {
            static const uint32_t COUNT[] = {3, 4, 5, 6, 47, 48, 49, 50, 96, 97, 144, 200};
            uint32_t raw[256], count = i < ARRAY_SIZE(COUNT) ? COUNT[i] : 3 + any(240), start = indirectly && index ? any(8) : 0, much = (uint32_t[3]){0, 9, 2}[i % 3];
            const struct mali_ptr from = mali_take(&pool, 1024, 4), lines = mali_take(&pool, 256 * 24, 4), args = mali_take(&pool, 20, 4);
            NEED(from.gpu && lines.gpu && args.gpu);
            for (unsigned k = 0; k < 256; k++) {
                raw[k] = much && !any(much * 4) ? ~0u : any(240);
                if (index == 1) ((uint16_t *)from.cpu)[k] = (uint16_t)raw[k];
                if (index == 2) ((uint32_t *)from.cpu)[k] = raw[k];
            }
            const bool over = indirectly && index && i % 10 == 9; /* asks for more indices than the buffer has */
            a[i] = b[i] = d, a[i].mode = strip ? MESA_PRIM_TRIANGLE_STRIP : MESA_PRIM_TRIANGLES, a[i].index = (enum mali_index)index, a[i].indices = index ? from.gpu : 0;
            a[i].lines = true, a[i].count = count, a[i].first = any(8), a[i].first_instance = any(2), a[i].most = start + count;
            b[i].mode = MESA_PRIM_LINES, b[i].index = MALI_INDEX_32, b[i].indices = lines.gpu, b[i].first = a[i].first, b[i].first_instance = a[i].first_instance;
            b[i].count = edges_of(index ? raw + start : NULL, count, strip, lines.cpu);
            if (indirectly) {
                a[i].indirect = args.gpu, a[i].helper = &fill, a[i].count = a[i].first = a[i].first_instance = a[i].instances = 0xdead;
                if (index) memcpy(args.cpu, (uint32_t[5]){over ? count + 1000 : count, 1, start, b[i].first, b[i].first_instance}, 20);
                else memcpy(args.cpu, (uint32_t[4]){count, 1, b[i].first, b[i].first_instance}, 16);
            } else if (!b[i].count) b[i].indices = a[i].indices = from.gpu, memset(from.cpu, 0, 1024), b[i].count = edges_of((const uint32_t[256]){0}, count, strip, lines.cpu), b[i].indices = lines.gpu;
        }
        char what[100];
        snprintf(what, sizeof(what), "40 %s%s as lines%s", indirectly ? "indirect " : "", strip ? "strips" : "lists", (const char *[]){"", ", 16-bit indices", ", 32-bit indices"}[index]);
        same(what, a, b, 40);
    }
}

/* Draws whose vertex functions write memory: a barrier keeps them apart. The functions here only say that they write */
static unsigned seen_first;
static bool mixed;
static void in_turn(uint32_t type, uint64_t job, void *cpu) { const uint32_t first = ((uint32_t *)cpu)[9]; mixed |= first < seen_first, seen_first = first; }
static void writers(void) {
    struct corner v[4];
    rectangle(v, 10, 10, 50, 50, 0, 0, TW, TH);
    struct mali_draw d = rectangles(v, 1);
    struct mali_function f = *picture.vertex.function;
    struct mali_pipeline own = picture;
    f.info.writes_global = true, own.vertex.function = &f, d.pipeline = &own;
    for (unsigned hidden = 0; hidden < 2; hidden++) { /* with rasterization off they still run */
        record_begin(), seen_first = 0, mixed = false, d.discard = hidden;
        for (unsigned round = 0; round < 6; round++) {
            for (unsigned i = 0; i < 5; i++) d.first = round, NEED(mali_record_draw(&rec, &pass, &d));
            mali_recorder_barrier(&rec);
        }
        uint64_t all[64];
        const unsigned n = cpu_draws(rec.chain.first, all, 64);
        chain = rec.chain;
        const bool drawn = pass.drawn;
        const char *fault = paint(got);
        if (!fault && dry) fault = cpu_run(chain.first, in_turn);
        if (!fault && mixed) fault = "a draw came before a barrier that it is behind";
        if (!fault && (n != 30 || !drawn)) fault = "not as many draws as there should be";
        if (!fault && !dry && !memcmp(want, got, sizeof(want)) != hidden) fault = hidden ? "something was drawn" : "nothing was drawn";
        printf("  %-6s 6 times 5 draws that write, barriers between%s%s%s\n", fault ? "WRONG" : dry ? "cpu" : "ok", hidden ? ", not rasterized" : "", fault ? ": " : "", fault ? fault : ""), bad |= fault != NULL;
    }
}

/* A vertex function that writes, and indices: it has to find exactly the draw's vertices in the table. Here the CPU does what the function does */
static int by_number(const void *a, const void *b) { const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return (x > y) - (x < y); }
static uint32_t places; /* looked at, the most for one vertex */
static bool has(const uint32_t *system, uint32_t index) {
    uint64_t at;
    memcpy(&at, system, 8);
    const uint32_t shift = system[2], *const table = cpu_memory(at, UINT64_C(4) << (32 - shift), false);
    for (uint32_t n = 1, k = index * MALI_DRAWN_FACTOR >> shift; ; n++, k = (k + 1) & ~0u >> shift) {
        if (n > places) places = n;
        if (table[k] == index + 1 || !table[k]) return table[k];
    }
}
static void known_vertices(void) {
    enum { N = 4096 };
    struct corner v[4];
    rectangle(v, 10, 10, 50, 50, 0, 0, TW, TH);
    struct mali_draw d = rectangles(v, 1);
    struct mali_function f = *picture.vertex.function;
    struct mali_pipeline own = picture;
    f.info.writes_global = true, own.vertex.function = &f, d.pipeline = &own, d.edges = edges, d.helper = &fill;
    unsigned wrong = 0, looked = 0;
    const char *fault = NULL;
    places = 0;
    memcpy(&vertex_words[MALI_WORD_BUFFER], &(uint64_t){MALI_NULL_ADDRESS}, 8); /* most of these vertices don't exist */
    for (unsigned k = 0; k < 96 && !fault; k++) {
        static uint32_t raw[N], sorted[N];
        const unsigned bits16 = k & 1, indirectly = k >> 1 & 1, lines = k >> 2 & 1, kind = k >> 3 & 3;
        const uint32_t count = k < 8 ? 3 + k : 3 + any(N - 11), start = indirectly ? any(8) : 0;
        const struct mali_ptr from = mali_take(&pool, 4 * N, 4), args = mali_take(&pool, 20, 4);
        NEED(from.gpu && args.gpu);
        for (unsigned i = 0; i < N; i++) {
            raw[i] = kind == 0 ? i : kind == 1 ? any(60000) : kind == 2 ? 4096 * any(15) + any(3) : bits16 ? any(65535) : any(~0u); /* in turn, here and there, with equal low bits, anything */
            if (!any(50)) raw[i] = ~0u;
            if (bits16) ((uint16_t *)from.cpu)[i] = (uint16_t)raw[i]; else ((uint32_t *)from.cpu)[i] = raw[i];
        }
        d.index = bits16 ? MALI_INDEX_16 : MALI_INDEX_32, d.indices = from.gpu, d.count = count, d.most = start + count, d.mode = MESA_PRIM_TRIANGLES, d.lines = lines, d.first = 7, d.instances = 1;
        d.indirect = indirectly ? args.gpu : 0;
        if (indirectly) memcpy(args.cpu, (uint32_t[5]){k % 5 ? count : count + 1000, 1, start, 7, 0}, 20), d.count = 0xdead;
        record_begin();
        NEED(mali_record_draw(&rec, &pass, &d));
        chain = rec.chain;
        fault = paint(got);
        if (!fault && dry) fault = cpu_run(chain.first, NULL);
        if (fault) break;
        const uint32_t *const system = d.vertex_words + MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_DRAWN;
        if (!system[3]) { fault = "no table"; break; }
        memcpy(sorted, raw + start, 4 * count), qsort(sorted, count, 4, by_number);
        for (unsigned i = 0; i < count; i++) { /* each of them is there, and those next to it only if they are, too */
            if (sorted[i] == ~0u) continue;
            for (uint32_t k = 0; k < 4; k++, looked++) {
                const uint32_t near = (sorted[i] & ~3u) + k;
                if (near != ~0u) wrong += has(system, near) != (bsearch(&near, sorted, count, 4, by_number) != NULL);
            }
        }
    }
    if (wrong) fault = "some are taken for what they aren't";
    printf("  %-6s 96 draws with indices know their vertices: %u asked for, %u wrong, up to %u places looked at%s%s\n", fault ? "WRONG" : dry ? "cpu" : "ok", looked, wrong, places, fault ? ": " : "", fault ? fault : ""), bad |= fault != NULL;
}

static void many(void) {
    static const unsigned DRAWS[] = {1000, 65536, 200000}; /* in this order, up to the first that fails: how long one chain can be */
    struct corner v[4];
    struct timespec from, to;
    rectangle(v, 10, 10, 50, 50, 0, 0, TW, TH);
    const struct mali_draw d = rectangles(v, 1);
    char what[100];
    const int already = bad;
    for (unsigned k = bad = 0; k < ARRAY_SIZE(DRAWS) && !bad; k++) {
        record_begin();
        clock_gettime(CLOCK_MONOTONIC, &from);
        for (unsigned i = 0; i < DRAWS[k]; i++) NEED(mali_record_draw(&rec, &pass, &d));
        clock_gettime(CLOCK_MONOTONIC, &to);
        chain = rec.chain, expect(10, 10, 50, 50, 0, 0, TW, TH);
        snprintf(what, sizeof(what), "%u draws in one chain, %.0f ns to record one", DRAWS[k], ((double)(to.tv_sec - from.tv_sec) * 1e9 + (double)(to.tv_nsec - from.tv_nsec)) / DRAWS[k]);
        finish(what, true);
    }
    bad |= already;
    record_begin(), rec.chain.jobs = MALI_CHAIN_JOBS - 1;
    const bool last = mali_record_draw(&rec, &pass, &d), none = !mali_record_draw(&rec, &pass, &d) && rec.full && !rec.failed;
    printf("  %-6s the recorder says when a chain is long enough\n", last && none ? "ok" : "WRONG"), bad |= !last || !none;

    const struct mali_ptr args = mali_take(&pool, 16, 4); /* more indirect ones than there are numbers: they don't need any of their own */
    NEED(args.gpu), memcpy(args.cpu, (uint32_t[4]){4, 1, 0, 0}, 16);
    struct mali_draw a = d;
    a.indirect = args.gpu, a.helper = &fill;
    record_begin();
    for (unsigned i = 0; i < 70000; i++) NEED(mali_record_draw(&rec, &pass, &a));
    chain = rec.chain, expect(10, 10, 50, 50, 0, 0, TW, TH);
    snprintf(what, sizeof(what), "70000 indirect draws in one chain, %u numbers", rec.number - 1), finish(what, true);

    struct mali_draw large = d; /* the tiler's memory might not do: the recorder says so, but never to the first draw of a part */
    large.count = 3 << 20, large.mode = MESA_PRIM_TRIANGLES;
    record_begin();
    const bool first = mali_record_draw(&rec, &pass, &large), second = mali_record_draw(&rec, &pass, &large);
    if (!first || second || !rec.full || rec.failed) bad = 1;
    printf("  %-6s a second draw that needs %llu of %llu MB for the tiler\n", first && !second && rec.full ? "ok" : "WRONG", (unsigned long long)mali_draw_estimate(&large) >> 20, (unsigned long long)heap.size >> 20);
}

/* A compute job of the driver's own, which the CPU runs, too, if there is no GPU */
static const char *by_itself(const struct mali_program *p, const void *list, uint32_t bytes, uint32_t n) {
    struct mali_chain c = {.gpu = &gpu, .pool = &pool, .descriptors = &descriptors, .local = &local};
    const struct mali_ptr at = mali_take(&pool, bytes, 16);
    uint32_t words[MALI_WORDS + 1] = {0};
    NEED(at.gpu), memcpy(at.cpu, list, bytes), memcpy(&words[MALI_WORD_BUFFER], &at.gpu, 8);
    const uint32_t one[3] = {1, 1, 1}, groups[3] = {n, 1, 1};
    mali_words_grid(words, groups, one, NULL);
    NEED(mali_dispatch(&c, &(struct mali_dispatch){.program = p, .tables = &tables, .words = words, .groups = {n, 1, 1}}) == MALI_ADDED);
    const char *const fault = gpu_run(&(struct mali_work){.first = c.first}, 5000);
    return fault || !dry ? fault : cpu_run(c.first, NULL);
}
/* The same draws in one, two and five parts. Each part begins the tiler anew, or, as for a pass of several encoders, all have been drawn to the same place before the
 * first one runs, and a compute job puts the tiler's beginning back there. The samples of all parts are added up */
static void parts(void) {
    static struct corner v[4 * 40];
    static uint8_t one[H][W][4];
    enum { PARTS = 5, BEFORE = 1000 };
    const unsigned cores = gpu.core_range;
    uint64_t pixels = 0;
    for (int i = 0; i < 40; i++) {
        const int x = (int)any(W) - 20, y = (int)any(H) - 20, w = 10 + (int)any(90), h = 10 + (int)any(90);
        rectangle(v + 4 * i, x, y, w, h, 0, 0, TW, TH), pixels += (uint64_t)(MIN2(x + w, W) - MAX2(x, 0)) * (uint64_t)(MIN2(y + h, H) - MAX2(y, 0));
    }
    struct mali_draw d = rectangles(v, 40);
    d.instances = 1, d.counts = MALI_COUNT_SAMPLES;
    for (unsigned same_place = 0; same_place < 2; same_place++) for (unsigned n = 1; n <= PARTS; n += n == 1 ? 1 : 3) {
        const char *fault = NULL;
        struct mali_chain all_[PARTS];
        struct mali_pass of[PARTS];
        struct mali_sum sums[PARTS + 2];
        const struct mali_ptr count = mali_take(&pool, PARTS * cores * 8, 64), total = mali_take(&pool, 24, 8), start = mali_take(&descriptors, MALI_TILER_BYTES, 64);
        NEED(count.gpu && total.gpu && start.gpu), memset(count.cpu, 0, PARTS * cores * 8), memcpy(total.cpu, (uint64_t[3]){77, BEFORE, 77}, 24);
        begin(), memcpy(start.cpu, pass.begun.cpu, MALI_TILER_BYTES);
        const struct mali_chain empty = chain;
        for (unsigned p = 0; p < n; p++) {
            sums[p] = (struct mali_sum){count.gpu + 8 * cores * p, total.gpu, cores, p ? 0 : n, 0};
            all_[p] = empty, of[p] = pass;
            if (!same_place) continue;
            for (unsigned i = 40 * p / n; i < 40 * (p + 1) / n; i++) d.first_instance = i, d.counter = sums[p].from, NEED(mali_draw(&all_[p], &of[p], &d));
        }
        for (unsigned p = 0; p < n && !fault; p++) {
            if (!same_place) for (unsigned i = 40 * p / n; i < 40 * (p + 1) / n; i++) d.first_instance = i, d.counter = sums[p].from, NEED(mali_draw(&all_[p], &of[p], &d));
            chain = all_[p], pass.drawn = true;
            if (!same_place) pass = of[p];
            if (p + 1 == n) break;
            struct mali_work work;
            NEED(mali_pass_cut(&chain, &pass, &work)), fault = gpu_run(&work, 5000);
            if (pass.target[0].clear || !pass.target[0].load) fault = "the next part does not load";
            if (!same_place) { all_[p + 1] = empty, NEED(mali_pass_begin(&all_[p + 1], &pass)), of[p + 1] = pass; continue; }
            if (dry) memset(pass.begun.cpu, 0xee, MALI_TILER_BYTES); /* as if the tiler had been there */
            if (!fault) fault = by_itself(&copy, &(struct mali_copy){start.gpu, pass.begun.gpu}, sizeof(struct mali_copy), MALI_TILER_BYTES / 16);
            if (!fault && memcmp(pass.begun.cpu, start.cpu, MALI_TILER_BYTES)) fault = "the tiler's beginning has not been put back";
        }
        if (!fault) fault = paint(got);
        if (n == 1 && !same_place) memcpy(one, got, sizeof(one));
        if (!fault && !dry && memcmp(one, got, sizeof(one))) fault = "another picture than in one part";
        uint64_t should = pixels;
        if (dry) { should = 0; for (unsigned i = 0; i < n * cores; i++) should += ((uint64_t *)count.cpu)[i] = (uint64_t)(i + 1) << (i % 3 * 16); }
        sums[n] = sums[0], sums[n].add = 1, sums[n].to = total.gpu + 8; /* and once more, to what is there; the first place gets the samples of the first part alone */
        sums[n].count = 1;
        if (!fault) fault = by_itself(&sum, sums, (n + 1) * sizeof(*sums), n + 1);
        uint64_t first = BEFORE;
        for (unsigned i = 0; i < cores; i++) first += ((uint64_t *)count.cpu)[i];
        const uint64_t *const t = total.cpu;
        char text[200] = "";
        if (!fault && (t[0] != should || t[1] != first || t[2] != 77)) snprintf(text, sizeof(text), "%llu samples and not %llu, or %llu and not %llu", (unsigned long long)t[0], (unsigned long long)should, (unsigned long long)t[1], (unsigned long long)first), fault = text;
        printf("  %-6s 40 draws in %u part%s%s, samples counted%s%s\n", fault ? "WRONG" : dry ? "cpu" : "ok", n, n > 1 ? "s" : "", same_place ? ", all drawn before the first runs" : "", fault ? ": " : "", fault ? fault : ""), bad |= fault != NULL;
    }
}

int main(int argc, char **argv) {
    dry = getenv("NO_GPU") != NULL;
    glsl_type_singleton_init_or_ref();
    int wrong = 0;
    const char *only = getenv("ONLY"); /* linear or tiles */
    for (int tiled = 0; tiled < 2; tiled++) {
        if (only && (only[0] == 't') != tiled) continue;
        printf("%s\n", tiled ? "in tiles" : "linear"), fflush(stdout);
        const pid_t pid = fork();
        if (!pid) { alarm(280), prepare(argc > 1 ? argv[1] : ".", tiled), all(), indirect(), wires(), writers(), known_vertices(), parts(), many(), exit(bad); }
        int status;
        waitpid(pid, &status, 0);
        if (WIFSIGNALED(status)) printf("  WRONG  died of signal %d\n", WTERMSIG(status));
        wrong += status != 0;
    }
    return wrong != 0;
}
