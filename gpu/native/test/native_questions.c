/* SPDX-License-Identifier: MIT */
/* The questions that the native driver's design asks the hardware (docs/gpu-driver-design.md, "Questions for step 1").
 *
 * native_questions [NAME...]: all, or the ones named. Each runs in a process of its own. The shaders are written in Mesa's NIR right here, so that
 * what the hardware does is not mixed up with what the translator does. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "kernel.h"

#include "compiler/glsl_types.h"
#include "compiler/nir/nir_builder.h"
#include "genxml/gen_macros.h"
#include "util/format/u_formats.h"

struct mf_device;
const struct nir_shader_compiler_options *mf_nir_options(struct mf_device *device);

enum { GROUP = 16, PICTURES = 64, SAMPLERS = 2048 };
static uint32_t textures = 4096;
static struct mali_gpu gpu;
static unsigned plain = 0, code_flags = MEMORY_CODE, local_flags = MEMORY_GPU_ONLY, read_flags = MEMORY_READ;
static struct mali_pool pool = {gpu_block, &plain}, code = {gpu_block, &code_flags}, local = {gpu_block, &local_flags}, descriptors = {gpu_block, &read_flags};
static struct mali_tables tables;
static struct memory pictures, out, in;
static struct mali_stacks stacks;
static uint32_t words[MALI_WORDS + 1];
static bool dry; /* no GPU: only the job check looks */
static int bad;

__attribute__((format(printf, 2, 3))) static void say(const char *how, const char *format, ...) {
    va_list list;
    printf("  %-6s ", how), va_start(list, format), vprintf(format, list), va_end(list), putchar('\n'), fflush(stdout);
}
#define NEED(x) do { if (!(x)) { say("WRONG", "no memory, line %d", __LINE__); exit(1); } } while (0)

/* Picture k: 4 x 4 texels of four 32-bit numbers, all k + 1, x, y, 7 */
static const struct mali_texture PICTURE = {.format = PIPE_FORMAT_R32G32B32A32_UINT, .dimension = MALI_TEXTURE_DIMENSION_2D, .width = 4, .height = 4, .depth = 1, .layers = 1, .levels = 1, .samples = 1, .row_bytes = 64};
static uint32_t picture(unsigned k, uint32_t index) {
    uint32_t (*texel)[4] = (void *)((uint8_t *)pictures.at.cpu + 256 * k);
    for (unsigned i = 0; i < 16; i++) texel[i][0] = k + 1, texel[i][1] = i % 4, texel[i][2] = i / 4, texel[i][3] = 7;
    const uint32_t h = mali_texture_describe(&tables, &descriptors, &PICTURE, pictures.at.gpu + 256 * k, index);
    NEED(h);
    return h;
}

static void start(void) {
    if (!gpu_open(&gpu)) { say("WRONG", "no GPU"); exit(1); }
    NEED(mali_tables_make(&tables, &descriptors, gpu_memory(32ull * textures, MEMORY_READ).at, textures, gpu_memory(32 * SAMPLERS, MEMORY_READ).at, SAMPLERS));
    NEED((pictures = gpu_memory(256 * PICTURES, 0)).at.gpu && (out = gpu_memory(1 << 20, 0)).at.gpu && (in = gpu_memory(1 << 20, 0)).at.gpu);
    mali_sampler_describe(&tables, &(struct mali_sampler){.normalized = 1, .mip = 1, .lod_max = 31}, 0);
    const uint64_t nothing = MALI_NULL_ADDRESS;
    for (unsigned i = 0; i < 31; i++) memcpy(&words[2 * i], &nothing, 8);
}

/* ---- shaders ---- */

static nir_builder shader(const char *name) {
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, mf_nir_options(NULL), "%s", name);
    b.shader->info.workgroup_size[0] = GROUP, b.shader->info.workgroup_size[1] = b.shader->info.workgroup_size[2] = 1;
    return b;
}
static nir_def *thread(nir_builder *b) { return nir_channel(b, nir_load_global_invocation_id(b, 32), 0); }
static nir_def *address(nir_builder *b, uint64_t base, nir_def *n, unsigned stride) { return nir_iadd_imm(b, nir_u2u64(b, nir_imul_imm(b, n, stride)), base); }
static nir_def *load(nir_builder *b, nir_def *at, unsigned n, unsigned bits) { return nir_load_global(b, n, bits, at, .align_mul = bits / 8); }
static void store(nir_builder *b, nir_def *at, nir_def *v) { nir_store_global(b, v, at, .align_mul = v->bit_size / 8); }
static nir_def *texel(nir_builder *b, nir_def *handle) {
    return nir_txf(b, nir_imm_ivec2(b, 2, 1), .lod = nir_imm_int(b, 0), .texture_handle = handle, .sampler_handle = nir_imm_int(b, MALI_HANDLE(MALI_TABLE_SAMPLER, 0)),
                   .dim = GLSL_SAMPLER_DIM_2D, .dest_type = nir_type_uint32);
}
/* 'loop': the way of the driver, which goes through the handles that threads have */
static struct mali_program program(nir_builder *b, bool loop) {
    static char err[512];
    struct mali_function *f = calloc(1, sizeof(*f));
    struct mali_program p;
    util_dynarray_init(&f->code, NULL);
    nir_shader *nir = b->shader;
    if (loop && !mali_bindings_lower(nir, &f->bindings, err, sizeof(err))) { say("WRONG", "%s", err); exit(1); }
    const struct nir_lower_compute_system_values_options none = {0};
    NIR_PASS(_, nir, nir_lower_compute_system_values, &none);
    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
    if (!mali_finish(nir, f, err, sizeof(err))) { say("WRONG", "%s", err); exit(1); }
    NEED(mali_program_make(&p, f, &code, &descriptors));
    return p;
}

static struct mali_chain chain;
static unsigned jobs;
static void fresh(void) { jobs = 0, chain = (struct mali_chain){.gpu = &gpu, .pool = &pool, .descriptors = &descriptors, .local = &local, .stacks = stacks}; }
static unsigned job(const struct mali_program *p, unsigned threads, unsigned after) {
    NEED(mali_dispatch(&chain, &(struct mali_dispatch){.program = p, .tables = &tables, .words = words, .groups = {threads / GROUP, 1, 1}, .number = ++jobs, .after = {after}}) == MALI_ADDED);
    return jobs;
}
/* NULL if all went well, or the fault */
static const char *go(void) { return gpu_run(&(struct mali_work){.first = chain.first}, 5000); }
static const char *run(const struct mali_program *p, unsigned threads) { return fresh(), job(p, threads, 0), go(); }

static const uint32_t *clean(void) { return memset(out.at.cpu, 0xee, out.size); }
/* want(i) for each of n numbers */
#define EXPECT(fault_, n, want, ...) do {                                                                                                   \
    const char *const fault__ = (fault_); const uint32_t *const o_ = out.at.cpu; unsigned wrong_ = 0, first_ = 0; char what_[200];          \
    for (unsigned i = 0; !dry && i < (n); i++) if (o_[i] != (uint32_t)(want) && !wrong_++) first_ = i;                                       \
    snprintf(what_, sizeof(what_), __VA_ARGS__);                                                                                            \
    { const unsigned i = first_;                                                                                                            \
      if (fault__) say("WRONG", "%s: %s", what_, fault__), bad = 1;                                                                         \
      else if (wrong_) say("WRONG", "%s: %u of %u, number %u is %#x and not %#x", what_, wrong_, (unsigned)(n), i, o_[i], (uint32_t)(want)), bad = 1; \
      else say(dry ? "dry" : "ok", "%s", what_); }                                                                                          \
} while (0)
/* what thread n of 'picture' writes: its first number, then the rest of the texel */
#define TEXEL(k) (i % 4 == 0 ? (k) + 1 : i % 4 == 1 ? 2 : i % 4 == 2 ? 1 : 7)

/* ---- the questions ---- */

static const uint32_t PLACES[] = {32, 1023, 4095, 65535, (1 << 20) - 2};
enum { PLACED = ARRAY_SIZE(PLACES) };

static void q_handles(void) { /* from a constant, a register, memory, and memory behind a pointer in memory */
    textures = 1 << 20, start();
    for (unsigned k = 0; k < PLACED; k++) {
        const uint32_t handle = picture(k, PLACES[k]);
        uint32_t *const m = in.at.cpu;
        const uint64_t inner = in.at.gpu + 4096;
        memcpy(m, &inner, 8), m[1024] = handle, words[MALI_WORD_TEXTURE + 3] = handle;
        for (unsigned way = 0; way < 4; way++) {
            nir_builder b = shader("handles");
            nir_def *t = NULL;
            if (way == 0) t = texel(&b, nir_imm_int(&b, handle));
            else if (way == 1) t = nir_txf(&b, nir_imm_ivec2(&b, 2, 1), .lod = nir_imm_int(&b, 0), .texture_index = 3, .dim = GLSL_SAMPLER_DIM_2D, .dest_type = nir_type_uint32);
            else if (way == 2) t = texel(&b, load(&b, nir_imm_int64(&b, inner), 1, 32));
            else t = texel(&b, load(&b, load(&b, nir_imm_int64(&b, in.at.gpu), 1, 64), 1, 32));
            store(&b, address(&b, out.at.gpu, thread(&b), 16), t);
            const struct mali_program p = program(&b, true);
            clean();
            EXPECT(run(&p, 256), 1024, TEXEL(k), "texture %u, handle from %s", PLACES[k], (const char *[]){"a constant", "a register", "memory", "memory behind a pointer"}[way]);
        }
    }
}

static void q_threads(void) { /* each thread its own */
    start();
    uint32_t *const m = in.at.cpu;
    for (unsigned k = 0; k < 16; k++) m[k] = picture(k, 32 + 2 * k);
    for (int loop = 1; loop >= 0; loop--) {
        nir_builder b = shader("threads");
        nir_def *n = thread(&b), *h = load(&b, address(&b, in.at.gpu, nir_iand_imm(&b, nir_imul_imm(&b, n, 5), 15), 4), 1, 32);
        store(&b, address(&b, out.at.gpu, n, 16), texel(&b, h));
        const struct mali_program p = program(&b, loop);
        clean();
        if (loop) { EXPECT(run(&p, 1024), 4096, TEXEL(i / 4 * 5 % 16), "16 textures in one SIMD group, with the loop"); continue; }
        const char *fault = run(&p, 1024);
        unsigned right = 0;
        for (unsigned i = 0; i < 1024; i++) right += ((const uint32_t *)out.at.cpu)[4 * i] == i * 5 % 16 + 1;
        say("info", "the same without the loop: %u of 1024 threads right%s%s", right, fault ? ", " : "", fault ? fault : "");
    }
}

static void q_samplers(void) {
    static const uint32_t at[] = {1, 127, 1023, 2047};
    start();
    const struct mali_texture t = {.format = PIPE_FORMAT_R16G16B16A16_FLOAT, .dimension = MALI_TEXTURE_DIMENSION_2D, .width = 2, .height = 1, .depth = 1, .layers = 1, .levels = 1, .samples = 1, .row_bytes = 64};
    static const uint16_t half[8] = {0, 0, 0, 0, 0x4400, 0x4400, 0x4400, 0x4400}; /* 0 and 4 */
    memcpy(pictures.at.cpu, half, sizeof(half));
    const uint32_t handle = mali_texture_describe(&tables, &descriptors, &t, pictures.at.gpu, 32);
    uint32_t *const m = in.at.cpu;
    for (unsigned i = 0; i < 4; i++) m[i] = mali_sampler_describe(&tables, &(struct mali_sampler){.normalized = 1, .min_linear = i % 2, .mag_linear = i % 2}, at[i]);
    nir_builder b = shader("samplers");
    nir_def *n = thread(&b), *s = load(&b, address(&b, in.at.gpu, nir_iand_imm(&b, n, 3), 4), 1, 32);
    nir_def *v = nir_build_tex(&b, nir_texop_txl, .coord = nir_imm_vec2(&b, 0.375, 0.5), .lod = nir_imm_float(&b, 0), .texture_handle = nir_imm_int(&b, handle), .sampler_handle = s,
                               .dim = GLSL_SAMPLER_DIM_2D, .dest_type = nir_type_float32);
    store(&b, address(&b, out.at.gpu, n, 4), nir_channel(&b, v, 0));
    const struct mali_program p = program(&b, true);
    clean();
    EXPECT(run(&p, 256), 256, i % 2 ? 0x3f800000 : 0, "samplers 1, 127, 1023 and 2047 from memory, one for each thread"); /* a quarter of the way from 0 to 4 */
}

static void q_nil(void) { /* no texture there */
    static const struct { uint32_t handle; const char *what; } NIL[] = {
        {0, "handle 0"}, {5, "an empty entry"}, {4096 + 5, "just after the table"}, {1 << 20, "far after the table"}, {MALI_HANDLE(9, 1), "a table that does not exist"}};
    start();
    for (unsigned k = 0; k < ARRAY_SIZE(NIL); k++) for (int memory = 0; memory < 2; memory++) {
        *(uint32_t *)in.at.cpu = NIL[k].handle;
        for (int what = 0; what < 3; what++) {
            nir_builder b = shader("nil");
            nir_def *h = memory ? load(&b, nir_imm_int64(&b, in.at.gpu), 1, 32) : nir_imm_int(&b, NIL[k].handle), *to = address(&b, out.at.gpu, thread(&b), 16);
            nir_def *zero = nir_imm_int(&b, 0);
            if (what == 0) store(&b, to, texel(&b, h));
            else if (what == 1) store(&b, to, nir_pad_vec4(&b, nir_build_tex(&b, nir_texop_txs, .lod = zero, .texture_handle = h, .sampler_handle = nir_imm_int(&b, MALI_HANDLE(MALI_TABLE_SAMPLER, 0)), .dim = GLSL_SAMPLER_DIM_2D, .dest_type = nir_type_int32)));
            else nir_bindless_image_store(&b, h, nir_imm_ivec4(&b, 1, 1, 0, 0), zero, nir_imm_ivec4(&b, 1, 2, 3, 4), zero, .image_dim = GLSL_SAMPLER_DIM_2D, .src_type = nir_type_uint32,
                                          .format = PIPE_FORMAT_R32G32B32A32_UINT, .access = ACCESS_NON_UNIFORM),
                 store(&b, to, nir_imm_ivec4(&b, 0, 0, 0, 0));
            const struct mali_program p = program(&b, true);
            clean();
            const char *fault = run(&p, 256);
            if (what == 1 && !dry) { /* 0, or 1 for a hardware that counts from 1: said and not judged */
                const uint32_t *o = out.at.cpu;
                say(fault ? "WRONG" : "info", "%s from %s: its size is %u x %u %s", NIL[k].what, memory ? "memory" : "a constant", o[0], o[1], fault ? fault : "");
                continue;
            }
            EXPECT(fault, 1024, 0, "%s from %s, %s", NIL[k].what, memory ? "memory" : "a constant", what == 0 ? "read" : what == 1 ? "its size" : "written");
        }
    }
}

static void q_sink(void) { /* addresses with bit 63 */
    start();
    static const uint64_t OFFSET[] = {0, 4, 4096, 1 << 20, 0xfffffff0};
    for (unsigned k = 0; k < ARRAY_SIZE(OFFSET); k++) {
        const uint64_t at = MALI_NULL_ADDRESS + OFFSET[k];
        *(uint64_t *)in.at.cpu = at;
        for (int what = 0; what < 4; what++) {
            nir_builder b = shader("sink");
            nir_def *n = thread(&b), *a = nir_iadd(&b, load(&b, nir_imm_int64(&b, in.at.gpu), 1, 64), nir_u2u64(&b, nir_imul_imm(&b, n, 16))), *to = address(&b, out.at.gpu, n, 16);
            if (what == 0) store(&b, to, load(&b, a, 4, 32));
            else if (what == 1) store(&b, to, nir_u2u32(&b, load(&b, a, 4, 8)));
            else if (what == 2) store(&b, a, nir_imm_ivec4(&b, 1, 2, 3, 4)), nir_scoped_memory_barrier(&b, SCOPE_DEVICE, NIR_MEMORY_ACQ_REL, nir_var_mem_global), store(&b, to, load(&b, a, 4, 32));
            else nir_global_atomic(&b, 32, a, nir_imm_int(&b, 1), .atomic_op = nir_atomic_op_iadd), store(&b, to, nir_imm_ivec4(&b, 0, 0, 0, 0));
            const struct mali_program p = program(&b, true);
            clean();
            EXPECT(run(&p, 256), 1024, 0, "bit 63 + %#llx, %s", (unsigned long long)OFFSET[k], (const char *[]){"read", "read as bytes", "written, then read", "atomic"}[what]);
        }
    }
}

static void q_change(void) { /* an entry of the table that changes between two jobs, and texels that do */
    start();
    *(uint32_t *)in.at.cpu = picture(0, 32);
    picture(1, 34);
    uint8_t *const t = tables.texture.cpu;
    uint8_t a[32], z[32];
    memcpy(a, t + 32 * 32, 32), memcpy(z, t + 32 * 34, 32);
    nir_builder b = shader("change");
    store(&b, address(&b, out.at.gpu, thread(&b), 16), texel(&b, load(&b, nir_imm_int64(&b, in.at.gpu), 1, 32)));
    const struct mali_program p = program(&b, true);
    unsigned old = 0, rounds = dry ? 2 : 500;
    const char *fault = NULL;
    for (unsigned r = 0; r < rounds && !fault; r++) {
        memcpy(t + 32 * 32, r % 2 ? z : a, 32), clean(), fault = run(&p, 256);
        for (unsigned i = 0; i < 256 && !dry; i++) if (((const uint32_t *)out.at.cpu)[4 * i] != r % 2 + 1) { old++; break; }
    }
    if (fault || old) bad = 1;
    say(fault || old ? "WRONG" : dry ? "dry" : "ok", "an entry changed %u times, %u jobs saw the old one %s", rounds, old, fault ? fault : "");
    memcpy(t + 32 * 32, a, 32), old = 0;
    for (unsigned r = 0; r < rounds && !fault; r++) {
        for (unsigned i = 0; i < 16; i++) ((uint32_t *)pictures.at.cpu)[4 * i] = 1000 + r;
        clean(), fault = run(&p, 256);
        for (unsigned i = 0; i < 256 && !dry; i++) if (((const uint32_t *)out.at.cpu)[4 * i] != 1000 + r) { old++; break; }
    }
    if (fault || old) bad = 1;
    say(fault || old ? "WRONG" : dry ? "dry" : "ok", "texels changed %u times, %u jobs saw old ones %s", rounds, old, fault ? fault : "");
}

static void q_write(void) { /* a texture written through a handle from memory, one for each thread */
    start();
    uint32_t *const m = in.at.cpu;
    for (unsigned k = 0; k < 16; k++) m[k] = picture(k, 32 + 2 * k); /* the driver takes the entry to write, one further */
    nir_builder b = shader("write");
    nir_def *n = thread(&b), *h = load(&b, address(&b, in.at.gpu, nir_iand_imm(&b, n, 15), 4), 1, 32), *t = nir_ushr_imm(&b, n, 4), *zero = nir_imm_int(&b, 0);
    nir_bindless_image_store(&b, h, nir_vec4(&b, nir_iand_imm(&b, t, 3), nir_ushr_imm(&b, t, 2), zero, zero), zero, nir_vec4(&b, nir_iadd_imm(&b, n, 5000), n, zero, zero), zero,
                             .image_dim = GLSL_SAMPLER_DIM_2D, .src_type = nir_type_uint32, .format = PIPE_FORMAT_R32G32B32A32_UINT, .access = ACCESS_NON_UNIFORM);
    const struct mali_program p = program(&b, true);
    const char *fault = run(&p, 256);
    for (unsigned k = 0; k < 16; k++) for (unsigned i = 0; i < 16; i++) ((uint32_t *)out.at.cpu)[16 * k + i] = ((const uint32_t *)pictures.at.cpu)[64 * k + 4 * i];
    EXPECT(fault, 256, 5000 + i / 16 + i % 16 * 16, "16 textures written in one SIMD group");
}

static void q_wait(void) { /* does a job see what those before it wrote, on other cores */
    enum { N = 16384, JOBS = 16 };
    start();
    struct mali_program p[JOBS];
    for (unsigned j = 0; j < JOBS; j++) { /* number n is the one before of another thread, + 1 */
        nir_builder b = shader("wait");
        nir_def *n = thread(&b), *other = nir_iand_imm(&b, nir_iadd_imm(&b, nir_imul_imm(&b, n, 4099), 77), N - 1);
        const uint64_t half[2] = {out.at.gpu, out.at.gpu + 4 * N};
        store(&b, address(&b, half[~j & 1], n, 4), nir_iadd_imm(&b, load(&b, address(&b, half[j & 1], other, 4), 1, 32), 1));
        p[j] = program(&b, true);
    }
    for (int wait = 1; wait >= 0; wait--) {
        unsigned wrong = 0, rounds = dry ? 1 : 200;
        const char *fault = NULL;
        for (unsigned r = 0; r < rounds && !fault; r++) {
            uint32_t *o = out.at.cpu;
            for (unsigned i = 0; i < N; i++) o[i] = 100 * r, o[N + i] = ~0u;
            unsigned last = 0;
            fresh();
            for (unsigned j = 0; j < JOBS; j++) last = job(&p[j], N, wait ? last : 0);
            fault = go();
            for (unsigned i = 0; i < N && !dry; i++) if (o[i] != 100 * r + JOBS) { wrong++; break; }
        }
        if (wait && (fault || wrong)) bad = 1;
        say(!wait ? "info" : fault || wrong ? "WRONG" : dry ? "dry" : "ok", "%u chains of %u jobs%s: %u wrong %s", rounds, JOBS, wait ? ", each waits for the one before" : " that do not wait (should go wrong)", wrong, fault ? fault : "");
    }
}

static void q_fill(void) { /* a job that another one makes: its type and its size */
    start();
    nir_builder b = shader("filled");
    nir_def *n = thread(&b);
    store(&b, address(&b, out.at.gpu, n, 4), nir_iadd_imm(&b, n, 1));
    const struct mali_program p = program(&b, true);
    unsigned wrong = 0, rounds = dry ? 1 : 200;
    const char *fault = NULL;
    for (unsigned r = 0; r < rounds && !fault; r++) {
        const unsigned groups = 1 + r * 7 % 300;
        clean(), fresh();
        *(uint32_t *)in.at.cpu = groups;
        /* the job to fill in first, to know where it is; the chain has them the other way round */
        job(&p, GROUP, 0);
        uint32_t *const h = chain.last;
        const uint64_t at = chain.first;
        nir_builder f = shader("fill");
        nir_push_if(&f, nir_ieq_imm(&f, thread(&f), 0));
        store(&f, nir_imm_int64(&f, at + 32 + 8), load(&f, nir_imm_int64(&f, in.at.gpu), 1, 32)); /* Workgroup count X */
        store(&f, nir_imm_int64(&f, at + 16), nir_imm_int(&f, 2u << 16 | MALI_JOB_TYPE_COMPUTE << 1)); /* number 2, Type */
        nir_pop_if(&f, NULL);
        const struct mali_program filler = program(&f, true);
        h[4] = 2u << 16 | MALI_JOB_TYPE_NOT_STARTED << 1, h[5] = 1;
        fresh();
        NEED(mali_dispatch(&chain, &(struct mali_dispatch){.program = &filler, .tables = &tables, .words = words, .groups = {1, 1, 1}, .number = 1, .fills_next = true}) == MALI_ADDED);
        chain.last[6] = (uint32_t)at, chain.last[7] = at >> 32;
        fault = go();
        const uint32_t *o = out.at.cpu;
        for (unsigned i = 0; i < 300 * GROUP && !dry; i++) if (o[i] != (i < groups * GROUP ? i + 1 : 0xeeeeeeee)) { wrong++; break; }
    }
    if (fault || wrong) bad = 1;
    say(fault || wrong ? "WRONG" : dry ? "dry" : "ok", "%u dispatches whose size the GPU wrote: %u wrong %s", rounds, wrong, fault ? fault : "");
}

static void q_stacks(void) { /* which stacks are touched, of all the core numbers up to the highest */
    enum { BYTES = 256, THREADS = 1 << 18 };
    start();
    const struct memory m = gpu_memory(mali_stacks_size(&gpu, BYTES), 0);
    NEED(m.at.gpu);
    memset(m.at.cpu, 0x55, m.size), stacks = (struct mali_stacks){m.at.gpu, BYTES};
    nir_builder b = shader("stacks");
    b.shader->scratch_size = BYTES;
    nir_def *n = thread(&b);
    nir_variable *sum = nir_local_variable_create(b.impl, glsl_uint_type(), "sum"), *k = nir_local_variable_create(b.impl, glsl_uint_type(), "k");
    nir_store_var(&b, sum, nir_imm_int(&b, 0), 1);
    for (int pass = 0; pass < 2; pass++) {
        nir_store_var(&b, k, nir_imm_int(&b, 0), 1);
        nir_push_loop(&b);
        nir_def *i = nir_load_var(&b, k), *at = nir_ishl_imm(&b, nir_iand_imm(&b, nir_iadd(&b, i, n), BYTES / 4 - 1), 2);
        nir_break_if(&b, nir_uge_imm(&b, i, BYTES / 4));
        if (!pass) nir_store_scratch(&b, nir_iadd(&b, i, n), at, .align_mul = 4);
        else nir_store_var(&b, sum, nir_iadd(&b, nir_load_var(&b, sum), nir_load_scratch(&b, 1, 32, at, .align_mul = 4)), 1);
        nir_store_var(&b, k, nir_iadd_imm(&b, i, 1), 1);
        nir_pop_loop(&b, NULL);
    }
    store(&b, address(&b, out.at.gpu, n, 4), nir_load_var(&b, sum)); /* 64 n + 0 + ... + 63 */
    const struct mali_program p = program(&b, true);
    NEED(p.function->info.tls_size && p.function->info.tls_size <= BYTES);
    clean();
    EXPECT(run(&p, THREADS), THREADS, 64 * i + 2016, "%u threads with a stack", THREADS);
    const uint64_t one = m.size / gpu.core_range;
    char text[256] = "";
    uint64_t outside = 0;
    for (unsigned c = 0; c < gpu.core_range; c++) {
        const uint8_t *s = (const uint8_t *)m.at.cpu + c * one;
        uint64_t touched = 0;
        for (uint64_t i = 0; i < one; i += 16) touched += *(const uint32_t *)(s + i) != 0x55555555;
        if (touched) snprintf(text + strlen(text), sizeof(text) - strlen(text), " %u (%llu %%)", c, (unsigned long long)(touched * 1600 / one));
    }
    say("info", "of %u stack areas written:%s", gpu.core_range, text);
}

static double seconds(const struct mali_program *p, unsigned threads) { /* the best of some */
    double best = 1e9;
    for (int i = 0; i < 7; i++) {
        struct timespec a, z;
        clock_gettime(CLOCK_MONOTONIC, &a);
        const char *fault = run(p, threads);
        clock_gettime(CLOCK_MONOTONIC, &z);
        if (fault) { say("WRONG", "%s", fault), bad = 1; return 0; }
        const double s = z.tv_sec - a.tv_sec + (z.tv_nsec - a.tv_nsec) / 1e9;
        if (s < best) best = s;
    }
    return best;
}
static void q_speed(void) { /* loads by address and through a descriptor; the loop when all threads have the same texture */
    enum { TIMES = 256, THREADS = 1 << 18 };
    start();
    pan_pack((struct mali_buffer_packed *)tables.texture.cpu + 100, BUFFER, c) c.address = in.at.gpu, c.size = 1 << 16;
    *(uint32_t *)((uint8_t *)in.at.cpu + (1 << 17)) = picture(0, 32);
    static const char *const WHAT[] = {"vec4 by address", "vec4 through a descriptor", "one number by address", "one number through a descriptor", "texel, handle in the code", "texel, handle from memory, with the loop",
                                       "texel, handle from memory, without the loop"};
    for (unsigned way = 0; way < ARRAY_SIZE(WHAT); way++) {
        nir_builder b = shader("speed");
        const unsigned n = way < 2 ? 4 : 1;
        nir_variable *sum = nir_local_variable_create(b.impl, glsl_uint_type(), "sum"), *k = nir_local_variable_create(b.impl, glsl_uint_type(), "k");
        nir_def *me = thread(&b), *handle = way == 4 ? nir_imm_int(&b, MALI_HANDLE(0, 32)) : way > 4 ? load(&b, nir_imm_int64(&b, in.at.gpu + (1 << 17)), 1, 32) : NULL;
        nir_store_var(&b, sum, me, 1), nir_store_var(&b, k, nir_imm_int(&b, 0), 1);
        nir_push_loop(&b);
        nir_def *i = nir_load_var(&b, k);
        nir_break_if(&b, nir_uge_imm(&b, i, TIMES));
        nir_def *at = nir_iand_imm(&b, nir_iadd(&b, nir_imul_imm(&b, me, 16), nir_imul_imm(&b, i, 4096 + 16)), 0xfff0), *v;
        if (way >= 4) v = nir_txf(&b, nir_vec2(&b, nir_iand_imm(&b, nir_iadd(&b, i, me), 3), nir_iand_imm(&b, i, 3)), .lod = nir_imm_int(&b, 0), .texture_handle = handle,
                                  .sampler_handle = nir_imm_int(&b, MALI_HANDLE(MALI_TABLE_SAMPLER, 0)), .dim = GLSL_SAMPLER_DIM_2D, .dest_type = nir_type_uint32);
        else if (way % 2 == 0) v = load(&b, nir_iadd(&b, nir_imm_int64(&b, in.at.gpu), nir_u2u64(&b, at)), n, 32);
        else v = nir_load_ubo(&b, n, 32, nir_imm_int(&b, MALI_HANDLE(0, 100)), at, .align_mul = 16, .range = ~0u);
        nir_def *s = nir_load_var(&b, sum);
        for (unsigned c = 0; c < v->num_components; c++) s = nir_ixor(&b, s, nir_channel(&b, v, c));
        nir_store_var(&b, sum, s, 1), nir_store_var(&b, k, nir_iadd_imm(&b, i, 1), 1);
        nir_pop_loop(&b, NULL);
        store(&b, address(&b, out.at.gpu, nir_iand_imm(&b, me, 0xffff), 4), nir_load_var(&b, sum));
        const struct mali_program p = program(&b, way != 6);
        say("info", "%-46s %7.2f ms for %u million", WHAT[way], seconds(&p, THREADS) * 1e3, THREADS / 1024 * TIMES / 1024);
    }
}

static void q_gpu(void) {
    start();
    say("info", "%u cores, numbers up to %u; a core: %u threads, %u in a group, %u registers, %u tasks, %u stacks", gpu.cores, gpu.core_range - 1, gpu.threads, gpu.group_threads,
        gpu.registers, gpu.tasks, gpu.stacks);
}

static const struct { const char *name; void (*run)(void); const char *question; } ALL[] = { /* the kernel is opened in each process: one that fails leaves nothing behind */
    {"gpu", q_gpu, "what the registers say"},
    {"handles", q_handles, "a handle from a constant, a register, memory and nested memory, up to 2^20"},
    {"threads", q_threads, "each thread its own texture"},
    {"samplers", q_samplers, "samplers from memory"},
    {"nil", q_nil, "no texture there"},
    {"sink", q_sink, "an address with bit 63"},
    {"change", q_change, "a table entry that changed is seen by the next job"},
    {"write", q_write, "textures written through handles from memory"},
    {"wait", q_wait, "a dependency makes writes visible to other cores"},
    {"fill", q_fill, "a job fills in one that waits for it"},
    {"stacks", q_stacks, "stacks of cores that do not exist"},
    {"speed", q_speed, "plain loads and descriptors"},
};
int main(int argc, char **argv) {
    dry = getenv("NO_GPU") != NULL;
    glsl_type_singleton_init_or_ref();
    int wrong = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(ALL); i++) {
        bool wanted = argc < 2;
        for (int k = 1; k < argc; k++) wanted |= !strcmp(argv[k], ALL[i].name);
        if (!wanted) continue;
        printf("%s: %s\n", ALL[i].name, ALL[i].question), fflush(stdout);
        const pid_t pid = fork();
        if (!pid) { alarm(120), ALL[i].run(), exit(bad); }
        int status;
        waitpid(pid, &status, 0);
        if (WIFSIGNALED(status)) printf("  WRONG  died of signal %d\n", WTERMSIG(status));
        wrong += status != 0;
    }
    printf("%d of the questions have a wrong answer\n", wrong);
    return wrong != 0;
}
