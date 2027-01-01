/* SPDX-License-Identifier: MIT */
/* A command buffer's C side while it is encoded: what it keeps, its memory, and its steps. What can be worked out without the device's lock is done here. */
#include <stdlib.h>
#include <string.h>

#include "commands.h"

bool g57m_vec_room(struct g57m_vec *v, uint32_t more, size_t size) {
    if (v->room - v->count >= more) return true;
    uint64_t room = v->room ? v->room * 2ull : 8;
    while (room < (uint64_t)v->count + more) room *= 2;
    void *const at = room <= UINT32_MAX ? realloc(v->at, room * size) : NULL;
    if (!at) return false;
    v->at = at, v->room = (uint32_t)room;
    return true;
}
static void empty(struct g57m_vec *v) { free(v->at), *v = (struct g57m_vec){0}; }

/* ---- lists for the kernel ---- */

static int by_place(const void *a, const void *b) {
    const struct g57_range *const x = a, *const y = b;
    if (x->handle != y->handle) return x->handle < y->handle ? -1 : 1;
    return x->offset < y->offset ? -1 : x->offset > y->offset;
}
uint32_t g57m_fold_ranges(struct g57_range *r, uint32_t count, uint64_t gap) {
    uint32_t i = 1, n = 0;
    while (i < count && by_place(&r[i - 1], &r[i]) <= 0) i++;
    if (i < count) qsort(r, count, sizeof(*r), by_place);
    for (i = 0; i < count; i++) {
        struct g57_range *const last = n ? &r[n - 1] : NULL;
        const uint64_t end = last ? last->offset + last->bytes : 0;
        if (last && last->handle == r[i].handle && (r[i].offset <= end || r[i].offset - end <= gap)) {
            if (r[i].offset + r[i].bytes > end) last->bytes = r[i].offset + r[i].bytes - last->offset;
            last->access |= r[i].access;
        } else {
            r[n++] = r[i];
        }
    }
    return n;
}
static int by_handle(const void *a, const void *b) {
    const struct g57_surface *const x = a, *const y = b;
    return x->handle < y->handle ? -1 : x->handle > y->handle;
}
uint32_t g57m_fold_surfaces(struct g57_surface *s, uint32_t count) {
    uint32_t n = 0;
    if (count > 1) qsort(s, count, sizeof(*s), by_handle);
    for (uint32_t i = 0; i < count; i++) {
        if (n && s[n - 1].handle == s[i].handle)
            s[n - 1].access |= s[i].access;
        else
            s[n++] = s[i];
    }
    return n;
}
static int by_root(const void *a, const void *b) {
    const struct g57m_need *const x = a, *const y = b;
    return (uintptr_t)x->root < (uintptr_t)y->root ? -1 : (uintptr_t)x->root > (uintptr_t)y->root;
}
static uint32_t fold_needs(struct g57m_need *d, uint32_t count) {
    uint32_t n = 0;
    if (count > 1) qsort(d, count, sizeof(*d), by_root);
    for (uint32_t i = 0; i < count; i++) {
        if (n && d[n - 1].root == d[i].root)
            d[n - 1].access |= d[i].access;
        else
            d[n++] = d[i];
    }
    return n;
}
/* Range and surface of one use. Room is there. The kernel refuses a submission that says it writes where the GPU may not: then the unit faults by itself */
static void list(struct g57m_vec *ranges, struct g57m_vec *surfaces, const struct g57m_resource *r, uint32_t access, uint64_t offset, uint64_t bytes) {
    access &= r->writable ? G57_READS | G57_WRITES : G57_READS;
    if (!access) access = G57_READS;
    if (r->surface) VEC(*surfaces, struct g57_surface)[surfaces->count++] = (struct g57_surface){r->handle, access};
    if (!r->cached || offset >= r->bytes) return;
    if (!bytes || bytes > r->bytes - offset) bytes = r->bytes - offset;
    VEC(*ranges, struct g57_range)[ranges->count++] = (struct g57_range){r->handle, access, r->offset + offset, bytes};
}

/* ---- what it keeps ---- */

static uint32_t place_of(const void *p, uint32_t room) { return (uint32_t)(((uintptr_t)p >> 4) * 0x9e3779b97f4a7c15ull >> 32) & (room - 1); }
/* With the lock */
static bool keep(struct g57m_commands *c, void *object) {
    if (c->kepts * 2 >= c->kept_room) {
        const uint32_t room = c->kept_room ? c->kept_room * 2 : 32;
        void **const kept = calloc(room, sizeof(*kept));
        if (!kept) return false;
        for (uint32_t i = 0; i < c->kept_room; i++) {
            if (!c->kept[i]) continue;
            uint32_t k = place_of(c->kept[i], room);
            while (kept[k]) k = (k + 1) & (room - 1);
            kept[k] = c->kept[i];
        }
        free(c->kept);
        c->kept = kept, c->kept_room = room;
    }
    uint32_t k = place_of(object, c->kept_room);
    for (; c->kept[k]; k = (k + 1) & (c->kept_room - 1))
        if (c->kept[k] == object) return true;
    c->kept[k] = g57m_keep(object), c->kepts++;
    return true;
}
/* With the lock */
static bool failed(struct g57m_commands *c, enum g57m_error error, const char *why) {
    if (!c->error) c->error = error, c->why = why;
    return false;
}
static bool no_memory(struct g57m_commands *c) { return failed(c, G57M_NO_MEMORY, "no memory to encode"); }

bool g57m_commands_keep(struct g57m_commands *c, void *object) {
    if (!object) return true;
    pthread_mutex_lock(&c->lock);
    const bool good = keep(c, object) || no_memory(c);
    pthread_mutex_unlock(&c->lock);
    return good;
}
bool g57m_commands_bind(struct g57m_commands *c, void *object) { return !c->retains || g57m_commands_keep(c, object); }
void g57m_commands_fail(struct g57m_commands *c, enum g57m_error error, const char *why) {
    pthread_mutex_lock(&c->lock);
    failed(c, error, why);
    pthread_mutex_unlock(&c->lock);
}
void g57m_commands_give(struct g57m_commands *c, const struct g57m_piece *p) {
    pthread_mutex_lock(&c->lock);
    const bool good = g57m_vec_room(&c->give, 1, sizeof(*p));
    if (good) VEC(c->give, struct g57m_piece)[c->give.count++] = *p;
    if (!good) no_memory(c);
    pthread_mutex_unlock(&c->lock);
    if (!good) g57m_give(c->queue->device, p); /* nothing of this command buffer runs any more, so that is soon enough */
}
void g57m_commands_give_entries(struct g57m_commands *c, uint32_t handle, uint32_t entries) {
    pthread_mutex_lock(&c->lock);
    const bool good = g57m_vec_room(&c->entries, 1, sizeof(struct g57m_entries));
    if (good) VEC(c->entries, struct g57m_entries)[c->entries.count++] = (struct g57m_entries){handle, entries};
    if (!good) no_memory(c);
    pthread_mutex_unlock(&c->lock);
    if (!good) g57m_give_entries(c->queue->device, handle, entries);
}

/* ---- life ---- */

void g57m_commands_empty(struct g57m_commands *c) {
    struct g57m_device *const d = c->queue->device;
    for (uint32_t i = 0; i < 3; i++) g57m_blocks_give_now(&c->blocks[i]);
    for (uint32_t i = 0; i < c->give.count; i++) g57m_give_now(d, &VEC(c->give, struct g57m_piece)[i]);
    for (uint32_t i = 0; i < c->entries.count; i++) g57m_give_entries(d, VEC(c->entries, struct g57m_entries)[i].handle, VEC(c->entries, struct g57m_entries)[i].count);
    for (uint32_t i = 0; i < c->kept_room; i++) g57m_drop(c->kept[i]);
    free(c->kept), c->kept = NULL, c->kepts = c->kept_room = 0;
    struct g57m_vec *const all[] = {&c->give, &c->entries, &c->step, &c->unit, &c->need, &c->range, &c->surface, &c->fence, &c->set, &c->set_range, &c->set_surface};
    for (uint32_t i = 0; i < sizeof(all) / sizeof(*all); i++) empty(all[i]);
}
static void commands_gone(struct g57m_object *o) {
    struct g57m_commands *const c = (struct g57m_commands *)o;
    struct g57m_queue *const q = c->queue;
    g57m_commands_empty(c);
    pthread_mutex_destroy(&c->lock);
    free(c);
    g57m_drop(q);
}
struct g57m_commands *g57m_commands_make(struct g57m_queue *q, bool retains) {
    static const enum g57m_place place[3] = {G57M_JOBS, G57M_TABLES, G57M_LOCAL};
    struct g57m_commands *const c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    g57m_object_init(&c->object, commands_gone);
    pthread_mutex_init(&c->lock, NULL);
    c->queue = g57m_keep(q), c->retains = retains, c->end.encoder = ~0u;
    for (uint32_t i = 0; i < 3; i++) g57m_blocks_open(&c->blocks[i], q->device, place[i]);
    c->news[0].commands = c->news[1].commands = c, c->news[1].ended = true;
    return c;
}
struct g57m_device *g57m_commands_device(struct g57m_commands *c) { return c->queue->device; }
bool g57m_commands_retains(struct g57m_commands *c) { return c->retains; }
enum g57_priority g57m_commands_priority(struct g57m_commands *c) {
    return atomic_fetch_or(&c->queue->priority, G57M_FIXED) & ~G57M_FIXED;
}
struct g57m_blocks *g57m_commands_blocks(struct g57m_commands *c, enum g57m_place place) {
    return &c->blocks[place == G57M_JOBS ? 0 : place == G57M_TABLES ? 1 : 2];
}

/* ---- steps ---- */

bool g57m_add_unit(struct g57m_commands *c, const struct g57m_unit *u) {
    bool good = false;
    pthread_mutex_lock(&c->lock);
    if (c->error) goto out;
    if (!g57m_vec_room(&c->step, 1, sizeof(struct g57m_step)) || !g57m_vec_room(&c->unit, 1, sizeof(struct g57m_part_unit)) ||
        !g57m_vec_room(&c->need, u->uses, sizeof(struct g57m_need)) || !g57m_vec_room(&c->range, u->uses, sizeof(struct g57_range)) ||
        !g57m_vec_room(&c->surface, u->uses, sizeof(struct g57_surface)) || !g57m_vec_room(&c->fence, u->fences, sizeof(struct g57m_fence_use))) {
        no_memory(c);
        goto out;
    }
    struct g57m_part_unit p = {.item = u->item, .encoder = u->encoder, .jobs = u->item.first || u->item.fragment, .after_last = u->after_last,
                               .need = c->need.count, .range = c->range.count, .surface = c->surface.count, .fence = c->fence.count, .fences = u->fences};
    p.item.flags = 0, p.item.after = 0;
    for (uint32_t i = 0; p.jobs && i < u->uses; i++) {
        const struct g57m_use *const use = &u->use[i];
        if (!use->resource) continue;
        list(&c->range, &c->surface, use->resource, use->access, use->offset, use->bytes);
        if (use->resource->tracked && !use->residency) VEC(c->need, struct g57m_need)[c->need.count++] = (struct g57m_need){use->resource->root, use->access};
    }
    p.needs = fold_needs(VEC(c->need, struct g57m_need) + p.need, c->need.count - p.need);
    p.ranges = g57m_fold_ranges(VEC(c->range, struct g57_range) + p.range, c->range.count - p.range, 0);
    p.surfaces = g57m_fold_surfaces(VEC(c->surface, struct g57_surface) + p.surface, c->surface.count - p.surface);
    c->need.count = p.need + p.needs, c->range.count = p.range + p.ranges, c->surface.count = p.surface + p.surfaces;
    for (uint32_t i = 0; i < u->fences; i++) {
        if (!keep(c, u->fence[i].fence)) {
            no_memory(c);
            goto out;
        }
        VEC(c->fence, struct g57m_fence_use)[c->fence.count++] = u->fence[i];
    }
    VEC(c->step, struct g57m_step)[c->step.count++] = (struct g57m_step){.kind = G57M_UNIT, .unit = c->unit.count};
    VEC(c->unit, struct g57m_part_unit)[c->unit.count++] = p;
    good = true;
out:
    pthread_mutex_unlock(&c->lock);
    return good;
}
/* Also in one that has failed: others count on its signals */
bool g57m_add_event(struct g57m_commands *c, struct g57m_event *e, uint64_t value, bool signal) {
    pthread_mutex_lock(&c->lock);
    const bool good = g57m_vec_room(&c->step, 1, sizeof(struct g57m_step)) && keep(c, e);
    if (good)
        VEC(c->step, struct g57m_step)[c->step.count++] = (struct g57m_step){.kind = signal ? G57M_SIGNAL : G57M_WAIT, .timeline = e->handle, .value = value};
    else
        no_memory(c);
    pthread_mutex_unlock(&c->lock);
    return good;
}
bool g57m_add_residency(struct g57m_commands *c, struct g57m_list *set) {
    if (!set) return true;
    pthread_mutex_lock(&c->lock);
    bool there = false;
    for (uint32_t i = 0; i < c->set.count; i++) there |= VEC(c->set, struct g57m_list *)[i] == set;
    const bool good = there || (g57m_vec_room(&c->set, 1, sizeof(set)) && g57m_vec_room(&c->set_range, set->count, sizeof(struct g57_range)) &&
                                g57m_vec_room(&c->set_surface, set->count, sizeof(struct g57_surface)) && keep(c, set));
    if (good && !there) {
        VEC(c->set, struct g57m_list *)[c->set.count++] = set;
        for (uint32_t i = 0; i < set->count; i++) list(&c->set_range, &c->set_surface, set->resource[i], G57_READS | G57_WRITES, 0, 0);
    }
    if (!good) no_memory(c);
    pthread_mutex_unlock(&c->lock);
    return good;
}

/* ---- small objects ---- */

static void event_gone(struct g57m_object *o) {
    struct g57m_event *const e = (struct g57m_event *)o;
    g57k_free(e->device->kernel, e->handle);
    free(e);
}
struct g57m_event *g57m_event_make(struct g57m_device *d, uint32_t port) {
    struct g57m_event *const e = calloc(1, sizeof(*e));
    if (!e) return NULL;
    g57m_object_init(&e->object, event_gone);
    e->device = d;
    if (g57k_event(d->kernel, port, &e->handle) == G57K_OK) return e;
    free(e);
    return NULL;
}
static void fence_gone(struct g57m_object *o) { free(o); }
struct g57m_fence *g57m_fence_make(void) {
    struct g57m_fence *const f = calloc(1, sizeof(*f));
    if (f) g57m_object_init(&f->object, fence_gone);
    return f;
}
