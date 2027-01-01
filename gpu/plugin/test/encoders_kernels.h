/* SPDX-License-Identifier: MIT */
/* Kernels for the tests of encoders/, and a GPU for them: in front of each chain comes a job of fake_g57.h's kind, which runs the chain's kernels by
 * native_on_cpu.h, on the GPU's thread and with the GPU's view of memory. So a use, a range or a wait that the encoder has forgotten gives wrong numbers. */
#pragma once
#pragma clang diagnostic ignored "-Wunused-function"
#include <pthread.h>

#include "check.h"
#include "commands/commands.h"
#include "fake_g57.h"
#include "g57m_objc.h"
#include "g57m_pipeline.h"
#include "mali_builtin.h"
#define CPU_AT
#include "native_on_cpu.h"

/* ---- running ---- */

static void *(*gpu_at)(uint64_t gpu, uint64_t bytes, bool writes);
static void *cpu_at(uint64_t gpu, uint64_t bytes) {
    static uint64_t scratch[8][256];
    static unsigned next;
    const uint64_t left = G57_PAGE - gpu % G57_PAGE;
    if (bytes <= left) return gpu_at(gpu, bytes, cpu_writes);
    const void *const a = cpu_writes ? NULL : gpu_at(gpu, left, false), *const b = a && bytes <= sizeof(scratch[0]) ? gpu_at(gpu + left, bytes - left, false) : NULL; /* over two pages: only to read */
    if (!a || !b) return NULL;
    uint8_t *const to = (uint8_t *)scratch[next++ % 8];
    return memcpy(to, a, left), memcpy(to + left, b, bytes - left), to;
}
static _Atomic unsigned chains_run;
/* What becomes of draws: nothing, or what a test does here. On the GPU's thread, one chain at a time */
static void (*on_draw)(uint32_t type, uint64_t gpu, void *job);
static void run_chain(uint64_t argument, void *(*at)(uint64_t gpu, uint64_t bytes, bool writes)) {
    static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&one);
    gpu_at = at;
    const char *const fault = cpu_run(argument, on_draw);
    CHECK(!fault, "the GPU: %s", fault);
    atomic_fetch_add(&chains_run, 1);
    pthread_mutex_unlock(&one);
}
/* Before the commit, when all encoders have ended */
static void run_on_cpu(struct g57m_commands *c) {
    for (uint32_t i = 0; i < c->unit.count; i++) {
        struct g57m_part_unit *const u = &VEC(c->unit, struct g57m_part_unit)[i];
        if (!u->item.first) continue;
        const struct mali_ptr p = mali_take(&g57m_commands_blocks(c, G57M_JOBS)->pool, 128, 128);
        if (!p.gpu) abort();
        uint32_t *const w = memset(p.cpu, 0, 128);
        const fake_g57_job job = run_chain;
        w[4] = 127 << 1, memcpy(w + 6, &u->item.first, 8), memcpy(w + 8, &job, 8), memcpy(w + 10, &u->item.first, 8);
        u->item.first = p.gpu;
    }
}

/* ---- pipelines ---- */

static struct g57m_blocks kernel_code, kernel_tables;
static void pipeline_gone(struct g57m_object *o) { free(o); }
/* 'nir' is gone afterwards */
static struct g57m_compute_pipeline *pipeline_of(struct g57m_device *d, nir_shader *nir) {
    struct g57m_compute_pipeline *const p = calloc(1, sizeof(*p));
    struct mali_function *const f = calloc(1, sizeof(*f));
    char err[400];
    nir_shader *const kept = cpu_keep(nir);
    if (!mali_builtin_compile(nir, f, err, sizeof(err))) fprintf(stderr, "%s\n", err), abort();
    if (!mali_program_make(&p->program, f, &kernel_code.pool, &kernel_tables.pool)) abort();
    cpu_add(&p->program, kept);
    g57m_object_init(&p->object, pipeline_gone), p->device = d;
    p->slots = (struct g57m_slots){.buffer_read = f->uses.buffer_read, .buffer_written = f->uses.buffer_written, .texture_read = {f->uses.texture_read[0], f->uses.texture_read[1]},
                                   .texture_written = {f->uses.texture_written[0], f->uses.texture_written[1]}, .argument_buffers = f->uses.argument_buffers};
    p->max_threads = p->plain_threads = 512, p->stack = f->info.tls_size, p->threadgroup_bytes = f->threadgroup_bytes;
    return p;
}
/* In place of pipelines/: the driver's own kernels, run in the same way */
struct g57m_pipelines { pthread_mutex_t lock; struct { const char *name; uint32_t parameter; struct g57m_compute_pipeline *p; } made[16]; unsigned count; };
bool g57m_pipelines_open(struct g57m_device *d, const char *folder) {
    glsl_type_singleton_init_or_ref();
    cpu_gpu = *g57m_gpu(d);
    g57m_blocks_open(&kernel_code, d, G57M_CODE), g57m_blocks_open(&kernel_tables, d, G57M_TABLES);
    d->pipelines = calloc(1, sizeof(*d->pipelines)), pthread_mutex_init(&d->pipelines->lock, NULL);
    return true;
}
void g57m_pipelines_close(struct g57m_device *d) {
    for (unsigned i = 0; i < d->pipelines->count; i++) g57m_drop(d->pipelines->made[i].p);
    g57m_blocks_give_now(&kernel_code), g57m_blocks_give_now(&kernel_tables);
    free(d->pipelines), d->pipelines = NULL;
}
const struct g57m_compute_pipeline *g57m_builtin(struct g57m_device *d, const struct g57m_builtin *b, const void *parameter) {
    struct g57m_pipelines *const all = d->pipelines;
    const uint32_t key = parameter ? *(const uint32_t *)parameter : 0;
    unsigned i;
    pthread_mutex_lock(&all->lock);
    for (i = 0; i < all->count && (strcmp(all->made[i].name, b->name) || all->made[i].parameter != key); i++) {}
    if (i == all->count) all->made[all->count].name = b->name, all->made[i].parameter = key, all->made[i].p = pipeline_of(d, b->make(parameter)), all->count++;
    const struct g57m_compute_pipeline *const p = all->made[i].p;
    return pthread_mutex_unlock(&all->lock), p;
}

/* ---- kernels ---- */

static nir_builder kernel(const char *name) {
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, mf_nir_options(NULL), "%s", name);
    return b.shader->info.workgroup_size_variable = true, b;
}
static nir_def *slot(nir_builder *b, unsigned n) { return nir_load_push_constant(b, 1, 64, nir_imm_int(b, 0), .base = 8 * n, .range = 8); }
static nir_def *word_of(nir_builder *b, nir_def *at, nir_def *i) { return nir_iadd(b, at, nir_ishl_imm(b, nir_u2u64(b, i), 2)); }
static nir_def *get(nir_builder *b, nir_def *at) { return nir_load_global(b, 1, 32, at, .align_mul = 4); }
static void put(nir_builder *b, nir_def *at, nir_def *v) { nir_store_global(b, v, at, .align_mul = 4); }
static nir_def *thread(nir_builder *b) { return nir_channel(b, nir_load_global_invocation_id(b, 32), 0); }
/* buffer 0 [i] = 3 * buffer 0 [i] + buffer 1 [0]: only right in the right order */
static nir_shader *k_step(void) {
    nir_builder b = kernel("step");
    nir_def *const mine = word_of(&b, slot(&b, 0), thread(&b));
    put(&b, mine, nir_iadd(&b, nir_imul_imm(&b, get(&b, mine), 3), get(&b, slot(&b, 1))));
    return b.shader;
}
/* buffer 1 [i] = buffer 0 [i] + 1: the other way round */
static nir_shader *k_next(void) {
    nir_builder b = kernel("next");
    put(&b, word_of(&b, slot(&b, 1), thread(&b)), nir_iadd_imm(&b, get(&b, word_of(&b, slot(&b, 0), thread(&b))), 1));
    return b.shader;
}
/* An address in buffer 0, and there [i] += 1 + [i + 256] */
static nir_shader *k_through(void) {
    nir_builder b = kernel("through");
    nir_def *const at = word_of(&b, nir_load_global(&b, 1, 64, slot(&b, 0), .align_mul = 8), thread(&b));
    put(&b, at, nir_iadd_imm(&b, nir_iadd(&b, get(&b, at), get(&b, nir_iadd_imm(&b, at, 1024))), 1));
    return b.shader;
}
/* buffer 0 = what stands for texture 0 with sampler 0, texture 127 with sampler 15, and texture 0 with the function's own sampler 2: the CPU's texels are handles */
static nir_shader *k_handles(void) {
    nir_builder b = kernel("handles");
    static const uint8_t AT[3][2] = {{0, 0}, {127, 15}, {0, 18}};
    for (unsigned i = 0; i < 3; i++) {
        nir_def *const v = nir_build_tex(&b, nir_texop_txl, .coord = nir_imm_vec2(&b, 0.5, 0.5), .texture_index = AT[i][0], .sampler_index = AT[i][1], .lod = nir_imm_float(&b, 0), .dim = GLSL_SAMPLER_DIM_2D, .dest_type = nir_type_uint32);
        for (unsigned k = 0; k < 2; k++) put(&b, nir_iadd_imm(&b, slot(&b, 0), 8 * i + 4 * k), nir_channel(&b, v, k));
    }
    return b.shader;
}
/* Threads of a group pass numbers on through two threadgroup arguments: buffer 0 [i] = 5 * (the next one's number in the grid) */
static nir_shader *k_team(void) {
    nir_builder b = kernel("team");
    nir_def *const g = thread(&b), *const l = nir_channel(&b, nir_load_local_invocation_id(&b), 0), *const n = nir_channel(&b, nir_load_workgroup_size(&b), 0);
    nir_def *const next = nir_umod(&b, nir_iadd_imm(&b, l, 1), n), *arg[2], *sum = nir_imm_int(&b, 0);
    b.shader->info.shared_size = 16;
    for (unsigned k = 0; k < 2; k++) {
        arg[k] = nir_load_ubo(&b, 1, 32, nir_imm_int(&b, MF_AIR_IB_PARAM_UBO), nir_imm_int(&b, MF_AIR_TG_PARAM_OFF + 4 * (k ? 30 : 0)), .align_mul = 4, .range = ~0u);
        nir_store_shared(&b, nir_imul_imm(&b, g, 2 + k), nir_iadd(&b, arg[k], nir_ishl_imm(&b, l, 2)), .align_mul = 4);
    }
    nir_barrier(&b, .execution_scope = SCOPE_WORKGROUP, .memory_scope = SCOPE_WORKGROUP, .memory_semantics = NIR_MEMORY_ACQ_REL, .memory_modes = nir_var_mem_shared);
    for (unsigned k = 0; k < 2; k++) sum = nir_iadd(&b, sum, nir_load_shared(&b, 1, 32, nir_iadd(&b, arg[k], nir_ishl_imm(&b, next, 2)), .align_mul = 4));
    put(&b, word_of(&b, slot(&b, 0), g), sum);
    return b.shader;
}

/* What a program has as a pipeline */
@interface EncodersTestPipeline : NSObject {
@public
    struct g57m_compute_pipeline *p;
}
@end
@implementation EncodersTestPipeline
- (const struct g57m_compute_pipeline *)astroComputePipeline { return p; }
- (void)dealloc { g57m_drop(p), [super dealloc]; }
@end
static EncodersTestPipeline *pipeline_object(id device, nir_shader *nir) {
    EncodersTestPipeline *const o = [EncodersTestPipeline new];
    return o->p = pipeline_of(astro_device(device), nir), o;
}
