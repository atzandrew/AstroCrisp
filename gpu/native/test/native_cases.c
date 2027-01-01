/* SPDX-License-Identifier: MIT */
/* The kernels of ../shader-test's cases on the Astro's GPU, through the native driver's compiler, bindings and jobs.
 *
 * native_cases [-t] RESULTS CASE...: writes RESULTS/NAME.got for each, as run_cases does. -t: textures in tiles, as the driver's own will be */
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define blob test_blob /* Mesa has one, too */
#include "case.h"
#undef blob
#include "panfrost.h"

#include "compiler/glsl_types.h"
#include "genxml/gen_macros.h"
#include "pan_tiling.h"
#include "util/format/u_formats.h"

enum { TEXTURES = 1024, SAMPLERS = 128 };
static bool tiled;

static const uint8_t DIMENSION[] = {MALI_TEXTURE_DIMENSION_2D, MALI_TEXTURE_DIMENSION_1D, MALI_TEXTURE_DIMENSION_1D, MALI_TEXTURE_DIMENSION_2D, MALI_TEXTURE_DIMENSION_3D,
                                    MALI_TEXTURE_DIMENSION_CUBE, MALI_TEXTURE_DIMENSION_2D, MALI_TEXTURE_DIMENSION_CUBE}; /* by MFCS_TEX_* */

static void copy(const struct mali_texture *x, const struct mali_place *p, uint8_t *pixels, uint8_t *tight, bool to_gpu) {
    const uint32_t row = 8 * x->width, n = x->layers * x->depth;
    for (uint32_t z = 0; z < n; z++) {
        uint8_t *a = pixels + p->offset + z * p->layer_bytes, *b = tight + (size_t)z * row * x->height;
        if (x->tiled && to_gpu) pan_store_tiled_image(a, b, 0, 0, x->width, x->height, p->row_bytes, row, x->format, PAN_INTERLEAVE_NONE);
        else if (x->tiled) pan_load_tiled_image(b, a, 0, 0, x->width, x->height, row, p->row_bytes, x->format, PAN_INTERLEAVE_NONE);
        else for (uint32_t y = 0; y < x->height; y++) memcpy(to_gpu ? a + y * p->row_bytes : b + y * row, to_gpu ? b + y * row : a + y * p->row_bytes, row);
    }
}
#define FAIL(...) return printf(__VA_ARGS__), putchar('\n'), 1

static int run(const struct test_case *t, const char *folder) {
    static uint32_t words[MALI_WORDS + 1];
    static struct mf_air_constants constants;
    static struct mali_function f;
    static unsigned plain = 0, code_flags = MEMORY_CODE, local_flags = MEMORY_GPU_ONLY;
    struct mali_pool pool = {gpu_block, &plain}, code = {gpu_block, &code_flags}, local = {gpu_block, &local_flags};
    struct mali_gpu gpu;
    char err[1024] = "", name[256], function[256], path[600];
    snprintf(name, sizeof(name), "%.*s", (int)t->name.size, t->name.data), snprintf(function, sizeof(function), "%.*s", (int)t->function.size, t->function.data);
    if (t->stage) FAIL("not a kernel");
    if (!gpu_open(&gpu)) FAIL("no GPU");
    struct timespec a, b, z;
    clock_gettime(CLOCK_MONOTONIC, &a);

    for (uint32_t i = 0; i < t->constants; i++) mf_air_constant_set(&constants, t->constant[i].index, t->constant[i].value, 16);
    struct mali_air_cs_config shape = {.bounded_grid = t->grid[0] != 0};
    memcpy(shape.local_size, t->threads, 12), memcpy(shape.imageblock, t->imageblock, 8);
    for (uint32_t i = 0; i < t->threadgroups; i++) shape.tg_len[t->threadgroup[i].slot] = t->threadgroup[i].size;
    shape.combine_threads = t->threads[0] * t->threads[1] * t->threads[2] > MALI_COMBINED_THREADS;
    if (!mali_compile(t->air.data, t->air.size, function, &constants, NULL, &shape, NULL, &f, err, sizeof(err))) FAIL("%s", err);
    struct mali_program program;
    if (!f.code.size) printf("does nothing, ");
    if (!mali_program_make(&program, &f, &code, &pool)) FAIL("no memory");

    struct mali_tables tables;
    if (!mali_tables_make(&tables, &pool, gpu_memory(32 * TEXTURES, 0).at, TEXTURES, gpu_memory(32 * SAMPLERS, 0).at, SAMPLERS)) FAIL("no memory");
    const uint64_t nothing = MALI_NULL_ADDRESS;
    for (unsigned i = 0; i < 31; i++) memcpy(&words[MALI_WORD_BUFFER + 2 * i], &nothing, 8);
    struct memory buffer[MAX_ITEMS], pixels[MAX_ITEMS];
    struct mali_texture texture[MAX_ITEMS];
    struct mali_place place[MAX_ITEMS];
    uint32_t handle[MAX_ITEMS], sampler[MAX_ITEMS], next = MALI_EMPTY_TEXTURES, own = 1;
    for (uint32_t i = 0; i < t->buffers; i++) {
        buffer[i] = gpu_memory(t->buffer[i].data.size + 4096, 0);
        if (!buffer[i].at.gpu) FAIL("no memory");
        memcpy(buffer[i].at.cpu, t->buffer[i].data.data, t->buffer[i].data.size);
        if (t->buffer[i].slot < 31) memcpy(&words[MALI_WORD_BUFFER + 2 * t->buffer[i].slot], &buffer[i].at.gpu, 8);
    }
    for (uint32_t i = 0; i < t->textures; i++) {
        struct mali_texture *x = &texture[i];
        const uint32_t layers = MAX2(t->texture[i].layers, 1);
        *x = (struct mali_texture){.format = t->texture[i].format == 113 ? PIPE_FORMAT_R16G16B16A16_UINT : PIPE_FORMAT_R16G16B16A16_FLOAT, .dimension = DIMENSION[t->texture[i].kind & 7],
            .width = t->texture[i].width, .height = t->texture[i].height, .depth = 1, .layers = layers, .levels = 1, .samples = 1};
        if (x->dimension == MALI_TEXTURE_DIMENSION_3D) x->depth = layers, x->layers = 1;
        x->tiled = tiled && x->dimension != MALI_TEXTURE_DIMENSION_1D;
        struct mali_place level[16];
        const uint64_t size = mali_texture_layout(x, level);
        if (!size) FAIL("a texture of %u x %u x %u, kind %u, has no layout", x->width, x->height, layers, t->texture[i].kind);
        pixels[i] = gpu_memory(size, 0), place[i] = level[0];
        if (!pixels[i].at.gpu || !(handle[i] = mali_texture_describe(&tables, &pool, x, pixels[i].at.gpu, next))) FAIL("no memory");
        copy(x, &place[i], pixels[i].at.cpu, (uint8_t *)t->texture[i].data.data, true);
        next += 2;
        if (t->texture[i].slot < 128) words[MALI_WORD_TEXTURE + t->texture[i].slot] = handle[i];
    }
    mali_sampler_describe(&tables, &(struct mali_sampler){.normalized = 1, .lod_max = 31}, 0);
    for (uint32_t i = 0; i < t->samplers; i++) {
        const uint8_t linear = (uint8_t)t->sampler[i].linear, address = (uint8_t)t->sampler[i].address;
        sampler[i] = mali_sampler_describe(&tables, &(struct mali_sampler){.min_linear = linear, .mag_linear = linear, .address = {address, address, address},
                                                                           .normalized = (uint8_t)t->sampler[i].normalized}, own++);
        if (t->sampler[i].slot < 32) words[MALI_WORD_SAMPLER + t->sampler[i].slot] = sampler[i];
    }
    for (uint32_t i = 0; i < f.air.inline_sampler_count; i++) {
        const struct mali_sampler s = mali_sampler_inline(f.air.inline_sampler_bits[i]);
        words[MALI_WORD_SAMPLER + MF_AIR_INLINE_SAMPLER_BASE + i] = mali_sampler_describe(&tables, &s, own++);
    }
    for (uint32_t i = 0; i < t->entries; i++) {
        const uint32_t item = t->entry[i].item;
        const uint64_t value = t->entry[i].what == 0 ? buffer[item].at.gpu : t->entry[i].what == 1 ? handle[item] : sampler[item];
        memcpy((uint8_t *)buffer[t->entry[i].buffer].at.cpu + 8 * t->entry[i].id, &value, 8);
    }
    mali_words_grid(words, t->groups, t->threads, t->grid[0] ? t->grid : NULL);
    for (int i = 0; i < 2; i++) words[MALI_WORD_PARAMETER + MF_AIR_IB_PARAM_OFF / 4 + i] = t->imageblock[i];

    struct mali_chain chain = {.gpu = &gpu, .pool = &pool, .local = &local};
    if (f.info.tls_size) {
        chain.stacks.bytes = f.info.tls_size;
        if (!(chain.stacks.gpu = gpu_memory(mali_stacks_size(&gpu, f.info.tls_size), MEMORY_GPU_ONLY).at.gpu)) FAIL("no memory for stacks");
    }
    struct mali_dispatch d = {.program = &program, .tables = &tables, .words = words};
    memcpy(d.groups, t->groups, 12);
    const unsigned job = mali_dispatch(&chain, &d);
    if (!job) FAIL("no memory for the job");
    clock_gettime(CLOCK_MONOTONIC, &b);
    if (job != MALI_NOTHING) {
        const bool ended = gpu_run(chain.first, false, 20000);
        const char *fault = getenv("NO_GPU") ? NULL : gpu_fault(chain.first);
        if (!ended || fault) FAIL("%s%s", ended ? "" : "did not end; ", fault ? fault : "");
    }
    clock_gettime(CLOCK_MONOTONIC, &z);

    snprintf(path, sizeof(path), "%s/%s.got", folder, name);
    FILE *out = fopen(path, "wb");
    if (!out) return perror(path), 1;
    for (uint32_t i = 0; i < t->buffers; i++)
        if (t->buffer[i].out) case_out(out, buffer[i].at.cpu, t->buffer[i].data.size);
    for (uint32_t i = 0; i < t->textures; i++) {
        if (!t->texture[i].out) continue;
        const uint32_t size = 8 * texture[i].width * texture[i].height * texture[i].layers * texture[i].depth;
        uint8_t *tight = malloc(size);
        copy(&texture[i], &place[i], pixels[i].at.cpu, tight, false);
        case_out(out, tight, size), free(tight);
    }
    fclose(out);
#define MS(x, y) ((y.tv_sec - x.tv_sec) * 1e3 + (y.tv_nsec - x.tv_nsec) / 1e6)
    printf("ran, %.0f ms to prepare, %.1f to run, %u words + %u\n", MS(a, b), MS(b, z), f.bindings.registers, f.bindings.more);
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "-t")) tiled = true, argc--, argv++;
    if (argc < 3) return 2;
    mkdir(argv[1], 0755);
    glsl_type_singleton_init_or_ref();
    int bad = 0;
    for (int i = 2; i < argc; i++) {
        static struct test_case t;
        size_t size;
        uint8_t *data = case_file(argv[i], &size);
        case_read(data, &t);
        printf("%.*s: ", (int)t.name.size, t.name.data), fflush(stdout);
        const pid_t pid = fork();
        if (!pid) { alarm(40); const int r = run(&t, argv[1]); exit(r); }
        int status;
        waitpid(pid, &status, 0);
        if (WIFSIGNALED(status)) printf("died of signal %d\n", WTERMSIG(status));
        bad += status != 0, free(data);
        fflush(stdout);
    }
    printf("%d cases, %d did not run\n", argc - 2, bad);
    return 0;
}
