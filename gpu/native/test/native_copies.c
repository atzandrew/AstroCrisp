/* SPDX-License-Identifier: MIT */
/* Fills, copies and mipmaps (../mali_blit.c) on the GPU, with the cases and the model of ../../plugin/test/copies_cases.h: every byte of the memory is compared,
 * those around a copy included. Without a GPU (NO_GPU=1) the jobs are written and checked, and results not looked at.
 * native_copies [ROUNDS [SEED]]. PLANT=1 to 5 makes a mistake in the test's half, which has to be found. On the GPU: kernels for tiles of the wrong size, kernels
 * that take one odd row for none, no barriers; 4 and 5 are also found without one: no entry for
 * the texture of mipmaps, descriptors of programs 32 bytes too far. ../../plugin/test/copies_cpu.sh plants has those of mali_blit.c */
#include "../../plugin/test/copies_cases.h"
#include "kernel.h"
#include "mali_builtin.h"

enum { TEXTURES = 1024, VIEWS_FROM = MALI_EMPTY_TEXTURES };
static struct mali_gpu gpu;
static struct mali_tables tables;
static struct memory block[3];   /* jobs, descriptors, threadgroup memory: empty again after each chain */
static struct mali_pool pool[3], code, kept;
static struct mali_recorder recorder;
static uint32_t handles = VIEWS_FROM;
static unsigned chains, kernels, plant;

static void stop(const char *why) { printf("WRONG %s: %s\n", what, why), exit(1); }
static struct mali_ptr no_more(void *context, uint32_t size, uint32_t *got) { return *got = 0, (struct mali_ptr){0}; }

static const struct mali_program *kernel(void *context, const struct mali_blit_kernel *key) {
    if (plant == 3) recorder.barrier = 0; /* the next job waits for nothing */
    static struct { struct mali_blit_kernel key; struct mali_function function; struct mali_program program; } all[4096];
    for (unsigned i = 0; i < kernels; i++)
        if (!memcmp(&all[i].key, key, sizeof(*key))) return &all[i].program;
    if (kernels == ARRAY_SIZE(all)) return NULL;
    char err[512] = "";
    all[kernels].key = *key;
    struct mali_blit_kernel k = *key;
    if (plant == 1 && k.to_tile == 4) k.to_tile = 2;
    if (plant == 2 && k.taps[1] == 3) k.taps[1] = 2;
    if (!mali_builtin_compile(mali_blit_nir(&k), &all[kernels].function, err, sizeof(err))) return printf("no code: %s\n", err), NULL;
    if (all[kernels].function.info.tls_size) printf("kernel %u (%u, %u bytes) needs a stack\n", kernels, key->what, key->bytes), bad++;
    if (!mali_program_make(&all[kernels].program, &all[kernels].function, &code, &kept)) return NULL;
    if (plant == 5) all[kernels].program.descriptor += 32;
    return &all[kernels++].program;
}
static uint32_t view(void *context, const struct mali_texture *t, const struct mali_view *v, uint64_t pixels) {
    const uint32_t size = mali_view_size(t, v, false);
    const struct mali_ptr parts = size ? mali_take(&pool[1], size, 64) : (struct mali_ptr){0};
    if (!parts.gpu || handles == TEXTURES || !mali_view_describe(t, v, false, pixels, parts, (uint8_t *)tables.texture.cpu + MALI_ENTRY * handles)) return 0;
    return MALI_HANDLE(MALI_TABLE_TEXTURE, plant == 4 ? 0 : handles++);
}
static void finish(void) {
    if (recorder.failed) stop("no memory for jobs");
    if (recorder.chain.first) {
        const char *const fault = gpu_run(&(struct mali_work){.first = recorder.chain.first}, 5000);
        if (fault) stop(fault);
        chains++;
    }
    for (int i = 0; i < 3; i++) pool[i] = (struct mali_pool){.more = no_more, .at = block[i].at, .left = (uint32_t)block[i].size};
    memset(&recorder, 0, sizeof(recorder)), handles = VIEWS_FROM;
    recorder.chain = (struct mali_chain){.gpu = &gpu, .pool = &pool[0], .descriptors = &pool[1], .local = &pool[2]};
    recorder.number = 1, recorder.number_end = most_jobs < MOST_JOBS ? 2 * most_jobs + 2 : MALI_NUMBERS;
    mali_blit_next(&blit, &recorder);
}

int main(int argc, char **argv) {
    const unsigned rounds = argc > 1 ? (unsigned)atoi(argv[1]) : 10;
    static unsigned code_flags = MEMORY_CODE, read_flags = MEMORY_READ;
    plant = getenv("PLANT") ? (unsigned)atoi(getenv("PLANT")) : 0;
    state = argc > 2 ? strtoull(argv[2], NULL, 0) : 1;
    setvbuf(stdout, NULL, _IOLBF, 0);
    glsl_type_singleton_init_or_ref();
    if (!gpu_open(&gpu)) return puts("no GPU"), 1;
    dry = getenv("NO_GPU") != NULL;
    code = (struct mali_pool){.more = gpu_block, .context = &code_flags}, kept = (struct mali_pool){.more = gpu_block, .context = &read_flags};
    const struct memory arena = gpu_memory(ARENA, 0), texture = gpu_memory(MALI_ENTRY * TEXTURES, MEMORY_READ), sampler = gpu_memory(4096, MEMORY_READ);
    block[0] = gpu_memory(4 << 20, 0), block[1] = gpu_memory(4 << 20, MEMORY_READ), block[2] = gpu_memory(1 << 16, MEMORY_GPU_ONLY);
    if (!arena.at.gpu || !texture.at.gpu || !sampler.at.gpu || !block[0].at.gpu || !block[1].at.gpu || !block[2].at.gpu) return puts("no memory"), 1;
    if (!mali_tables_make(&tables, &kept, texture.at, TEXTURES, sampler.at, 8)) return puts("no memory"), 1;
    mali_sampler_describe(&tables, &(struct mali_sampler){.normalized = 1, .mip = 1, .lod_max = 31}, 0); /* the one for reading texels */
    real = arena.at.cpu, real_gpu = arena.at.gpu, model = aligned_alloc(4096, ARENA);
    blit = (struct mali_blit){.tables = &tables, .kernel = kernel, .view = view};
    finish();
    all_cases(rounds);
    printf("%u cases, %u kernels, %u chains, mipmaps at most %.3f steps off: %u wrong%s\n", cases, kernels, chains, worst, bad, dry ? " (nothing ran)" : "");
    return bad != 0;
}
