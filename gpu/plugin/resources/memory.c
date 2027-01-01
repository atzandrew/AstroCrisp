/* SPDX-License-Identifier: MIT */
/* Memory of a device: which addresses are used for what, pieces of slabs, and what comes back.
 *
 * Small things share memory objects of the kernel (slabs), all others have one of their own. Nothing is given out again before everything has ended that had a
 * number when it came back: until then it waits in a line, oldest first. The kernel keeps memory itself until the GPU is done with it, so that is freed at once, and
 * only its addresses wait. Nobody looks at the line but those who take or give. */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "memory.h"

enum { PAGE = G57_PAGE, UNIT = 128, REGIONS = 4 };
#define MB (1ull << 20)
#define GB (1ull << 30)
#define UP(n, to) (((n) + (to) - 1) & -(uint64_t)(to))

struct range { uint64_t from, to; };
struct region { struct range *hole; uint32_t holes, room; }; /* free addresses, by address */
struct slab {
    struct slab *next, **link;
    struct g57m_piece memory;
    uint32_t units, free, from; /* before 'from' nothing is free */
    uint32_t clean;             /* from here on nothing was ever used, so it is still zero */
    uint64_t taken[];
};
struct late { uint64_t serial, first, count; void *slab; enum g57m_late kind; };
struct surface { struct g57m_resource resource; struct surface *next; uint64_t reserved; };
struct g57m_memory {
    pthread_mutex_t lock;
    struct region region[REGIONS];
    struct slab *slabs[G57M_PLACES];
    uint32_t slab_count[G57M_PLACES];
    struct late *line; /* a ring */
    uint32_t line_room, line_first, line_count;
    struct surface *surface[256];
    _Atomic uint64_t used;
    struct g57m_tables_all *tables;
};

static const struct kind {
    uint8_t kind, cpu, region;
    uint32_t most, slab; /* what a piece of a slab has at most; what a slab grows to */
    uint64_t window;     /* nothing crosses a multiple of it */
} kinds[G57M_PLACES] = {
    [G57M_JOBS] = {G57_DATA, G57_WRITE_COMBINED, 1, 256 << 10, 4 << 20, 4 * GB},
    [G57M_TABLES] = {G57_TABLES, G57_WRITE_COMBINED, 1, 256 << 10, 4 << 20, 4 * GB},
    [G57M_CODE] = {G57_CODE, G57_WRITE_COMBINED, 0, 256 << 10, 4 << 20, 16 * MB},
    [G57M_LOCAL] = {G57_DATA, G57_NO_CPU, 2, 1 << 20, 4 << 20, 4 * GB},
    [G57M_SHARED] = {G57_DATA, G57_CACHED, 3, 64 << 10, 4 << 20, 0},
    [G57M_COMBINED] = {G57_DATA, G57_WRITE_COMBINED, 3, 64 << 10, 4 << 20, 0},
    [G57M_PRIVATE] = {G57_DATA, G57_WRITE_COMBINED, 3, 64 << 10, 4 << 20, 0}, /* slabs; large ones have no address for the CPU */
};

/* ---- addresses ---- */

static bool hole_room(struct region *r) {
    if (r->holes < r->room) return true;
    const uint32_t room = r->room ? 2 * r->room : 32;
    struct range *const n = realloc(r->hole, room * sizeof(*n));
    if (n) r->hole = n, r->room = room;
    return n;
}
/* Each range has a page behind it. Behind G57_DATA the kernel has one of zeros there, for vertices that no draw has (gpu/native/mali_compile.c); others stay empty.
 * So writing over the end is always found */
static bool space_take(struct region *r, uint64_t bytes, uint64_t align, uint64_t window, uint64_t *to) {
    if (bytes > G57_HIGHEST / 2 || align > 4 * GB || !hole_room(r)) return false; /* one hole can become two */
    if (align < PAGE) align = PAGE;
    if (window && bytes > window) return false;
    bytes = UP(bytes, PAGE);
    for (uint32_t i = 0; i < r->holes; i++) {
        struct range *const h = &r->hole[i];
        uint64_t at = UP(h->from, align);
        if (window && at / window != (at + bytes - 1) / window) at = UP(UP(at, window), align);
        if (at > h->to || h->to - at < bytes + PAGE) continue;
        const struct range behind = {at + bytes + PAGE, h->to};
        *to = at;
        if (at > h->from) {
            h->to = at;
            if (behind.from < behind.to) memmove(h + 2, h + 1, (r->holes - i - 1) * sizeof(*h)), h[1] = behind, r->holes++;
        } else if (behind.from < behind.to) *h = behind;
        else memmove(h, h + 1, (--r->holes - i) * sizeof(*h));
        return true;
    }
    return false;
}
static void space_give(struct region *r, uint64_t from, uint64_t bytes) {
    const uint64_t to = from + UP(bytes, PAGE) + PAGE;
    uint32_t a = 0, b = r->holes;
    while (a < b) { const uint32_t m = (a + b) / 2; if (r->hole[m].from < from) a = m + 1; else b = m; }
    const bool before = a && r->hole[a - 1].to == from, after = a < r->holes && r->hole[a].from == to;
    if (before && after) r->hole[a - 1].to = r->hole[a].to, memmove(&r->hole[a], &r->hole[a + 1], (--r->holes - a) * sizeof(*r->hole));
    else if (before) r->hole[a - 1].to = to;
    else if (after) r->hole[a].from = from;
    else if (hole_room(r)) memmove(&r->hole[a + 1], &r->hole[a], (r->holes++ - a) * sizeof(*r->hole)), r->hole[a] = (struct range){from, to};
    /* else these addresses are lost, of which there are enough */
}
static struct region *region_of(struct g57m_memory *m, uint64_t address) {
    if (!m->region[1].hole) return &m->region[0];
    return &m->region[address < 8 * GB ? 0 : address < 16 * GB ? 1 : address < 64 * GB ? 2 : 3];
}
static struct region *region(struct g57m_memory *m, unsigned n) { return &m->region[m->region[1].hole ? n : 0]; }

/* ---- what comes back ---- */

static void units_free(struct slab *s, uint32_t first, uint32_t count) {
    g57m_bits_set(s->taken, first, count, false);
    s->free += count;
    if (first < s->from) s->from = first;
}
static struct slab *unlink_empty(struct g57m_memory *m, struct slab *s) {
    if (s->free < s->units || !m->slabs[s->memory.place]->next) return NULL; /* the last one stays */
    if ((*s->link = s->next)) s->next->link = s->link;
    m->slab_count[s->memory.place]--;
    return s;
}
/* With the lock held. Empty slabs come back as a list, for after the lock */
static struct slab *settle(struct g57m_device *d) {
    struct g57m_memory *const m = d->memory;
    struct slab *empty = NULL;
    if (!m->line_count) return NULL;
    for (const uint64_t ended = g57m_ended(d); m->line_count && m->line[m->line_first].serial <= ended; m->line_count--) {
        const struct late l = m->line[m->line_first];
        m->line_first = (m->line_first + 1) % m->line_room;
        switch (l.kind) {
        case G57M_LATE_ADDRESSES: space_give(region_of(m, l.first), l.first, l.count); break;
        case G57M_LATE_UNITS: {
            struct slab *s = l.slab;
            units_free(s, (uint32_t)l.first, (uint32_t)l.count);
            if ((s = unlink_empty(m, s))) s->next = empty, empty = s;
            break;
        }
        case G57M_LATE_ENTRIES: g57m_tables_entries_free(m->tables, (uint32_t)l.first, (uint32_t)l.count); break;
        case G57M_LATE_SAMPLER: g57m_tables_sampler_free(m->tables, (uint32_t)l.first); break;
        }
    }
    return empty;
}
/* With the lock held. Without room in the line it is never used again: that is safe */
static void late(struct g57m_device *d, struct late l) {
    struct g57m_memory *const m = d->memory;
    if (m->line_count == m->line_room) {
        const uint32_t room = m->line_room ? 2 * m->line_room : 256;
        struct late *const n = malloc(room * sizeof(*n));
        if (!n) return;
        for (uint32_t i = 0; i < m->line_count; i++) n[i] = m->line[(m->line_first + i) % m->line_room];
        free(m->line);
        m->line = n, m->line_room = room, m->line_first = 0;
    }
    l.serial = g57m_given(d);
    m->line[(m->line_first + m->line_count++) % m->line_room] = l;
}

/* ---- memory objects ---- */

static void object_free(struct g57m_device *d, uint32_t handle, uint64_t bytes) {
    g57k_free(d->kernel, handle);
    atomic_fetch_sub_explicit(&d->memory->used, bytes, memory_order_relaxed);
}
static void slabs_free(struct g57m_device *d, struct slab *s) {
    while (s) {
        struct slab *const next = s->next;
        object_free(d, s->memory.handle, s->memory.bytes);
        pthread_mutex_lock(&d->memory->lock);
        late(d, (struct late){.kind = G57M_LATE_ADDRESSES, .first = s->memory.gpu, .count = s->memory.bytes});
        pthread_mutex_unlock(&d->memory->lock);
        free(s), s = next;
    }
}
void g57m_late(struct g57m_device *d, enum g57m_late kind, void *slab, uint64_t first, uint64_t count) {
    pthread_mutex_lock(&d->memory->lock);
    late(d, (struct late){.kind = kind, .slab = slab, .first = first, .count = count});
    struct slab *const empty = settle(d);
    pthread_mutex_unlock(&d->memory->lock);
    slabs_free(d, empty);
}

/* What the kernel is asked for */
struct wish { const struct kind *kind; uint8_t cpu; uint32_t surface; void *import; bool writes; };
/* Without the lock: the kernel clears the memory, which takes its time */
static bool object(struct g57m_device *d, const struct wish *w, uint64_t bytes, uint64_t align, struct g57_memory_made *made, uint64_t *gpu) {
    enum { TRIES = 64 };
    struct g57m_memory *const m = d->memory;
    uint64_t busy[TRIES]; /* addresses that the kernel hasn't quite forgotten. They are kept until the end, so that each try gets others */
    unsigned tries = 0;
    enum g57k_result r = G57K_BUSY;
    while (r == G57K_BUSY && tries < TRIES) {
        pthread_mutex_lock(&m->lock);
        struct slab *const empty = settle(d);
        const bool there = space_take(region(m, w->kind->region), bytes, align, w->kind->window, gpu);
        pthread_mutex_unlock(&m->lock);
        slabs_free(d, empty);
        if (!there) break;
        r = w->surface ? g57k_surface(d->kernel, *gpu, w->surface, w->writes, made) : w->import ? g57k_import(d->kernel, *gpu, w->import, bytes, w->writes, made) :
            g57k_memory(d->kernel, *gpu, bytes, (enum g57_kind)w->kind->kind, (enum g57_cpu)w->cpu, made);
        if (r != G57K_OK) busy[tries++] = *gpu;
    }
    const bool large = r == G57K_OK && made->bytes > bytes; /* a surface that is larger than it said */
    if (large) g57k_free(d->kernel, made->handle);
    else if (r == G57K_OK) atomic_fetch_add_explicit(&m->used, made->bytes, memory_order_relaxed);
    if (!tries && !large) return r == G57K_OK;
    pthread_mutex_lock(&m->lock);
    if (large) late(d, (struct late){.kind = G57M_LATE_ADDRESSES, .first = *gpu, .count = bytes});
    while (tries) tries--, space_give(region_of(m, busy[tries]), busy[tries], bytes);
    pthread_mutex_unlock(&m->lock);
    return r == G57K_OK && !large;
}

static bool own(struct g57m_device *d, enum g57m_place place, uint8_t cpu, uint64_t bytes, uint64_t align, struct g57m_piece *to) {
    struct g57_memory_made made;
    uint64_t gpu;
    if (!bytes || bytes > d->info->largest_memory) return false;
    bytes = UP(bytes, PAGE);
    if (!object(d, &(struct wish){&kinds[place], cpu, 0, NULL, true}, bytes, align, &made, &gpu)) return false;
    *to = (struct g57m_piece){gpu, 0, bytes, (void *)(uintptr_t)made.cpu, made.handle, place, NULL};
    return true;
}
bool g57m_take_own(struct g57m_device *d, enum g57m_place place, uint64_t bytes, uint64_t align, struct g57m_piece *to) {
    return own(d, place, place == G57M_PRIVATE ? G57_NO_CPU : kinds[place].cpu, bytes, align, to);
}
bool g57m_take_import(struct g57m_device *d, void *cpu, uint64_t bytes, bool *writes, struct g57m_piece *to) {
    struct g57_memory_made made;
    uint64_t gpu;
    if (!cpu || !bytes || bytes > d->info->largest_memory || ((uintptr_t)cpu | bytes) % PAGE) return false;
    for (*writes = true; ; *writes = false) {
        if (object(d, &(struct wish){&kinds[G57M_SHARED], 0, 0, cpu, *writes}, bytes, PAGE, &made, &gpu)) break;
        if (!*writes) return false;
    }
    *to = (struct g57m_piece){gpu, 0, bytes, cpu, made.handle, G57M_SHARED, NULL};
    return true;
}

/* ---- slabs ---- */

/* With the lock held */
static bool slab_take(struct g57m_memory *m, enum g57m_place place, uint32_t units, uint32_t align, bool clear, struct g57m_piece *to, uint32_t *dirty) {
    for (struct slab *s = m->slabs[place]; s; s = s->next) {
        if (s->free < units) continue;
        const uint32_t at = g57m_bits_find(s->taken, s->units, s->from, units, align);
        if (at == s->units) continue;
        g57m_bits_set(s->taken, at, units, true);
        s->free -= units;
        if (at == s->from) s->from = at + units;
        *dirty = clear && at < s->clean ? (s->clean - at < units ? s->clean - at : units) * UNIT : 0;
        if (at + units > s->clean) s->clean = at + units;
        const uint64_t offset = (uint64_t)at * UNIT;
        *to = (struct g57m_piece){s->memory.gpu + offset, offset, (uint64_t)units * UNIT, s->memory.cpu ? (uint8_t *)s->memory.cpu + offset : NULL, s->memory.handle, place, s};
        return true;
    }
    return false;
}
static bool take(struct g57m_device *d, enum g57m_place place, uint64_t bytes, uint64_t align, bool clear, struct g57m_piece *to) {
    struct g57m_memory *const m = d->memory;
    const struct kind *const k = &kinds[place];
    if (!bytes) return false;
    if (bytes > k->most || align > PAGE) return g57m_take_own(d, place, bytes, align, to);
    const uint32_t units = (uint32_t)(UP(bytes, UNIT) / UNIT), step = align > UNIT ? (uint32_t)(align / UNIT) : 1;
    for (struct slab *made = NULL; ; ) {
        uint32_t dirty = 0;
        pthread_mutex_lock(&m->lock);
        struct slab *const empty = settle(d);
        if (made) {
            if ((made->next = m->slabs[place])) made->next->link = &made->next;
            made->link = &m->slabs[place], m->slabs[place] = made, m->slab_count[place]++;
        }
        const bool there = slab_take(m, place, units, step, clear, to, &dirty);
        const uint32_t count = m->slab_count[place];
        pthread_mutex_unlock(&m->lock);
        slabs_free(d, empty);
        if (there) { if (dirty && to->cpu) memset(to->cpu, 0, dirty); return true; }
        /* A program that hardly uses us should cost little: the first slab is small */
        uint64_t size = count ? count < 8 ? MB : k->slab : 256 << 10;
        while (size < 2 * bytes) size *= 2;
        made = calloc(1, sizeof(*made) + size / UNIT / 8);
        if (!made) return false;
        if (!own(d, place, k->cpu, size, k->window && k->window < 4 * GB ? size : PAGE, &made->memory)) return free(made), false;
        made->units = made->free = (uint32_t)(size / UNIT);
    }
}
bool g57m_take(struct g57m_device *d, enum g57m_place place, uint64_t bytes, uint64_t align, struct g57m_piece *to) { return take(d, place, bytes, align, true, to); }
bool g57m_take_dirty(struct g57m_device *d, enum g57m_place place, uint64_t bytes, uint64_t align, struct g57m_piece *to) { return take(d, place, bytes, align, false, to); }

void g57m_give(struct g57m_device *d, const struct g57m_piece *p) {
    if (!p->bytes) return;
    if (p->slab) return g57m_late(d, G57M_LATE_UNITS, p->slab, p->offset / UNIT, p->bytes / UNIT);
    object_free(d, p->handle, p->bytes);
    g57m_late(d, G57M_LATE_ADDRESSES, NULL, p->gpu, p->bytes);
}
void g57m_give_now(struct g57m_device *d, const struct g57m_piece *p) {
    struct g57m_memory *const m = d->memory;
    struct slab *s = p->slab;
    if (!p->bytes) return;
    if (!s) object_free(d, p->handle, p->bytes);
    pthread_mutex_lock(&m->lock);
    if (s) {
        units_free(s, (uint32_t)(p->offset / UNIT), (uint32_t)(p->bytes / UNIT));
        if ((s = unlink_empty(m, s))) s->next = NULL;
    } else space_give(region_of(m, p->gpu), p->gpu, p->bytes);
    pthread_mutex_unlock(&m->lock);
    slabs_free(d, s);
}

bool g57m_take_addresses(struct g57m_device *d, uint64_t bytes, uint64_t align, uint64_t *to) {
    pthread_mutex_lock(&d->memory->lock);
    struct slab *const empty = settle(d);
    const bool there = bytes && space_take(region(d->memory, 2), bytes, align, 4 * GB, to);
    pthread_mutex_unlock(&d->memory->lock);
    slabs_free(d, empty);
    return there;
}
void g57m_give_addresses(struct g57m_device *d, uint64_t from, uint64_t bytes) { g57m_late(d, G57M_LATE_ADDRESSES, NULL, from, bytes); }

/* ---- surfaces ---- */

static void surface_gone(struct g57m_object *o) {
    struct surface *const s = (struct surface *)o;
    struct g57m_device *const d = s->resource.device;
    pthread_mutex_lock(&d->memory->lock);
    struct surface **l = &d->memory->surface[s->resource.surface % 256];
    while (*l && *l != s) l = &(*l)->next;
    if (*l) *l = s->next;
    pthread_mutex_unlock(&d->memory->lock);
    object_free(d, s->resource.handle, s->resource.bytes);
    g57m_late(d, G57M_LATE_ADDRESSES, NULL, s->resource.gpu, s->reserved);
    if (s->resource.root != &s->resource) g57m_drop(s->resource.root);
    free(s);
}
/* With the lock held. One that is going already doesn't count */
static struct surface *surface_find(struct g57m_memory *m, uint32_t id, int writes) {
    for (struct surface *s = m->surface[id % 256]; s; s = s->next) {
        if (s->resource.surface != id || (writes >= 0 && s->resource.writable != writes)) continue;
        uint32_t n = atomic_load_explicit(&s->resource.object.references, memory_order_relaxed);
        while (n && !atomic_compare_exchange_weak_explicit(&s->resource.object.references, &n, n + 1, memory_order_acquire, memory_order_relaxed)) {}
        if (n) return s;
    }
    return NULL;
}
struct g57m_resource *g57m_take_surface(struct g57m_device *d, uint32_t id, uint64_t bytes, bool writes) {
    struct g57m_memory *const m = d->memory;
    pthread_mutex_lock(&m->lock);
    struct surface *s = surface_find(m, id, writes);
    pthread_mutex_unlock(&m->lock);
    if (s || !id || !bytes) return s ? &s->resource : NULL;
    struct g57_memory_made made;
    if (!(s = calloc(1, sizeof(*s)))) return NULL;
    bytes = UP(bytes, PAGE);
    if (!object(d, &(struct wish){&kinds[G57M_SHARED], 0, id, NULL, writes}, bytes, PAGE, &made, &s->resource.gpu)) return free(s), NULL;
    g57m_object_init(&s->resource.object, surface_gone);
    s->reserved = bytes;
    s->resource.device = d, s->resource.bytes = made.bytes, s->resource.handle = made.handle, s->resource.surface = id;
    s->resource.tracked = s->resource.cached = true, s->resource.writable = writes;
    pthread_mutex_lock(&m->lock);
    struct surface *const other = surface_find(m, id, writes); /* made by another thread meanwhile */
    struct g57m_resource *root = NULL;
    if (!other) {
        struct surface *const any = surface_find(m, id, -1);
        root = any ? g57m_keep(any->resource.root) : &s->resource;
        s->resource.root = root;
        s->next = m->surface[id % 256], m->surface[id % 256] = s;
        pthread_mutex_unlock(&m->lock);
        if (any) g57m_drop(any);
        return &s->resource;
    }
    pthread_mutex_unlock(&m->lock);
    s->resource.root = &s->resource;
    g57m_drop(s);
    return &other->resource;
}

/* ---- open and close ---- */

uint64_t g57m_memory_used(struct g57m_device *d) { return atomic_load_explicit(&d->memory->used, memory_order_relaxed); }
struct g57m_tables_all *g57m_memory_tables(struct g57m_device *d) { return d->memory->tables; }

/* Without 'base' each kind has its own part of the map. Below 4 GB nothing is, so that a null pointer with an index faults. With it, all lies behind it */
bool g57m_memory_open(struct g57m_device *d, uint64_t base) {
    static const struct range map[REGIONS] = {{4 * GB, 8 * GB}, {8 * GB, 16 * GB}, {16 * GB, 64 * GB}, {64 * GB, G57_HIGHEST}};
    struct g57m_memory *const m = d->memory = calloc(1, sizeof(*m));
    if (!m) return false;
    pthread_mutex_init(&m->lock, NULL);
    for (unsigned i = 0; i < (base ? 1 : REGIONS); i++) {
        if (!hole_room(&m->region[i])) return g57m_memory_close(d), false;
        m->region[i].hole[0] = base ? (struct range){UP(base, PAGE), G57_HIGHEST} : map[i], m->region[i].holes = 1;
    }
    if (!(m->tables = g57m_tables_open(d))) return g57m_memory_close(d), false;
    return true;
}
/* Every object that had memory is gone. What still waits goes with the connection to the kernel */
void g57m_memory_close(struct g57m_device *d) {
    struct g57m_memory *const m = d->memory;
    if (!m) return;
    if (m->tables) g57m_tables_close(d, m->tables);
    for (unsigned p = 0; p < G57M_PLACES; p++)
        for (struct slab *s = m->slabs[p], *next; s; s = next) next = s->next, g57k_free(d->kernel, s->memory.handle), free(s);
    for (unsigned i = 0; i < REGIONS; i++) free(m->region[i].hole);
    free(m->line), pthread_mutex_destroy(&m->lock), free(m);
    d->memory = NULL;
}
