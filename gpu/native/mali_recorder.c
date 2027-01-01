/* SPDX-License-Identifier: MIT */
/* The order between an encoder's jobs, and dispatches as Metal has them. */
#include "mali_recorder.h"

#include <string.h>

#include "mali_jobs_private.h"

/* Above it concurrent dispatches wait for the ones before, so that they don't take ever more threadgroup memory */
enum { MOST_SHARED = 64 << 20 };

bool mali_recorder_stack(struct mali_recorder *r, uint32_t need) {
    struct mali_chain *const c = &r->chain;
    if (need <= c->stacks.bytes) return true;
    const uint32_t bytes = util_next_power_of_two(MAX2(need, 16));
    const uint64_t size = mali_stacks_size(c->gpu, bytes);
    const uint64_t gpu = size <= UINT32_MAX ? mali_take(c->local, size, 4096).gpu : 0;
    if (!gpu) return r->failed = true, false;
    c->stacks = (struct mali_stacks){gpu, bytes};
    memset(c->storage, 0, sizeof(c->storage));
    return true;
}

static uint32_t waiting(const struct mali_recorder *r) { return r->open ? r->number - r->open : 0; } /* jobs that nothing waits for yet */

/* One job that is done when all up to now are: a row of null jobs, since each can only wait for two */
static bool settle(struct mali_recorder *r) {
    const unsigned end = r->number;
    if (!r->open) return true;
    r->barrier = r->open;
    for (unsigned n = r->open + 1; n < end; n++) {
        const struct mali_ptr job = MALI_TAKE(r->chain.pool, JOB_HEADER);
        if (!job.gpu) return r->failed = true, false;
        mali_add(&r->chain, job, MALI_JOB_TYPE_NULL, r->number, (const unsigned[2]){r->barrier, n}, false);
        r->barrier = r->number++;
    }
    r->open = 0, r->shared_used = 0;
    return true;
}
void mali_recorder_barrier(struct mali_recorder *r) {
    if (r->full || r->failed) return;
    if (r->number + waiting(r) > r->number_end) r->full = true; /* what comes next goes to a unit that waits for this one */
    else settle(r);
}

/* 'bytes' of threadgroup memory that no job which could run at the same time has. 0: no memory */
static uint64_t shared(struct mali_recorder *r, uint64_t bytes) {
    if (r->shared_used + bytes > r->shared_bytes && r->shared_used && r->shared_bytes >= MOST_SHARED && !settle(r)) return 0;
    if (r->shared_used + bytes > r->shared_bytes) {
        const uint64_t size = MAX2(bytes, r->shared_used ? 2 * r->shared_bytes : 0);
        r->shared = mali_take(r->chain.local, size, 4096), r->shared_bytes = size, r->shared_used = 0;
        if (!r->shared.gpu) return r->shared_bytes = 0, r->failed = true, 0;
    }
    return r->shared_used += bytes, r->shared.gpu + r->shared_used - bytes;
}

/* The groups of a grid that have the same size */
struct part { uint32_t groups[3], group[3], first[3]; };
static unsigned cut(const uint32_t grid[3], const uint32_t group[3], struct part part[8]) {
    unsigned n = 0;
    for (unsigned k = 0; k < 8; k++) { /* bit i: the edge along axis i */
        struct part p;
        bool any = true;
        for (unsigned i = 0; i < 3; i++) {
            const uint32_t whole = grid[i] / group[i], rest = grid[i] % group[i];
            const bool edge = k >> i & 1;
            p.groups[i] = edge ? rest != 0 : whole, p.group[i] = edge ? rest : group[i], p.first[i] = edge ? whole : 0;
            any &= p.groups[i] != 0;
        }
        if (any) part[n++] = p;
    }
    return n;
}

/* Before an indirect dispatch: the job that fills it in. 'to' is for it, and written when the dispatch is there */
static bool help(struct mali_recorder *r, const struct mali_compute *d, struct mali_ptr *to) {
    uint32_t words[MALI_WORDS + 1] = {0};
    if (!d->helper || !(*to = mali_take(r->chain.descriptors, sizeof(struct mali_fill_dispatch), 16)).gpu) return false;
    memcpy(&words[MALI_WORD_BUFFER], &to->gpu, 8);
    return mali_dispatch(&r->chain, &(struct mali_dispatch){.program = d->helper, .tables = d->tables, .words = words, .groups = {1, 1, 1}, .number = r->number++,
                                                            .after = {r->barrier}, .fills_next = true}) == MALI_ADDED;
}
static void describe(const struct mali_gpu *gpu, const struct mali_compute *d, const struct mali_function *f, const struct mali_compute_job *job, struct mali_ptr to) {
    const uint32_t threads = f->group[0] ? f->group[0] * f->group[1] * f->group[2] : d->group[0] * d->group[1] * d->group[2], *const header = job->job.cpu;
    struct mali_fill_dispatch fill = {.arguments = d->indirect, .job = job->job.gpu, .registers = job->registers, .header = header[4] | MALI_JOB_TYPE_COMPUTE << 1,
                                      .nothing = header[4] | MALI_JOB_TYPE_NULL << 1, .fit = mali_task_fit(gpu, f, threads), .cores = gpu->cores};
    memcpy(fill.group, d->group, 12);
    memset(fill.place, 255, sizeof(fill.place));
    for (unsigned i = 0; i < f->bindings.registers; i++) {
        const unsigned groups = f->bindings.in_register[i] - (MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_GROUPS), threads_ = f->bindings.in_register[i] - (MALI_WORD_PARAMETER + MF_AIR_GRID_PARAM_OFF / 4);
        if (groups < 3) fill.place[groups] = i;
        if (threads_ < 3) fill.place[3 + threads_] = i;
    }
    memcpy(to.cpu, &fill, sizeof(fill));
}

bool mali_record_compute(struct mali_recorder *r, const struct mali_compute *d) {
    if (r->failed || r->full) return false;
    struct part part[8];
    unsigned parts = 1;
    uint32_t *const system = d->words + MALI_WORD_SYSTEM, groups[3], grid[3];
    for (unsigned i = 0; i < 3; i++) {
        if (!d->group[i]) return true;
        groups[i] = d->indirect ? 1 : d->grid ? DIV_ROUND_UP((uint64_t)d->grid[i], d->group[i]) : d->groups[i];
        if (!groups[i]) return true;
        grid[i] = d->grid ? d->grid[i] : groups[i] * d->group[i];
    }
    if (!d->program->descriptor) return true;
    if (d->grid && !d->indirect) parts = cut(d->grid, d->group, part);
    else memcpy(part[0].groups, groups, 12), memcpy(part[0].group, d->group, 12), memset(part[0].first, 0, 12);

    if (r->chain.jobs >= MALI_CHAIN_JOBS || r->number + 2 * waiting(r) + (d->indirect != 0) + parts > r->number_end) return r->full = true, false;
    if (!r->concurrent && !settle(r)) return false;
    mali_words_grid(d->words, groups, d->group, grid);
    uint32_t bytes = d->own_bytes;
    for (unsigned i = 0; i < 31; i++) d->words[MALI_WORD_THREADGROUP + i] = bytes, bytes += align(d->threadgroup[i], 16);

    /* threadgroup memory first, since it can make everything wait for what was before */
    const struct mali_program *program[8];
    struct mali_local local[8];
    uint64_t size[8], all = 0;
    for (unsigned p = 0; p < parts; p++) {
        const uint32_t threads = part[p].group[0] * part[p].group[1] * part[p].group[2];
        program[p] = d->plain_threads && threads > d->plain_threads ? d->combined : d->program;
        if (!program[p]) return r->failed = true, false; /* more threads than the pipeline allows: the caller has looked at that */
        const struct mali_function *const f = program[p]->function;
        size[p] = !f->info.wls_size ? 0 : mali_local_size(r->chain.gpu, MAX2(bytes, f->info.wls_size), f->group[0] ? f->group[0] * f->group[1] * f->group[2] : threads,
                                                          d->indirect ? NULL : part[p].groups, parts, &local[p]);
        all += size[p];
    }
    uint64_t at = all ? shared(r, all) : 0;
    if (all && !at) return false;

    struct mali_ptr fill = {0};
    if (d->indirect && !help(r, d, &fill)) return r->failed = true, false;
    const unsigned first = r->number, after = d->indirect ? first - 1 : r->barrier;
    for (unsigned p = 0; p < parts; p++) {
        struct mali_compute_job job;
        for (unsigned i = 0; i < 3; i++) system[4 * MALI_SYSTEM_GROUP_SIZE + i] = part[p].group[i], system[4 * MALI_SYSTEM_FIRST_GROUP + i] = part[p].first[i];
        system[4 * MALI_SYSTEM_GROUP_SIZE + 3] = part[p].group[0] * part[p].group[1] * part[p].group[2];
        local[p].gpu = at, at += size[p];
        struct mali_dispatch one = {.program = program[p], .tables = d->tables, .words = d->words, .local = size[p] ? &local[p] : NULL, .number = r->number++, .after = {after}};
        memcpy(one.groups, part[p].groups, 12), memcpy(one.group, part[p].group, 12);
        if (mali_dispatch_job(&r->chain, &one, d->indirect, &job) != MALI_ADDED) return r->failed = true, false;
        if (d->indirect) describe(r->chain.gpu, d, program[p]->function, &job, fill);
    }
    if (!r->open) r->open = first;
    return true;
}

void mali_recorder_join(struct mali_recorder *a, const struct mali_recorder *b) {
    a->failed |= b->failed, a->geometry += b->geometry;
    if (!b->chain.first) return;
    if (a->chain.last) a->chain.last[6] = (uint32_t)b->chain.first, a->chain.last[7] = b->chain.first >> 32; /* the word 'Next' */
    else a->chain.first = b->chain.first;
    a->chain.last = b->chain.last, a->chain.jobs += b->chain.jobs;
}
