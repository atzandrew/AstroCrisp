/* SPDX-License-Identifier: MIT */
/* The tables of all textures and samplers of a device.
 *
 * Every job names the texture table in its full size, and memory comes behind it piece by piece: so a texture that is made after a job was encoded is there for it,
 * too. Each piece has an address of its own for the CPU, so the entries of a view never lie in two. What nobody uses any more is cleared when everything that could
 * read it has ended, and only then given out again: nil and stale handles find an empty entry. */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "memory.h"

enum {
    TEXTURES = 1 << 20, PIECE = 2048, PIECES = TEXTURES / PIECE, /* 64 KB of entries */
    TEXELS = G57_PAGE / 4,                                       /* entries whose texels are in one page */
    SAMPLERS = 4096, SAMPLER_PIECE = G57_PAGE / MALI_ENTRY,
};
struct piece { struct g57_memory_made memory; uint32_t free, from; uint64_t taken[PIECE / 64]; };
struct g57m_tables_all {
    pthread_mutex_t lock;
    struct mali_tables names;
    uint64_t texture, sampler;
    struct piece *piece[PIECES];
    uint32_t pieces, hint; /* before 'hint' all are full */
    struct g57_memory_made texels[TEXTURES / TEXELS];
    struct g57_memory_made sampler_piece[SAMPLERS / SAMPLER_PIECE];
    uint32_t sampler_pieces, sampler_from;
    uint64_t sampler_taken[SAMPLERS / 64];
    uint32_t sampler_users[SAMPLERS];
    uint32_t sampler_next[SAMPLERS], sampler_first[256]; /* by their entry's hash; 0 ends a list */
    struct g57m_piece resources;
};

/* ---- textures ---- */

static uint32_t *texels_at(struct g57m_tables_all *t, uint32_t i) { return (uint32_t *)(uintptr_t)t->texels[i / TEXELS].cpu + i % TEXELS; }
/* With the lock held, which costs others little: this happens 512 times at most */
static bool piece_add(struct g57m_device *d, struct g57m_tables_all *t) {
    const uint32_t n = t->pieces, page = n * PIECE / TEXELS;
    if (n == PIECES) return false;
    struct piece *const p = calloc(1, sizeof(*p));
    if (!p) return false;
    if (!t->texels[page].handle && g57k_memory(d->kernel, t->names.texels + (uint64_t)page * G57_PAGE, G57_PAGE, G57_TABLES, G57_WRITE_COMBINED, &t->texels[page]) != G57K_OK) return free(p), false;
    if (g57k_memory(d->kernel, t->texture + (uint64_t)n * PIECE * MALI_ENTRY, PIECE * MALI_ENTRY, G57_TABLES, G57_WRITE_COMBINED, &p->memory) != G57K_OK) return free(p), false;
    p->free = PIECE;
    if (!n) g57m_bits_set(p->taken, 0, MALI_EMPTY_TEXTURES, true), p->free -= MALI_EMPTY_TEXTURES, p->from = MALI_EMPTY_TEXTURES;
    t->piece[t->pieces++] = p;
    return true;
}
/* 'count' entries in a row. 0: the table is full, or there is no memory */
static uint32_t entries_take(struct g57m_device *d, struct g57m_tables_all *t, uint32_t count, uint8_t **cpu) {
    uint32_t index = 0;
    pthread_mutex_lock(&t->lock);
    for (uint32_t n = t->hint; !index && (n < t->pieces || piece_add(d, t)); n++) {
        struct piece *const p = t->piece[n];
        const uint32_t at = p->free < count ? PIECE : g57m_bits_find(p->taken, PIECE, p->from, count, 1);
        if (at < PIECE) {
            g57m_bits_set(p->taken, at, count, true), p->free -= count;
            if (at == p->from) p->from = at + count;
            index = n * PIECE + at, *cpu = (uint8_t *)(uintptr_t)p->memory.cpu + at * MALI_ENTRY;
        }
        if (!p->free && n == t->hint) t->hint++;
    }
    pthread_mutex_unlock(&t->lock);
    return index;
}
void g57m_tables_entries_free(struct g57m_tables_all *t, uint32_t first, uint32_t count) {
    pthread_mutex_lock(&t->lock);
    struct piece *const p = t->piece[first / PIECE];
    const uint32_t at = first % PIECE;
    memset((uint8_t *)(uintptr_t)p->memory.cpu + at * MALI_ENTRY, 0, count * MALI_ENTRY);
    memset(texels_at(t, first), 0, count * 4);
    g57m_bits_set(p->taken, at, count, false), p->free += count;
    if (at < p->from) p->from = at;
    if (first / PIECE < t->hint) t->hint = first / PIECE;
    pthread_mutex_unlock(&t->lock);
}

uint32_t g57m_describe(struct g57m_device *d, const struct mali_texture *texture, const struct mali_view *v, bool writes, uint64_t pixels, struct mali_ptr parts) {
    struct g57m_tables_all *const t = d->memory ? g57m_memory_tables(d) : NULL;
    uint8_t entry[MALI_ENTRY * 17], *cpu;
    const uint32_t count = 1 + (writes ? v->levels : 0);
    if (!t || v->levels > 16 || !mali_view_describe(texture, v, writes, pixels, parts, entry)) return 0;
    const uint32_t index = entries_take(d, t, count, &cpu);
    if (!index) return 0;
    memcpy(cpu, entry, count * MALI_ENTRY);
    for (uint32_t i = 0; v->texels && i < count; i++) texels_at(t, index)[i] = v->texels;
    return MALI_HANDLE(MALI_TABLE_TEXTURE, index);
}
uint32_t g57m_take_entries(struct g57m_device *d, const struct mali_texture *t, const struct mali_view *v, bool writes, uint64_t pixels, struct mali_pool *descriptors) {
    const uint32_t bytes = mali_view_size(t, v, writes);
    const struct mali_ptr parts = bytes ? mali_take(descriptors, bytes, 64) : (struct mali_ptr){0};
    return parts.gpu ? g57m_describe(d, t, v, writes, pixels, parts) : 0;
}
void g57m_give_entries(struct g57m_device *d, uint32_t handle, uint32_t entries) {
    if (handle && entries) g57m_late(d, G57M_LATE_ENTRIES, NULL, handle, entries);
}

/* ---- samplers: one entry for all that are the same ---- */

static uint8_t *sampler_at(const struct g57m_tables_all *t, uint32_t i) { return (uint8_t *)(uintptr_t)t->sampler_piece[i / SAMPLER_PIECE].cpu + i % SAMPLER_PIECE * MALI_ENTRY; }
static uint32_t sampler_hash(const void *entry) {
    uint32_t w[8], h = 2166136261u;
    memcpy(w, entry, sizeof(w));
    for (unsigned i = 0; i < 8; i++) h = (h ^ w[i]) * 16777619u, h ^= h >> 15;
    return h % 256;
}
static bool sampler_piece_add(struct g57m_device *d, struct g57m_tables_all *t) {
    const uint32_t n = t->sampler_pieces;
    if (n == SAMPLERS / SAMPLER_PIECE) return false;
    if (g57k_memory(d->kernel, t->sampler + (uint64_t)n * G57_PAGE, G57_PAGE, G57_TABLES, G57_WRITE_COMBINED, &t->sampler_piece[n]) != G57K_OK) return false;
    t->sampler_pieces++;
    return true;
}
/* ~0: full */
static uint32_t sampler_take(struct g57m_device *d, struct g57m_tables_all *t, const struct mali_sampler *s) {
    uint8_t entry[MALI_ENTRY];
    mali_sampler_entry(s, entry);
    const uint32_t h = sampler_hash(entry);
    pthread_mutex_lock(&t->lock);
    uint32_t i = t->sampler_first[h];
    while (i && memcmp(sampler_at(t, i), entry, sizeof(entry))) i = t->sampler_next[i];
    if (!i) {
        i = g57m_bits_find(t->sampler_taken, SAMPLERS, t->sampler_from, 1, 1);
        if (i < SAMPLERS && i / SAMPLER_PIECE >= t->sampler_pieces && !sampler_piece_add(d, t)) i = SAMPLERS;
        if (i == SAMPLERS) return pthread_mutex_unlock(&t->lock), ~0u;
        g57m_bits_set(t->sampler_taken, i, 1, true), t->sampler_from = i + 1;
        memcpy(sampler_at(t, i), entry, sizeof(entry));
        t->sampler_next[i] = t->sampler_first[h], t->sampler_first[h] = i;
    }
    t->sampler_users[i]++;
    pthread_mutex_unlock(&t->lock);
    return i;
}
/* It keeps its entry until nobody can use it any more, and somebody who wants the same meanwhile gets it again */
static void sampler_give(struct g57m_device *d, uint32_t i) { g57m_late(d, G57M_LATE_SAMPLER, NULL, i, 1); }
void g57m_tables_sampler_free(struct g57m_tables_all *t, uint32_t i) {
    pthread_mutex_lock(&t->lock);
    if (!--t->sampler_users[i]) {
        uint32_t *l = &t->sampler_first[sampler_hash(sampler_at(t, i))];
        while (*l != i) l = &t->sampler_next[*l];
        *l = t->sampler_next[i];
        g57m_bits_set(t->sampler_taken, i, 1, false);
        if (i < t->sampler_from) t->sampler_from = i;
    }
    pthread_mutex_unlock(&t->lock);
}

/* A sampler, with the handles for other limits that were asked for. They stay as long as it does */
struct sampler { struct g57m_sampler s; _Atomic(struct clamped *) clamped; };
struct clamped { struct clamped *next; float min, max; uint32_t index; };
static void sampler_gone(struct g57m_object *o) {
    struct sampler *const s = (struct sampler *)o;
    struct g57m_device *const d = s->s.device;
    sampler_give(d, s->s.handle & 0xffffff);
    for (struct clamped *c = s->clamped, *next; c; c = next) next = c->next, sampler_give(d, c->index), free(c);
    free(s);
}
struct g57m_sampler *g57m_sampler_make(struct g57m_device *d, const struct mali_sampler *of) {
    struct sampler *const s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    const uint32_t i = sampler_take(d, g57m_memory_tables(d), of);
    if (i == ~0u) return free(s), NULL;
    g57m_object_init(&s->s.object, sampler_gone);
    s->s.device = d, s->s.sampler = *of, s->s.handle = MALI_HANDLE(MALI_TABLE_SAMPLER, i);
    return &s->s;
}
uint32_t g57m_sampler_clamped(struct g57m_sampler *of, float lod_min, float lod_max) {
    struct sampler *const s = (struct sampler *)of;
    struct clamped *first = atomic_load_explicit(&s->clamped, memory_order_acquire);
    if (lod_min != lod_min || lod_max != lod_max) return 0; /* not numbers */
    if (lod_min == of->sampler.lod_min && lod_max == of->sampler.lod_max) return of->handle;
    for (struct clamped *c = first; c; c = c->next) if (c->min == lod_min && c->max == lod_max) return MALI_HANDLE(MALI_TABLE_SAMPLER, c->index);
    struct clamped *const c = malloc(sizeof(*c));
    if (!c) return 0;
    struct mali_sampler with = of->sampler;
    with.lod_min = lod_min, with.lod_max = lod_max;
    *c = (struct clamped){NULL, lod_min, lod_max, sampler_take(of->device, g57m_memory_tables(of->device), &with)};
    if (c->index == ~0u) return free(c), 0;
    const uint32_t handle = MALI_HANDLE(MALI_TABLE_SAMPLER, c->index);
    do c->next = first; while (!atomic_compare_exchange_weak_explicit(&s->clamped, &first, c, memory_order_release, memory_order_acquire));
    return handle;
}

/* ---- open and close ---- */

const struct mali_tables *g57m_tables(struct g57m_device *d) { return &g57m_memory_tables(d)->names; }

static struct mali_ptr no_more(void *context, uint32_t size, uint32_t *got) { return (void)context, (void)size, *got = 0, (struct mali_ptr){0}; }
struct g57m_tables_all *g57m_tables_open(struct g57m_device *d) {
    struct g57m_tables_all *const t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    pthread_mutex_init(&t->lock, NULL);
    const struct mali_sampler nearest = {.normalized = 1, .mip = 1 /* without it the hardware reads level 0, whatever is asked for */, .lod_max = 1000, .anisotropy = 1};
    uint64_t texels;
    if (!g57m_take_addresses(d, (uint64_t)TEXTURES * MALI_ENTRY, 1 << 16, &t->texture) || !g57m_take_addresses(d, (uint64_t)TEXTURES * 4, G57_PAGE, &texels) ||
        !g57m_take_addresses(d, (uint64_t)SAMPLERS * MALI_ENTRY, G57_PAGE, &t->sampler) || !g57m_take(d, G57M_TABLES, 4096, 64, &t->resources)) goto failed;
    struct mali_pool pool = {.more = no_more, .at = {t->resources.gpu, t->resources.cpu}, .left = 4096};
    if (!mali_tables_make(&t->names, &pool, (struct mali_ptr){t->texture, NULL}, TEXTURES, (struct mali_ptr){t->sampler, NULL}, SAMPLERS)) goto failed;
    t->names.texels = texels;
    if (!piece_add(d, t) || !sampler_piece_add(d, t)) goto failed;
    /* The first sampler is nobody's, and never goes */
    mali_sampler_entry(&nearest, sampler_at(t, 0));
    g57m_bits_set(t->sampler_taken, 0, 1, true), t->sampler_from = 1;
    return t;
failed:
    g57m_tables_close(d, t);
    return NULL;
}
void g57m_tables_close(struct g57m_device *d, struct g57m_tables_all *t) {
    for (uint32_t n = 0; n < t->pieces; n++) g57k_free(d->kernel, t->piece[n]->memory.handle), free(t->piece[n]);
    for (uint32_t n = 0; n < TEXTURES / TEXELS; n++) if (t->texels[n].handle) g57k_free(d->kernel, t->texels[n].handle);
    for (uint32_t n = 0; n < t->sampler_pieces; n++) g57k_free(d->kernel, t->sampler_piece[n].handle);
    pthread_mutex_destroy(&t->lock), free(t);
}
