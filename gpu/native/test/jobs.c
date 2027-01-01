/* SPDX-License-Identifier: MIT */
/* Looks at chains through the CPU's addresses. Not the job check: that knows what the hardware wants, and this what the driver has promised */
#include "kernel.h"

#include <stdio.h>

#include "genxml/gen_macros.h"

static const struct memory *find(const struct memory *all, unsigned count, uint64_t at) {
    for (unsigned i = 0; i < count; i++)
        if (at - all[i].at.gpu < all[i].size) return &all[i];
    return NULL;
}
static const void *cpu(const struct memory *all, unsigned count, uint64_t at) {
    const struct memory *m = find(all, count, at);
    return m && m->at.cpu ? (const uint8_t *)m->at.cpu + (at - m->at.gpu) : NULL;
}

const char *jobs_fault(const struct memory *all, unsigned count, uint64_t chain) {
    static char text[128];
    for (unsigned n = 1; chain; n++) {
        const uint32_t *h = cpu(all, count, chain);
        if (!h) return "a job is not in memory";
        if ((h[0] & 0xff) != 1) { /* 1: done */
            snprintf(text, sizeof(text), "job %u: status %#x at %#llx", n, h[0], (unsigned long long)h[3] << 32 | h[2]);
            return text;
        }
        chain = (uint64_t)h[7] << 32 | h[6];
    }
    return NULL;
}

struct places { const struct memory *all; unsigned count, job; char text[128]; };
/* 'flags': the kind it has to be. No address is right */
static bool in(struct places *p, const char *what, uint64_t at, unsigned flags) {
    const struct memory *const m = at ? find(p->all, p->count, at) : NULL;
    if (!at || (m && (m->flags & (MEMORY_READ | MEMORY_CODE)) == flags)) return true;
    snprintf(p->text, sizeof(p->text), "job %u: its %s at %#llx is in the wrong kind of memory", p->job, what, (unsigned long long)at);
    return false;
}
/* 'by_helper': a job before it writes the constants */
static bool shader(struct places *p, const struct MALI_SHADER_ENVIRONMENT *e, bool by_helper) {
    if (!in(p, "table of resources", e->resources & ~63ull, MEMORY_READ) || !in(p, "constants", e->fau, by_helper ? 0 : MEMORY_READ) || !in(p, "storage", e->thread_storage, MEMORY_READ) ||
        !in(p, "program", e->shader, MEMORY_READ)) return false;
    if (!e->shader) return true;
    pan_unpack((const struct mali_shader_program_packed *)cpu(p->all, p->count, e->shader), SHADER_PROGRAM, s);
    return in(p, "code", s.binary, MEMORY_CODE);
}
static bool draw(struct places *p, const void *job) {
    pan_section_unpack(job, MALLOC_VERTEX_JOB, TILER, tiler);
    pan_section_unpack(job, MALLOC_VERTEX_JOB, PRIMITIVE, primitive);
    pan_section_unpack(job, MALLOC_VERTEX_JOB, DRAW, d);
    pan_section_unpack(job, MALLOC_VERTEX_JOB, POSITION, position);
    pan_section_unpack(job, MALLOC_VERTEX_JOB, VARYING, varying);
    const bool by_helper = !primitive.index_count; /* an indirect draw */
    if (!tiler.address) return shader(p, &position, by_helper); /* not rasterized: only the vertex function runs */
    if (!in(p, "tiler", tiler.address, 0)) return false;
    pan_unpack((const struct mali_tiler_context_packed *)cpu(p->all, p->count, tiler.address), TILER_CONTEXT, context);
    return in(p, "tiler's heap", context.heap, 0) && in(p, "depth and stencil", d.depth_stencil, MEMORY_READ) && in(p, "blending", d.blend & ~15ull, MEMORY_READ) &&
           shader(p, &d.shader, false) && shader(p, &position, by_helper) && shader(p, &varying, by_helper);
}
const char *jobs_places(const struct memory *all, unsigned count, uint64_t chain) {
    static struct places p;
    p = (struct places){.all = all, .count = count};
    while (chain) {
        p.job++;
        const void *const job = cpu(all, count, chain);
        if (!job) return "a job is not in memory";
        if (!in(&p, "header", chain, 0)) return p.text;
        pan_unpack((const struct mali_job_header_packed *)job, JOB_HEADER, h);
        bool good = true;
        if (h.type == MALI_JOB_TYPE_COMPUTE) {
            pan_section_unpack(job, COMPUTE_JOB, PAYLOAD, c);
            good = shader(&p, &c.compute, false);
        } else if (h.type == MALI_JOB_TYPE_MALLOC_VERTEX) {
            good = draw(&p, job);
        } else if (h.type == MALI_JOB_TYPE_FRAGMENT) {
            pan_section_unpack(job, FRAGMENT_JOB, PAYLOAD, f);
            good = in(&p, "framebuffer", f.framebuffer & ~63ull, MEMORY_READ);
        }
        if (!good) return p.text;
        chain = h.next;
    }
    return NULL;
}
