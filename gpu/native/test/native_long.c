/* SPDX-License-Identifier: MIT */
/* Shaders that run for long, while another program wants the GPU all the time. Those with an end have to come out right however often they are stopped
 * in the middle, and no thread may run twice. Those without have to be ended, and only they.
 *
 * native_long FOLDER [stops|endless]: where the functions are. STOPS=n: how many stops in the middle each kind has to have had */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "kernel.h"

#include "compiler/glsl_types.h"
#include "compiler/shader_enums.h"
#include "util/format/u_formats.h"

enum { SIDE = 1024, LAYERS = 3, SMALL = 50000, THREADS = 1 << 20, GROUP = 16, FEW = 256 };
enum kind { COMPUTE, VERTICES, PIXELS, KINDS };
static const char *const NAME[] = {"compute", "vertices", "pixels"};
struct corner { float at[4], uv[2]; uint32_t turns, pad; };

static struct mali_gpu gpu;
static unsigned plain = 0, code_flags = MEMORY_CODE, local_flags = MEMORY_GPU_ONLY, read_flags = MEMORY_READ;
static struct mali_pool pool = {gpu_block, &plain}, code = {gpu_block, &code_flags}, local = {gpu_block, &local_flags}, descriptors = {gpu_block, &read_flags};
static struct mali_frame_shaders frame = {PTHREAD_MUTEX_INITIALIZER, &code, &descriptors};
static struct mali_tables tables;
static struct mali_program add;
static struct mali_pipeline draws;
static struct mali_heap heap;
static struct memory out, picture, corners;
static struct mali_texture target;
static uint32_t row_bytes, expected[THREADS];
static uint8_t cover[SIDE][SIDE];
static const char *folder, *self;
static bool dry;

#define DIE(...) do { printf("  WRONG  "), printf(__VA_ARGS__), putchar('\n'), fflush(stdout), exit(1); } while (0)
#define NEED(x) do { if (!(x)) DIE("no memory, line %d", __LINE__); } while (0)
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

static struct mali_source file(const char *name) {
    char path[600];
    struct mali_source s = {.name = name};
    snprintf(path, sizeof(path), "%s/%s.air", folder, name);
    FILE *f = fopen(path, "rb");
    if (!f) DIE("no %s", path);
    fseek(f, 0, SEEK_END), s.size = (size_t)ftell(f), rewind(f);
    void *const p = malloc(s.size);
    if (fread(p, 1, s.size, f) != s.size) DIE("%s", path);
    return fclose(f), s.air = p, s;
}
static void open_compute(void) {
    static struct mali_function f;
    char err[512] = "";
    if (!gpu_open(&gpu)) DIE("no GPU");
    const struct mali_source source = file("slow_add");
    if (!mali_compile(&source, &(struct mali_air_cs_config){.local_size = {GROUP, 1, 1}}, &f, err, sizeof(err))) DIE("slow_add: %s", err);
    NEED(mali_program_make(&add, &f, &code, &descriptors));
    NEED(mali_tables_make(&tables, &descriptors, gpu_memory(32 * 64, MEMORY_READ).at, 64, gpu_memory(32 * 64, MEMORY_READ).at, 64));
    NEED((out = gpu_memory(THREADS * 4, 0)).at.gpu);
}
static void open_drawing(void) {
    static struct mali_function v, f;
    char err[512] = "";
    const struct mali_source corner = file("slow_corner"), paint = file("slow_paint");
    const struct mali_fixed fixed = {.samples = 1, .format = {PIPE_FORMAT_R8G8B8A8_UNORM}, .blend = {{.blend_enable = 1, .rgb_func = PIPE_BLEND_ADD, .rgb_src_factor = PIPE_BLENDFACTOR_ONE,
        .rgb_dst_factor = PIPE_BLENDFACTOR_ONE, .alpha_func = PIPE_BLEND_ADD, .alpha_src_factor = PIPE_BLENDFACTOR_ONE, .alpha_dst_factor = PIPE_BLENDFACTOR_ONE, .color_mask = 15}}};
    if (!mali_compile_pair(&corner, &paint, &fixed, 0, &v, &f, err, sizeof(err))) DIE("slow_corner and slow_paint: %s", err);
    NEED(mali_pipeline_make(&draws, &(struct mali_pipeline_info){.vertex = &v, .fragment = &f, .fixed = &fixed}, &code, &descriptors));
    NEED((heap = gpu_heap(64 << 20)).gpu);
    struct mali_place level[16];
    target = (struct mali_texture){.format = PIPE_FORMAT_R8G8B8A8_UNORM, .dimension = MALI_TEXTURE_DIMENSION_2D, .width = SIDE, .height = SIDE, .depth = 1, .layers = 1, .levels = 1, .samples = 1};
    NEED((picture = gpu_memory(mali_texture_layout(&target, level), 0)).at.gpu && (corners = gpu_memory(4 * SMALL * sizeof(struct corner), 0)).at.gpu);
    row_bytes = level[0].row_bytes;
}

/* What is in the way adds up: every thread, and every layer of a pixel, counts once */
static const char *compute(uint32_t threads, uint32_t turns, bool first) {
    static char text[200];
    uint32_t words[MALI_WORDS + 1] = {0};
    const struct mali_ptr args = mali_take(&pool, 16, 16);
    NEED(args.gpu);
    memcpy(args.cpu, (uint32_t[2]){turns}, 8), memcpy((uint8_t *)args.cpu + 8, &out.at.gpu, 8), memcpy(&words[MALI_WORD_BUFFER], &args.gpu, 8);
    const uint32_t groups[3] = {threads / GROUP, 1, 1}, group[3] = {GROUP, 1, 1};
    mali_words_grid(words, groups, group, NULL);
    struct mali_chain chain = {.gpu = &gpu, .pool = &pool, .descriptors = &descriptors, .local = &local};
    NEED(mali_dispatch(&chain, &(struct mali_dispatch){.program = &add, .tables = &tables, .words = words, .groups = {groups[0], 1, 1}}));
    uint32_t *const o = out.at.cpu;
    if (first) for (uint32_t i = 0; i < threads; i++) { uint32_t h = i + 1; for (uint32_t k = MAX2(turns, 1); k--;) h = h * 1664525 + 1013904223; expected[i] = h; }
    for (uint32_t i = 0; i < threads; i++) o[i] = i;
    const char *const fault = gpu_run(&(struct mali_work){.first = chain.first}, 10000);
    unsigned wrong = 0, twice = 0;
    if (fault || dry) return fault;
    for (uint32_t i = 0; i < threads; i++) if (o[i] != i + expected[i]) wrong++, twice += o[i] == i + 2 * expected[i];
    return wrong ? snprintf(text, sizeof(text), "%u of %u threads wrong, %u of them ran twice", wrong, threads, twice), text : NULL;
}
static void rectangle(struct corner v[4], int x, int y, int size, uint32_t turns) {
    for (int i = 0; i < 4; i++) v[i] = (struct corner){{(x + (i & 1) * size) * 2.f / SIDE - 1, 1 - (y + (i >> 1) * size) * 2.f / SIDE, .5f, 1}, {(float)(i & 1), (float)(i >> 1)}, turns, 0};
}
static const char *draw(enum kind kind, uint32_t turns, bool first) {
    static char text[200];
    static struct corner v[4 * SMALL];
    uint32_t vertex_words[MALI_WORDS + 1] = {0}, fragment_words[MALI_WORDS + 1] = {0};
    const uint32_t n = kind == VERTICES ? SMALL : LAYERS;
    if (first) {
        memset(cover, 0, sizeof(cover));
        for (uint32_t i = 0; i < n; i++) {
            const int size = kind == VERTICES ? 4 : SIDE, x = kind == VERTICES ? (int)(i * 7919u % (SIDE - 4)) : 0, y = kind == VERTICES ? (int)(i * 104729u / 64 % (SIDE - 4)) : 0;
            rectangle(v + 4 * i, x, y, size, kind == VERTICES ? turns : 1);
            for (int b = y; b < y + size; b++) for (int a = x; a < x + size; a++) cover[b][a]++;
        }
        memcpy(corners.at.cpu, v, 4 * n * sizeof(v[0]));
    }
    const struct mali_ptr args = mali_take(&pool, 32, 16);
    NEED(args.gpu);
    memcpy(args.cpu, (float[4]){1 / 255.f, 1 / 255.f, 1 / 255.f, 1 / 255.f}, 16), memcpy((uint8_t *)args.cpu + 16, (uint32_t[4]){kind == PIXELS ? turns : 1}, 16);
    memcpy(&vertex_words[MALI_WORD_BUFFER], &corners.at.gpu, 8), memcpy(&fragment_words[MALI_WORD_BUFFER], &args.gpu, 8);
    struct mali_chain chain = {.gpu = &gpu, .pool = &pool, .descriptors = &descriptors, .local = &local, .frame = &frame};
    struct mali_pass pass = {.width = SIDE, .height = SIDE, .targets = 1, .heap = heap, .target = {{.texture = target, .pixels = picture.at.gpu, .clear = true, .store = true}}};
    struct mali_work work;
    NEED(mali_pass_begin(&chain, &pass));
    NEED(mali_draw(&chain, &pass, &(struct mali_draw){.pipeline = &draws, .tables = &tables, .vertex_words = vertex_words, .fragment_words = fragment_words, .mode = MESA_PRIM_TRIANGLE_STRIP,
                                                      .count = 4, .instances = n, .viewport = {0, 0, SIDE, SIDE, 0, 1}, .scissor = {0, 0, SIDE, SIDE}}));
    NEED(mali_pass_end(&chain, &pass, &work));
    memset(picture.at.cpu, 0xab, picture.size);
    const char *const fault = gpu_run(&work, 10000);
    unsigned wrong = 0, at = 0;
    if (fault || dry) return fault;
    for (unsigned i = 0; i < SIDE * SIDE; i++) if (((uint8_t *)picture.at.cpu)[i / SIDE * row_bytes + i % SIDE * 4] != cover[i / SIDE][i % SIDE] && !wrong++) at = i;
    return wrong ? snprintf(text, sizeof(text), "%u pixels wrong, the first at %u,%u is %u and not %u", wrong, at % SIDE, at / SIDE, ((uint8_t *)picture.at.cpu)[at / SIDE * row_bytes + at % SIDE * 4], cover[at / SIDE][at % SIDE]), text : NULL;
}
static const char *work(enum kind kind, uint32_t turns, bool first) { return kind == COMPUTE ? compute(THREADS, turns, first) : draw(kind, turns, first); }

/* Short jobs without a pause, until nobody holds the other end of the pipe. A program of its own: native_long FOLDER =beside IN READY */
static void short_jobs(int in, int ready) {
    unsigned right = 0;
    double longest = 0;
    open_compute();
    for (const double until = now() + 90e3; now() < until; right++) {
        const double began = now();
        const char *const wrong = compute(FEW, 4, !right);
        if (wrong) DIE("the program beside it: %s", wrong);
        if (right) longest = MAX2(longest, now() - began);
        if (!right) (void)!write(ready, "+", 1);
        fd_set set;
        FD_ZERO(&set);
        FD_SET(in, &set);
        if (select(in + 1, &set, NULL, NULL, &(struct timeval){0}) > 0) break;
    }
    printf("  info   the program beside it: %u short jobs right, the longest %.1f ms\n", right, longest), fflush(stdout), exit(0);
}
static pid_t beside(int *end) {
    int ends[2], ready[2];
    char c, in[12], out_[12];
    if (pipe(ends) || pipe(ready)) DIE("no pipe");
    const pid_t pid = fork();
    if (!pid) {
        close(ends[1]), close(ready[0]), setenv("PRIORITY", "1", 1);
        snprintf(in, sizeof(in), "%d", ends[0]), snprintf(out_, sizeof(out_), "%d", ready[1]);
        execl(self, self, folder, "=beside", in, out_, NULL), _exit(127);
    }
    close(ends[0]), close(ready[1]);
    if (read(ready[0], &c, 1) != 1) DIE("the program beside it did not start");
    return close(ready[0]), *end = ends[1], pid;
}
static void leave(pid_t pid, int end) {
    int status;
    close(end), waitpid(pid, &status, 0);
    if (status) DIE("the program beside it ended with %#x", status);
}

static void stops(enum kind kind) {
    /* a job with many vertices only stops after some 20 ms */
    const unsigned wanted = (getenv("STOPS") ? (unsigned)atoi(getenv("STOPS")) : 100) / (kind == VERTICES ? 10 : 1);
    uint32_t turns = 64;
    struct gpu_counts a = {0}, z = {0};
    const char *wrong;
    double took = 0;
    for (;; turns *= 2) { /* until it takes long enough to be stopped, alone */
        if ((wrong = work(kind, turns, true))) DIE("%s, alone, %u turns: %s", NAME[kind], turns, wrong);
        const double began = now();
        if ((wrong = work(kind, turns, false))) DIE("%s, alone once more, %u turns: %s", NAME[kind], turns, wrong);
        took = now() - began;
        if (dry || took > 60) break;
    }
    if (dry) { printf("  dry    %s\n", NAME[kind]); return; }
    int end;
    unsigned rounds = 0;
    const pid_t pid = beside(&end);
    const bool counted = gpu_counted(&a);
    const double began = now();
    do {
        if ((wrong = work(kind, turns, false))) DIE("%s, round %u: %s", NAME[kind], rounds, wrong);
        rounds++;
    } while (now() - began < 50e3 && (counted ? gpu_counted(&z), z.stopped - a.stopped < wanted : rounds < 10));
    const double all = now() - began;
    leave(pid, end);
    printf("  %s %s: %u rounds right, %.0f ms each with the other program and %.0f alone, %u turns\n", !counted || z.stopped - a.stopped >= wanted ? "ok    " : "WRONG ", NAME[kind], rounds, all / rounds, took, turns);
    if (counted) printf("  info   %llu stops asked for, %llu stopped in the middle, %llu had ended, %llu hard, %llu starts of the GPU\n", (unsigned long long)(z.asked - a.asked), (unsigned long long)(z.stopped - a.stopped),
                        (unsigned long long)(z.ended_first - a.ended_first), (unsigned long long)(z.hard_stops - a.hard_stops), (unsigned long long)(z.resets - a.resets));
    if (counted && z.stopped - a.stopped < wanted) exit(1);
}
static void endless(enum kind kind) { /* 2^32 turns are far longer than anybody may have */
    struct gpu_counts a = {0}, z = {0};
    const char *wrong = work(kind, 1, true);
    if (wrong) DIE("%s, short: %s", NAME[kind], wrong);
    if (dry) { printf("  dry    %s\n", NAME[kind]); return; }
    for (int other = 0; other < 2; other++) {
        int end = -1;
        const pid_t pid = other ? beside(&end) : 0;
        const bool counted = gpu_counted(&a);
        if (kind == VERTICES) for (unsigned i = 0; i < 4 * SMALL; i++) ((struct corner *)corners.at.cpu)[i].turns = ~0u;
        const double began = now();
        wrong = kind == COMPUTE ? compute(THREADS, ~0u, false) : draw(kind, ~0u, false);
        const double took = now() - began;
        if (!wrong || strncmp(wrong, "too long", 8)) DIE("endless %s: %s after %.0f ms", NAME[kind], wrong ? wrong : "all right", took);
        if (counted) gpu_counted(&z);
        if ((wrong = work(kind, 1, true))) DIE("the next one after endless %s: %s", NAME[kind], wrong);
        if (other) leave(pid, end);
        printf("  ok     endless %s%s: ended after %.0f ms, and the next one is right\n", NAME[kind], other ? ", with another program" : "", took);
        if (counted) printf("  info   %llu stops asked for, %llu stopped, %llu hard, %llu starts of the GPU\n", (unsigned long long)(z.asked - a.asked), (unsigned long long)(z.stopped - a.stopped),
                            (unsigned long long)(z.hard_stops - a.hard_stops), (unsigned long long)(z.resets - a.resets));
    }
}

int main(int argc, char **argv) {
    dry = getenv("NO_GPU") != NULL, self = argv[0], folder = argc > 1 ? argv[1] : ".";
    setenv("CACHED", "1", 0), setenv("PRIORITY", "0", 0);
    glsl_type_singleton_init_or_ref();
    if (argc > 4 && !strcmp(argv[2], "=beside")) short_jobs(atoi(argv[3]), atoi(argv[4]));
    int wrong = 0;
    for (int what = 0; what < 2; what++) for (enum kind kind = 0; kind < KINDS; kind++) {
        static void (*const WHAT[])(enum kind) = {stops, endless};
        if (argc > 2 && strcmp(argv[2], what ? "endless" : "stops")) continue;
        fflush(stdout);
        const pid_t pid = fork();
        if (!pid) { alarm(100), open_compute(), kind != COMPUTE ? open_drawing() : (void)0, WHAT[what](kind), fflush(stdout), exit(0); }
        int status;
        waitpid(pid, &status, 0);
        if (WIFSIGNALED(status)) printf("  WRONG  %s died of signal %d\n", NAME[kind], WTERMSIG(status));
        wrong += status != 0;
    }
    return wrong != 0;
}
