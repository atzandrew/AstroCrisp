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

#include "panfrost.h"

#include "compiler/glsl_types.h"
#include "compiler/shader_enums.h"
#include "genxml/gen_macros.h"
#include "pan_tiling.h"
#include "util/format/u_formats.h"

enum { W = 300, H = 170, TW = 64, TH = 48, TEXTURES = 256, SAMPLERS = 64 };
static struct mali_gpu gpu;
static unsigned plain = 0, code_flags = MEMORY_CODE, local_flags = MEMORY_GPU_ONLY;
static struct mali_pool pool = {gpu_block, &plain}, code = {gpu_block, &code_flags}, local = {gpu_block, &local_flags};
static struct mali_frame_shaders frame = {PTHREAD_MUTEX_INITIALIZER, &code, &pool};
static struct mali_tables tables;
static struct mali_program arrange;
static struct mali_pipeline picture;
static struct memory heap, target_memory, texture_memory;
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
static void prepare(const char *folder, bool tiled) {
    static struct mali_function v, f, k;
    char err[512] = "";
    if (!gpu_open(&gpu)) DIE("no GPU");
    struct mali_source corner = {.name = "corner"}, picture_source = {.name = "picture"}, arrange_source = {.name = "arrange"};
    corner.air = file(folder, "corner", &corner.size), picture_source.air = file(folder, "picture", &picture_source.size), arrange_source.air = file(folder, "arrange", &arrange_source.size);
    const struct mali_fixed fixed = {.samples = 1, .format = {PIPE_FORMAT_R8G8B8A8_UNORM}, .blend = {{.color_mask = 15}}};
    if (!mali_compile_pair(&corner, &picture_source, &fixed, 0, &v, &f, err, sizeof(err))) DIE("corner and picture: %s", err);
    if (!mali_compile(&arrange_source, &(struct mali_air_cs_config){.local_size = {1, 1, 1}}, &k, err, sizeof(err))) DIE("arrange: %s", err);
    NEED(mali_program_make(&arrange, &k, &code, &pool));
    NEED(mali_pipeline_make(&picture, &(struct mali_pipeline_info){.vertex = &v, .fragment = &f, .fixed = &fixed}, &code, &pool));
    NEED(mali_tables_make(&tables, &pool, gpu_memory(32 * TEXTURES, 0).at, TEXTURES, gpu_memory(32 * SAMPLERS, 0).at, SAMPLERS));
    NEED((heap = gpu_memory(64 << 20, MEMORY_GROWS)).at.gpu);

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
    const uint64_t handles[2] = {mali_texture_describe(&tables, &pool, &t, texture_memory.at.gpu, 77), mali_sampler_describe(&tables, &(struct mali_sampler){.normalized = 1, .lod_max = 31}, 9)};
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
    chain = (struct mali_chain){.gpu = &gpu, .pool = &pool, .local = &local, .frame = &frame};
    pass = (struct mali_pass){.width = W, .height = H, .targets = 1, .heap = heap.at.gpu, .heap_size = heap.size,
                              .target = {{.texture = target, .pixels = target_memory.at.gpu, .clear = true, .store = true, .color = {51 / 255.f, 102 / 255.f, 153 / 255.f, 1}}}};
    NEED(mali_pass_begin(&chain, &pass));
    for (int i = 0; i < W * H; i++) memcpy(want[i / W][i % W], (uint8_t[4]){51, 102, 153, 255}, 4);
    memset(target_memory.at.cpu, 0xab, target_memory.size);
}
static void finish(const char *what, bool judged) {
    const uint64_t pixels = mali_pass_end(&chain, &pass);
    NEED(pixels);
    const bool drew = !chain.first || gpu_run(chain.first, false, 5000);
    const char *fault = dry || !chain.first ? NULL : gpu_fault(chain.first);
    if (!drew || fault) { printf("  WRONG  %s: the draws: %s\n", what, fault ? fault : "did not end"), bad = 1; return; }
    const bool shaded = gpu_run(pixels, true, 5000);
    fault = dry ? NULL : gpu_fault(pixels);
    if (!shaded || fault) { printf("  WRONG  %s: the pixels: %s\n", what, fault ? fault : "did not end"), bad = 1; return; }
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

    begin(); /* one vertex as the CPU makes it, and three rectangles when the kernel has been there */
    for (int i = 0; i < 3; i++) rectangle(v + 4 * i, 10 + i * 90, 40 + i * 20, TW, TH, 0, 0, TW, TH), expect(10 + i * 90, 40 + i * 20, TW, TH, 0, 0, TW, TH);
    const struct mali_ptr args = mali_take(&pool, 16, 8);
    NEED(args.gpu), memcpy(args.cpu, (uint32_t[2]){4, 3}, 8), memcpy(&kernel_words[MALI_WORD_BUFFER], &args.gpu, 8);
    const uint32_t one[3] = {1, 1, 1};
    mali_words_grid(kernel_words, one, one, NULL);
    const unsigned first = mali_dispatch(&chain, &(struct mali_dispatch){.program = &arrange, .tables = &tables, .words = kernel_words, .groups = {1, 1, 1}, .fills_next = true});
    const uint32_t *const header = chain.last;
    NEED(first), d = rectangles(v, 3), d.count = d.instances = 1, d.after[0] = first;
    NEED(mali_draw(&chain, &pass, &d)), memcpy((uint8_t *)args.cpu + 8, header + 6, 8); /* the next job's address */
    finish("a kernel fills in a draw that waits for it", true);

    begin(), rectangle(v, 0, 0, 9, 9, 0, 0, TW, TH), rectangle(v + 4, 50, 60, TW, TH, 0, 0, TW, TH), rectangle(v + 8, 150, 90, TW, TH, 0, 0, TW, TH);
    expect(150, 90, TW, TH, 0, 0, TW, TH); /* vertices 4 to 7 of instance 1 */
    d = rectangles(v, 3), d.first = 4, d.instances = 1, d.first_instance = 1;
    NEED(mali_draw(&chain, &pass, &d)), finish("with a first vertex and a first instance, no indices", true);

    for (int wait = 1; wait >= 0; wait--) { /* is the order of the draws kept if they do not wait for each other? */
        begin();
        unsigned last = 0;
        for (int i = 0; i < 64; i++) {
            const int x = i * 37 % 200, y = i * 23 % 110;
            rectangle(v, x, y, TW, TH, 0, 0, TW, TH), expect(x, y, TW, TH, 0, 0, TW, TH), d = rectangles(v, 1), d.after[0] = wait ? last : 0;
            NEED(last = mali_draw(&chain, &pass, &d));
        }
        finish(wait ? "64 draws, each waits for the one before" : "64 draws that do not wait", wait);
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
        if (!pid) { alarm(60), prepare(argc > 1 ? argv[1] : ".", tiled), all(), exit(bad); }
        int status;
        waitpid(pid, &status, 0);
        if (WIFSIGNALED(status)) printf("  WRONG  died of signal %d\n", WTERMSIG(status));
        wrong += status != 0;
    }
    return wrong != 0;
}
