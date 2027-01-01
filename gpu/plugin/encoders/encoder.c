/* SPDX-License-Identifier: MIT */
#include "encoder.h"

#include <stdlib.h>
#include <string.h>

#include "pan_samples.h"

/* ---- what belongs to the device ---- */

enum { HEAP_BYTES = 512 << 20, HEAP_ALIGN = 2 << 20 };

bool g57m_encoding_open(struct g57m_device *d) {
    struct g57m_encoding *const e = calloc(1, sizeof(*e));
    const struct g57_info *const i = d->info;
    if (!e) return false;
    if (!g57m_take(d, G57M_TABLES, pan_sample_positions_buffer_size(), 64, &e->positions)) return free(e), false;
    pan_upload_sample_positions(e->positions.cpu);
    /* a register that says 0 has nothing to say: Mesa's values for this generation */
    const uint32_t threads = i->threads ? i->threads : 512, registers = i->thread_features & 0xffff, tasks = i->thread_features >> 24;
    e->gpu = (struct mali_gpu){
        .cores = (uint32_t)__builtin_popcount(i->cores), .core_range = i->cores ? 32u - (uint32_t)__builtin_clz(i->cores) : 0, .threads = threads,
        .group_threads = i->group_threads ? i->group_threads : threads, .registers = registers ? registers : 32 * threads, .tasks = tasks ? tasks : 1,
        .stacks = i->stacks ? i->stacks : threads, .tiler_levels = i->tiler_features >> 8 & 15, .sample_positions = e->positions.gpu,
    };
    g57m_blocks_open(&e->code, d, G57M_CODE), g57m_blocks_open(&e->descriptors, d, G57M_TABLES);
    e->frame.code = &e->code.pool, e->frame.descriptors = &e->descriptors.pool;
    pthread_mutex_init(&e->lock, NULL), pthread_mutex_init(&e->frame.lock, NULL);
    return d->encoding = e, true;
}
void g57m_encoding_close(struct g57m_device *d) {
    struct g57m_encoding *const e = d->encoding;
    if (!e) return;
    for (unsigned i = 0; i < 3; i++) {
        if (!e->heap[i].gpu) continue;
        g57k_free(d->kernel, e->heap[i].handle);
        g57m_give_addresses(d, e->heap[i].gpu, e->heap[i].size);
    }
    g57m_drop(e->stacks);
    mali_frame_shaders_free(&e->frame);
    g57m_blocks_give_now(&e->code), g57m_blocks_give_now(&e->descriptors), g57m_give_now(d, &e->positions);
    pthread_mutex_destroy(&e->lock), pthread_mutex_destroy(&e->frame.lock);
    free(e), d->encoding = NULL;
}
const struct mali_gpu *g57m_gpu(struct g57m_device *d) { return &d->encoding->gpu; }

static void stacks_gone(struct g57m_object *o) {
    struct g57m_stacks *const s = (struct g57m_stacks *)o;
    g57m_give(s->device, &s->piece);
    free(s);
}
/* All jobs of a device can have the same: a thread's place in it follows from its core and its number there */
struct g57m_stacks *g57m_stacks(struct g57m_device *d, uint32_t bytes) {
    struct g57m_encoding *const e = d->encoding;
    struct g57m_stacks *old = NULL, *s;
    pthread_mutex_lock(&e->lock);
    if (!(s = e->stacks) || s->bytes < bytes) {
        uint32_t size = 1024;
        while (size < bytes && size < 1u << 31) size *= 2;
        if ((s = calloc(1, sizeof(*s))) && !g57m_take(d, G57M_LOCAL, mali_stacks_size(&e->gpu, size), 4096, &s->piece)) free(s), s = NULL;
        if (s) g57m_object_init(&s->object, stacks_gone), s->device = d, s->bytes = size, old = e->stacks, e->stacks = s;
    }
    g57m_keep(s);
    pthread_mutex_unlock(&e->lock);
    g57m_drop(old);
    return s;
}

bool g57e_heap(struct g57m_device *d, enum g57_priority priority, struct mali_heap *to) {
    struct g57m_encoding *const e = d->encoding;
    struct mali_heap *const h = &e->heap[priority];
    pthread_mutex_lock(&e->lock);
    if (!h->gpu) {
        uint64_t at;
        uint32_t handle;
        if (g57m_take_addresses(d, HEAP_BYTES, HEAP_ALIGN, &at)) {
            if (g57k_heap(d->kernel, at, HEAP_BYTES, &handle) == G57K_OK) *h = (struct mali_heap){at, HEAP_BYTES, handle};
            else g57m_give_addresses(d, at, HEAP_BYTES);
        }
    }
    *to = *h;
    pthread_mutex_unlock(&e->lock);
    return to->gpu;
}

/* ---- an encoder ---- */

static const char NO_MEMORY[] = "no memory to encode";

/* Empty, with the pools and stacks that it has */
void g57e_fresh(struct g57e_encoder *e) {
    const struct mali_chain old = e->recorder.chain;
    e->recorder = (struct mali_recorder){
        .chain = {.gpu = old.gpu, .pool = old.pool, .descriptors = old.descriptors, .local = old.local, .stacks = old.stacks, .frame = old.frame},
        .number = 1, .number_end = MALI_NUMBERS + 1, .concurrent = e->concurrent,
    };
}
void g57e_begin(struct g57e_encoder *e, struct g57m_commands *c, uint32_t number, bool concurrent) {
    struct g57m_device *const d = g57m_commands_device(c);
    *e = (struct g57e_encoder){.device = d, .commands = c, .number = number, .concurrent = concurrent};
    e->recorder.chain = (struct mali_chain){
        .gpu = g57m_gpu(d), .pool = &g57m_commands_blocks(c, G57M_JOBS)->pool, .descriptors = &g57m_commands_blocks(c, G57M_TABLES)->pool,
        .local = &g57m_commands_blocks(c, G57M_LOCAL)->pool, .frame = &d->encoding->frame,
    };
    g57e_fresh(e);
}
void g57e_fail(struct g57e_encoder *e, enum g57m_error error, const char *why) {
    if (!e->failed) g57m_commands_fail(e->commands, error, why);
    e->failed = true;
}
static bool no_memory(struct g57e_encoder *e) { return g57e_fail(e, G57M_NO_MEMORY, NO_MEMORY), false; }

bool g57e_stack(struct g57e_encoder *e, uint32_t bytes) {
    struct mali_chain *const c = &e->recorder.chain;
    if (e->failed) return false;
    if (bytes <= c->stacks.bytes) return true;
    struct g57m_stacks *const s = g57m_stacks(e->device, bytes);
    const bool good = s && g57m_commands_keep(e->commands, s);
    if (good) c->stacks = (struct mali_stacks){s->piece.gpu, s->bytes}, memset(c->storage, 0, sizeof(c->storage));
    g57m_drop(s);
    return good || no_memory(e);
}

/* ---- what it uses ---- */

static uint32_t place(const struct g57e_uses *u, const struct g57m_resource *r, bool residency) {
    uint32_t k = (uint32_t)((((uintptr_t)r >> 4) + residency) * 0x9e3779b97f4a7c15ull >> 32) & (u->places - 1);
    for (; u->place[k]; k = (k + 1) & (u->places - 1)) {
        const struct g57m_use *const old = &u->use[u->place[k] - 1];
        if (old->resource == r && old->residency == residency) break;
    }
    return k;
}
static bool room_for_use(struct g57e_uses *u) {
    if (u->count < u->room) return true;
    const uint32_t room = u->room ? u->room * 2 : 32;
    struct g57m_use *const use = realloc(u->use, room * sizeof(*use));
    if (!use) return false;
    u->use = use, u->room = room;
    uint32_t *const at = calloc(room * 2, sizeof(*at));
    if (!at) return u->room = u->count, false;
    free(u->place), u->place = at, u->places = room * 2;
    for (uint32_t i = 0; i < u->count; i++) at[place(u, use[i].resource, use[i].residency)] = i + 1;
    return true;
}
void g57e_use(struct g57e_encoder *e, struct g57m_resource *r, uint32_t access, uint64_t offset, uint64_t bytes, bool residency) {
    struct g57e_uses *const u = &e->uses;
    if (!r || e->failed) return;
    if (!room_for_use(u)) { no_memory(e); return; }
    const uint32_t k = place(u, r, residency);
    if (!u->place[k]) {
        u->use[u->count++] = (struct g57m_use){r, access, residency, offset, bytes}, u->place[k] = u->count;
        return;
    }
    struct g57m_use *const old = &u->use[u->place[k] - 1];
    const uint64_t from = offset < old->offset ? offset : old->offset, end = offset + bytes, old_end = old->offset + old->bytes;
    old->bytes = !bytes || !old->bytes ? 0 : (end > old_end ? end : old_end) - from;
    old->offset = from, old->access |= access;
}
void g57e_fence(struct g57e_encoder *e, struct g57m_fence *f, bool update) {
    if (!f || e->failed) return;
    for (uint32_t i = 0; i < e->fences; i++)
        if (e->fence[i].fence == f && e->fence[i].update == update) return;
    if (e->fences == e->fence_room) {
        const uint32_t room = e->fence_room ? e->fence_room * 2 : 4;
        struct g57m_fence_use *const all = realloc(e->fence, room * sizeof(*all));
        if (!all) { no_memory(e); return; }
        e->fence = all, e->fence_room = room;
    }
    /* the program may let go of it before the command buffer is sent */
    if (!g57m_commands_keep(e->commands, f)) { e->failed = true; return; }
    e->fence[e->fences++] = (struct g57m_fence_use){f, update};
}

/* ---- units ---- */

bool g57e_give(struct g57e_encoder *e, const struct mali_work *w, bool pass, bool last) {
    struct g57m_fence_use *const f = e->fence;
    uint32_t waits = 0;
    for (uint32_t i = 0; i < e->fences; i++) { /* waits to the front */
        if (f[i].update) continue;
        const struct g57m_fence_use one = f[i];
        f[i] = f[waits], f[waits++] = one;
    }
    const struct g57m_unit u = {
        .item = {.kind = pass ? G57_PASS : G57_COMPUTE, .heap = pass && w->first ? w->heap.handle : 0, .first = w->first, .fragment = w->fragment},
        .use = e->uses.use, .fence = f, .uses = e->uses.count, .fences = last ? e->fences : waits, .encoder = e->number, .after_last = e->units != 0,
    };
    if (!e->failed && !g57m_add_unit(e->commands, &u)) e->failed = true;
    if (waits && !last) memmove(f, f + waits, (e->fences - waits) * sizeof(*f));
    e->fences = last ? 0 : e->fences - waits, e->units++;
    g57e_fresh(e);
    return !e->failed;
}
bool g57e_next(struct g57e_encoder *e) {
    if (e->failed) return false;
    if (e->recorder.failed) return no_memory(e);
    if (e->pass) return e->next ? e->next(e) : (g57e_fail(e, G57M_UNSUPPORTED, "more jobs than a pass of this kind can have"), false);
    if (!e->recorder.chain.first) return g57e_fresh(e), true;
    return g57e_give(e, &(struct mali_work){.first = e->recorder.chain.first}, false, false);
}

static const struct g57m_builtin FILL = {"dispatch", mali_helper_dispatch, 0};
bool g57e_dispatch(struct g57e_encoder *e, const struct g57m_compute_pipeline *p, struct mali_compute *d) {
    if (e->failed) return false;
    uint32_t stack = p->stack;
    if (d->indirect) {
        const struct g57m_compute_pipeline *const fill = g57m_builtin(e->device, &FILL, NULL);
        if (!fill) return no_memory(e);
        d->helper = &fill->program, stack = fill->stack > stack ? fill->stack : stack;
    }
    if (!g57e_stack(e, stack)) return false;
    d->program = &p->program, d->combined = p->combined.descriptor ? &p->combined : NULL, d->plain_threads = p->plain_threads;
    d->own_bytes = p->threadgroup_bytes, d->tables = g57m_tables(e->device);
    for (uint32_t left = p->inline_samplers; left; left &= left - 1) {
        const unsigned i = (unsigned)__builtin_ctz(left);
        d->words[MALI_WORD_SAMPLER + 16 + i] = p->sampler[i];
    }
    if (!mali_record_compute(&e->recorder, d) && (!e->recorder.full || !g57e_next(e) || !mali_record_compute(&e->recorder, d))) return no_memory(e);
    return true;
}
void g57e_barrier(struct g57e_encoder *e) {
    if (e->failed) return;
    mali_recorder_barrier(&e->recorder);
    if (e->recorder.failed) no_memory(e);
    else if (e->recorder.full) g57e_next(e);
}

bool g57e_pass(struct g57e_encoder *e, struct mali_pass *pass) {
    if (!g57e_next(e)) return false;
    if (!g57e_heap(e->device, g57m_commands_priority(e->commands), &pass->heap) || !mali_pass_begin(&e->recorder.chain, pass)) return no_memory(e);
    return e->pass = pass, true;
}
bool g57e_pass_end(struct g57e_encoder *e) {
    struct mali_pass *const pass = e->pass;
    struct mali_work w;
    e->pass = NULL;
    if (e->failed || !pass) return false;
    if (e->recorder.failed || !mali_pass_end(&e->recorder.chain, pass, &w)) return no_memory(e);
    return g57e_give(e, &w, true, e->last);
}

void g57e_end(struct g57e_encoder *e) {
    if (e->recorder.failed) no_memory(e);
    /* updates count for the last unit, so they have waited until here */
    if (!e->failed && (e->recorder.chain.first || e->fences)) g57e_give(e, &(struct mali_work){.first = e->recorder.chain.first}, false, true);
    free(e->uses.use), free(e->uses.place), free(e->fence);
    e->uses = (struct g57e_uses){0}, e->fence = NULL, e->fences = e->fence_room = 0;
}
