/* SPDX-License-Identifier: MIT */
/* A compiled function gets its place in the GPU's memory */
#include <stdlib.h>
#include <string.h>

#include "pipelines.h"

enum { DESCRIPTORS = 4096 }; /* six programs, 31 attributes and 8 targets need about 1,500 bytes */

/* The handles in the shared structs, and here what keeps them */
struct samplers { struct g57m_sampler *of[2][MF_AIR_MAX_INLINE_SAMPLERS]; };
struct compute { struct g57m_compute_pipeline p; struct samplers samplers; };
struct render { struct g57m_render_pipeline p; struct samplers samplers; };

static struct mali_ptr no_more(void *context, uint32_t size, uint32_t *got) { return (void)context, (void)size, *got = 0, (struct mali_ptr){0}; }

static bool take(struct g57m_device *d, const struct mali_binary *b, struct g57m_piece *code, struct g57m_piece *descriptors, struct mali_pool pool[2]) {
    uint64_t bytes = 0;
    for (unsigned i = 0; i < b->functions; i++) bytes += ALIGN_POT((uint64_t)b->function[i].code.size, 128);
    if (bytes && !g57m_take(d, G57M_CODE, bytes, 4096, code)) return false;
    if (!g57m_take(d, G57M_TABLES, DESCRIPTORS, 64, descriptors)) return false;
    pool[0] = (struct mali_pool){.more = no_more, .at = {code->gpu, code->cpu}, .left = bytes};
    pool[1] = (struct mali_pool){.more = no_more, .at = {descriptors->gpu, descriptors->cpu}, .left = DESCRIPTORS};
    return true;
}
static struct g57m_slots slots(const struct mali_function *f) {
    return (struct g57m_slots){.buffer_read = f->uses.buffer_read, .buffer_written = f->uses.buffer_written, .texture_read = {f->uses.texture_read[0], f->uses.texture_read[1]},
                               .texture_written = {f->uses.texture_written[0], f->uses.texture_written[1]}, .samplers = f->uses.samplers & 0xffff, .threadgroup = f->air.tg_buffer_mask,
                               .argument_buffers = f->uses.argument_buffers};
}
/* Samplers that are written in the function's text */
static bool samplers(struct g57m_device *d, const struct mali_function *f, uint32_t *count, uint32_t handle[16], struct g57m_sampler *kept[16]) {
    _Static_assert(MF_AIR_MAX_INLINE_SAMPLERS <= 16, "sampler[16]");
    for (unsigned i = 0; i < f->air.inline_sampler_count; i++) {
        const struct mali_sampler s = mali_sampler_inline(f->air.inline_sampler_bits[i]);
        if (!(kept[i] = g57m_sampler_make(d, &s))) return false;
        handle[i] = kept[i]->handle, *count = i + 1;
    }
    return true;
}
static void gone(struct g57m_device *d, struct mali_binary *b, const struct g57m_piece *code, const struct g57m_piece *descriptors, struct samplers *s) {
    for (unsigned i = 0; i < 2 * MF_AIR_MAX_INLINE_SAMPLERS; i++) g57m_drop(s->of[i / MF_AIR_MAX_INLINE_SAMPLERS][i % MF_AIR_MAX_INLINE_SAMPLERS]);
    if (code->bytes) g57m_give(d, code);
    if (descriptors->bytes) g57m_give(d, descriptors);
    mali_binary_release(b);
}

static void compute_gone(struct g57m_object *o) {
    struct compute *const c = (struct compute *)o;
    gone(c->p.device, c->p.binary, &c->p.code, &c->p.descriptors, &c->samplers), free(c);
}
struct g57m_compute_pipeline *g57m_compute_pipeline_make(struct g57m_device *d, struct mali_binary *b, const uint32_t required[3]) {
    struct compute *const c = calloc(1, sizeof(*c));
    struct mali_pool pool[2];
    if (!c) return mali_binary_release(b), NULL;
    struct g57m_compute_pipeline *const p = &c->p;
    const struct mali_function *const f = b->function;
    g57m_object_init(&p->object, compute_gone), p->device = d, p->binary = b;
    if (!take(d, b, &p->code, &p->descriptors, pool) || !samplers(d, f, &p->inline_samplers, p->sampler, c->samplers.of[0]) || !mali_program_make(&p->program, &f[0], &pool[0], &pool[1]) ||
        (b->functions > 1 && !mali_program_make(&p->combined, &f[1], &pool[0], &pool[1]))) return g57m_drop(p), NULL;
    p->slots = slots(&f[0]);
    p->max_threads = b->max_threads, p->plain_threads = b->plain_threads;
    if (required) memcpy(p->required, required, sizeof(p->required));
    for (unsigned i = 0; i < b->functions; i++) p->stack = MAX2(p->stack, f[i].info.tls_size), p->threadgroup_bytes = MAX2(p->threadgroup_bytes, f[i].threadgroup_bytes);
    return p;
}

static void render_gone(struct g57m_object *o) {
    struct render *const r = (struct render *)o;
    gone(r->p.device, r->p.binary, &r->p.code, &r->p.descriptors, &r->samplers), free(r);
}
struct g57m_render_pipeline *g57m_render_pipeline_make(struct g57m_device *d, struct mali_binary *b, const struct mali_fixed *fixed, struct mali_pipeline_info *info) {
    struct render *const r = calloc(1, sizeof(*r));
    struct mali_pool pool[2];
    if (!r) return mali_binary_release(b), NULL;
    struct g57m_render_pipeline *const p = &r->p;
    g57m_object_init(&p->object, render_gone), p->device = d, p->binary = b;
    info->vertex = &b->function[0], info->fragment = &b->function[1], info->fixed = fixed;
    bool good = take(d, b, &p->code, &p->descriptors, pool) && mali_pipeline_make(&p->pipeline, info, &pool[0], &pool[1]);
    for (unsigned i = 0; i < 2 && good; i++) {
        good = samplers(d, &b->function[i], &p->inline_samplers[i], p->sampler[i], r->samplers.of[i]);
        p->slots[i] = slots(&b->function[i]), p->stack = MAX2(p->stack, b->function[i].info.tls_size);
    }
    if (!good) return g57m_drop(p), NULL;
    for (unsigned i = 0; i < p->pipeline.buffers; i++) p->vertex_buffers |= 1u << p->pipeline.buffer[i];
    p->samples = MAX2(fixed->samples, 1);
    return p;
}
