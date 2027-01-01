/* SPDX-License-Identifier: MIT */
/* In place of resources/: each piece is a memory object of its own, at an address that is never used again. No tables */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "stub.h"

struct g57m_block { struct g57m_block *next; struct g57m_piece piece; };
struct late { struct late *next; uint32_t handle; uint64_t serial; };
struct g57m_memory { pthread_mutex_t lock; uint64_t next; struct late *late; struct mali_tables tables; };

bool g57m_memory_open(struct g57m_device *d, uint64_t base) {
    struct g57m_memory *const m = calloc(1, sizeof(*m));
    if (!m) return false;
    pthread_mutex_init(&m->lock, NULL);
    return m->next = base ? base : 64ull << 30, d->memory = m, true;
}
static void look(struct g57m_device *d, bool all) { /* with the lock */
    for (struct late **l = &d->memory->late; *l;) {
        struct late *const x = *l;
        if (all || x->serial <= g57m_ended(d)) g57k_free(d->kernel, x->handle), *l = x->next, free(x); else l = &x->next;
    }
}
void g57m_memory_close(struct g57m_device *d) {
    look(d, true);
    pthread_mutex_destroy(&d->memory->lock), free(d->memory), d->memory = NULL;
}
bool g57m_take(struct g57m_device *d, enum g57m_place place, uint64_t bytes, uint64_t align, struct g57m_piece *to) {
    static const struct { uint8_t kind, cpu; } as[G57M_PLACES] = {
        [G57M_JOBS] = {G57_DATA, G57_WRITE_COMBINED}, [G57M_TABLES] = {G57_TABLES, G57_WRITE_COMBINED}, [G57M_CODE] = {G57_CODE, G57_WRITE_COMBINED},
        [G57M_LOCAL] = {G57_DATA, G57_NO_CPU}, [G57M_SHARED] = {G57_DATA, G57_CACHED}, [G57M_COMBINED] = {G57_DATA, G57_WRITE_COMBINED}, [G57M_PRIVATE] = {G57_DATA, G57_WRITE_COMBINED}};
    struct g57m_memory *const m = d->memory;
    const uint64_t most = 4ull << 30, size = (bytes + G57_PAGE - 1) & -(uint64_t)G57_PAGE;
    struct g57_memory_made made;
    if (align < G57_PAGE) align = G57_PAGE;
    pthread_mutex_lock(&m->lock);
    look(d, false);
    uint64_t at = (m->next + align - 1) & -align;
    if (size <= most && at / most != (at + size - 1) / most) at = (at + most - 1) & -most;
    m->next = at + size + G57_PAGE;
    pthread_mutex_unlock(&m->lock);
    memset(to, 0, sizeof(*to));
    if (!size || g57k_memory(d->kernel, at, size, (enum g57_kind)as[place].kind, (enum g57_cpu)as[place].cpu, &made)) return false;
    *to = (struct g57m_piece){.gpu = at, .bytes = bytes, .cpu = (void *)(uintptr_t)made.cpu, .handle = made.handle, .place = place};
    return true;
}
void g57m_give(struct g57m_device *d, const struct g57m_piece *p) {
    struct late *const l = malloc(sizeof(*l));
    if (!l) abort();
    pthread_mutex_lock(&d->memory->lock);
    *l = (struct late){d->memory->late, p->handle, g57m_given(d)}, d->memory->late = l;
    look(d, false);
    pthread_mutex_unlock(&d->memory->lock);
}
void g57m_give_now(struct g57m_device *d, const struct g57m_piece *p) { g57k_free(d->kernel, p->handle); }

static void empty(struct g57m_blocks *b) { b->first = NULL, b->pool = (struct mali_pool){.more = g57m_blocks_more, .context = b}; }
void g57m_blocks_open(struct g57m_blocks *b, struct g57m_device *d, enum g57m_place place) { b->device = d, b->place = place, empty(b); }
struct mali_ptr g57m_blocks_more(void *context, uint32_t size, uint32_t *got) {
    struct g57m_blocks *const b = context;
    struct g57m_block *const n = malloc(sizeof(*n));
    if (!n) abort();
    if (!g57m_take(b->device, b->place, size < 65536 ? 65536 : size, 4096, &n->piece)) return free(n), *got = 0, (struct mali_ptr){0};
    n->next = b->first, b->first = n, *got = (uint32_t)n->piece.bytes;
    return (struct mali_ptr){n->piece.gpu, n->piece.cpu};
}
void g57m_blocks_give_now(struct g57m_blocks *b) {
    for (struct g57m_block *n; (n = b->first);) b->first = n->next, g57m_give_now(b->device, &n->piece), free(n);
    empty(b);
}
const struct mali_tables *g57m_tables(struct g57m_device *d) { return &d->memory->tables; }
uint32_t g57m_take_entries(struct g57m_device *d, const struct mali_texture *t, const struct mali_view *v, bool writes, uint64_t pixels, struct mali_pool *descriptors) { return 0; }
void g57m_give_entries(struct g57m_device *d, uint32_t handle, uint32_t entries) {}
uint32_t g57m_sampler_clamped(struct g57m_sampler *s, float lod_min, float lod_max) { return 0; }
