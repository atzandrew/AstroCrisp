/* SPDX-License-Identifier: MIT */
/* From steps to submissions: parts, numbers, hazards, fences, ranges, surfaces, and what the kernel can't take yet.
 *
 * Numbers and order are made in one go under the order's lock, when the queue hands over its command buffers. Nothing is sent with that lock held, as the kernel
 * cleans the CPU's caches in that call: for each queue one thread sends at a time ('sending'), and one tells at a time ('telling'), so both keep their order. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "commands.h"

static const uint64_t kNeighbours = 4096;      /* ranges with less between them are listed as one: a call for each costs more than these lines */
static const uint64_t kPatience = 1000000;     /* in microseconds: so long the kernel may have no memory for a submission */

uint64_t g57m_now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}
static struct g57m_sent *sent(const struct g57m_queue *q, uint64_t number) { return &q->ring[number & (q->room - 1)]; }
uint64_t g57m_given(struct g57m_device *d) { return atomic_load(&d->order->given); }
uint64_t g57m_ended(struct g57m_device *d) { return atomic_load(&d->order->ended); }

/* ---- finding earlier work. All with the lock ---- */

static struct g57m_queue *queue_of(const struct g57m_order *o, uint32_t id) {
    struct g57m_queue *const q = id ? o->queue[id % G57M_QUEUES] : NULL;
    return q && q->id == id ? q : NULL;
}
/* The submission that did the work of a part. 0: it has ended */
static uint64_t number_of(const struct g57m_queue *q, uint64_t serial) {
    uint64_t low = q->read + 1, high = q->given + 1;
    while (low < high) {
        const uint64_t middle = low + (high - low) / 2;
        if (sent(q, middle)->serial < serial)
            low = middle + 1;
        else
            high = middle;
    }
    for (; low <= q->given && sent(q, low)->serial == serial; low++)
        if (sent(q, low)->main) return low;
    return 0;
}

static struct g57m_promise *promises(const struct g57m_order *o) { return VEC(o->promises, struct g57m_promise); }
static struct g57m_reader *loose(const struct g57m_order *o) { return VEC(o->loose, struct g57m_reader); }
/* What is certain to end: see commands.h. Once certain it stays so. The kernel is only asked where something would not be waited for otherwise: the CPU, another
 * program or work that has ended may have signalled the event */
static struct g57m_highest *highest(const struct g57m_order *o, uint32_t mask, uint32_t timeline) { /* its place, or the empty one where it belongs */
    struct g57m_highest *const all = VEC(o->highest, struct g57m_highest);
    uint32_t i = timeline * 0x9e3779b1u >> 7 & mask;
    while (all[i].timeline && all[i].timeline != timeline) i = (i + 1) & mask;
    return &all[i];
}
static void look_at_promises(struct g57m_order *o, bool ask) {
    struct g57m_promise *const p = promises(o);
    uint32_t mask = 7;
    while (mask < 2 * o->promises.count) mask = 2 * mask + 1; /* there is room, and always an empty place */
    for (bool more = true; more;) {
        more = false;
        uint32_t waits = 0;
        for (uint32_t i = 0; i < G57M_QUEUES; i++) o->stuck[i] = ~0ull;
        for (uint32_t i = 0; i < o->promises.count; i++) {
            uint64_t *const from = &o->stuck[p[i].queue % G57M_QUEUES];
            if (p[i].signal) continue;
            waits++;
            if (p[i].number < *from) *from = p[i].number;
        }
        if (!waits) break;
        /* The highest value of each event that is certain to come */
        memset(o->highest.at, 0, (mask + 1) * sizeof(struct g57m_highest));
        for (uint32_t i = 0; i < o->promises.count; i++) {
            if (!p[i].signal || !p[i].number || p[i].number >= o->stuck[p[i].queue % G57M_QUEUES]) continue;
            struct g57m_highest *const h = highest(o, mask, p[i].timeline);
            if (!h->timeline || h->value < p[i].value) *h = (struct g57m_highest){p[i].timeline, p[i].value};
        }
        /* A wait that is certain to end is of no more interest. The others stay in their order */
        uint32_t left = 0;
        for (uint32_t i = 0; i < o->promises.count; i++) {
            bool good = false;
            if (!p[i].signal) {
                const struct g57m_highest *const h = highest(o, mask, p[i].timeline);
                good = h->timeline && h->value >= p[i].value;
                if (ask && !good) good = g57k_wait(o->device->kernel, &(struct g57_point){p[i].timeline, G57_REACHED, p[i].value}, 1, true, 0) == G57K_OK;
            }
            if (!good) p[left++] = p[i];
            more |= good;
        }
        o->promises.count = left;
        ask = false; /* once is enough */
    }
    o->looked = true;
}
/* Before find(), and not again before remember(): an event may get its value at any moment, and remember() has to know what the unit really waits for */
static bool certain(const struct g57m_order *o, uint32_t id, uint64_t number) { return number < o->stuck[id % G57M_QUEUES]; }
/* There is room */
static void promise(struct g57m_order *o, const struct g57m_queue *q, const struct g57m_step *s) {
    promises(o)[o->promises.count++] = (struct g57m_promise){.timeline = s->timeline, .queue = q->id, .value = s->value, .number = s->kind == G57M_SIGNAL ? 0 : q->given + 1,
                                                             .serial = o->part.serial, .signal = s->kind == G57M_SIGNAL};
    o->looked = false;
}
/* What has ended is no longer of interest */
static void forget_promises(struct g57m_order *o) {
    for (uint32_t i = 0; i < o->promises.count;) {
        const struct g57m_queue *const q = queue_of(o, promises(o)[i].queue);
        if (!q || promises(o)[i].number <= q->read) promises(o)[i] = promises(o)[--o->promises.count];
        else i++;
    }
    for (uint32_t i = 0; i < o->loose.count;) {
        const struct g57m_queue *const q = queue_of(o, loose(o)[i].queue);
        if (!q || !number_of(q, loose(o)[i].serial)) loose(o)[i] = loose(o)[--o->loose.count];
        else i++;
    }
    o->looked = false;
}

/* What a unit has to wait for */
struct depends { uint64_t items; bool earlier; uint32_t points; struct { uint32_t place; uint64_t number; } point[G57M_QUEUES]; };

/* For work in part 'serial' of queue 'id'; 'items' are its places if that is the part which is being made */
static void after(struct g57m_order *o, const struct g57m_queue *q, struct depends *d, uint64_t serial, uint32_t id, uint64_t items) {
    if (!serial) return;
    if (serial == o->part.serial && o->part.open) {
        d->items |= items;
        return;
    }
    const struct g57m_queue *const other = queue_of(o, id);
    const uint64_t number = other ? number_of(other, serial) : 0;
    if (!number) return;
    if (other == q) {
        d->earlier = true;
        return;
    }
    const uint32_t place = id % G57M_QUEUES;
    if (q->waited_id[place] == id && q->waited[place] >= number) return; /* an earlier submission of this queue waits already, and this one is behind it */
    if (!certain(o, id, number) && !o->asked) look_at_promises(o, true), o->asked = true; /* all before this was certain already */
    if (!certain(o, id, number)) return;
    uint32_t i = 0;
    while (i < d->points && d->point[i].place != place) i++;
    if (i == d->points) d->point[d->points++].place = place, d->point[i].number = 0;
    if (d->point[i].number < number) d->point[i].number = number;
}
static struct g57m_reader *more_readers(const struct g57m_order *o) { return VEC(o->readers, struct g57m_reader); }
static bool has_ended(const struct g57m_order *o, uint64_t serial, uint32_t id) {
    if (serial == o->part.serial && o->part.open) return false;
    const struct g57m_queue *const q = queue_of(o, id);
    return !q || !number_of(q, serial);
}
/* A queue that has no order with others by resources: what it does stands in a list of its own, and not with the resource. Newest last */
static struct g57m_own *own(const struct g57m_queue *q, const struct g57m_resource *root) {
    for (uint32_t i = q->own.count; i--;)
        if (VEC(q->own, struct g57m_own)[i].root == root) return &VEC(q->own, struct g57m_own)[i];
    return NULL;
}
static void forget_own(const struct g57m_order *o, struct g57m_queue *q) {
    struct g57m_own *const all = VEC(q->own, struct g57m_own);
    for (uint32_t i = 0; i < q->own.count;)
        if (has_ended(o, all[i].writer, q->id) && has_ended(o, all[i].reader, q->id))
            all[i] = all[--q->own.count];
        else
            i++;
}
/* A write waits for all readers of its queue. Only the newest stands in the lists, and as long as that is in the part being made, the one before it counts as well */
static void after_reader(struct g57m_order *o, const struct g57m_queue *q, const struct g57m_resource *root, struct depends *d, uint64_t serial, uint32_t id,
                         uint64_t items) {
    after(o, q, d, serial, id, items);
    for (uint32_t i = 0; serial == o->part.serial && !d->earlier && i < o->part.read_before.count; i++)
        d->earlier = VEC(o->part.read_before, const struct g57m_resource *)[i] == root;
}
/* Newer work takes the place of this. Who comes behind would not wait for it any more if the newer one didn't either, or isn't certain to end itself. Room is there.
 * 'items' of these says whether it writes: reads don't wait for reads */
static void set_loose(struct g57m_order *o, const struct g57m_queue *q, const struct g57m_resource *root, uint64_t serial, uint32_t id, bool writes) {
    const struct g57m_queue *const other = serial && serial != o->part.serial ? queue_of(o, id) : NULL;
    const uint64_t number = other ? number_of(other, serial) : 0;
    if (number && ((other != q && !certain(o, id, number)) || !certain(o, q->id, q->given + 1))) loose(o)[o->loose.count++] = (struct g57m_reader){root, serial, id, writes};
}
/* The same reader's newer work. Room is there */
static void newer_reader(struct g57m_order *o, const struct g57m_queue *q, const struct g57m_resource *root, uint64_t *serial, uint64_t *items, uint64_t item) {
    struct g57m_part *const p = &o->part;
    if (*serial == p->serial) {
        *items |= item;
        return;
    }
    if (*serial && !has_ended(o, *serial, q->id)) VEC(p->read_before, const struct g57m_resource *)[p->read_before.count++] = root;
    if (!q->alone) set_loose(o, q, root, *serial, q->id, false);
    *serial = p->serial, *items = item;
}
static void depends_on(struct g57m_order *o, const struct g57m_queue *q, const struct g57m_need *n, struct depends *d) {
    if (q->alone) {
        const struct g57m_own *const w = own(q, n->root);
        if (w) after(o, q, d, w->writer, q->id, w->items[0]);
        if (w && n->access & G57_WRITES) after_reader(o, q, n->root, d, w->reader, q->id, w->items[1]);
        return;
    }
    const struct g57m_hazard *const h = &n->root->hazard;
    after(o, q, d, h->writer, h->writer_queue, h->scratch[0]);
    for (uint32_t i = 0; i < o->loose.count; i++)
        if (loose(o)[i].root == n->root && (loose(o)[i].items || n->access & G57_WRITES)) after(o, q, d, loose(o)[i].serial, loose(o)[i].queue, 0);
    if (!(n->access & G57_WRITES)) return;
    for (uint32_t i = 0; i < 4; i++) after_reader(o, q, n->root, d, h->reader[i], h->reader_queue[i], h->scratch[1]);
    for (uint32_t i = 0; i < o->readers.count; i++)
        if (more_readers(o)[i].root == n->root) after_reader(o, q, n->root, d, more_readers(o)[i].serial, more_readers(o)[i].queue, more_readers(o)[i].items);
}
/* Room for one more reader of each need is there, and in 'loose' for all whose place a write takes */
static void remember(struct g57m_order *o, struct g57m_queue *q, const struct g57m_need *n, uint64_t item) {
    struct g57m_hazard *const h = &n->root->hazard;
    const uint64_t serial = o->part.serial;
    if (q->alone) {
        struct g57m_own *w = own(q, n->root);
        if (!w) w = &VEC(q->own, struct g57m_own)[q->own.count++], *w = (struct g57m_own){.root = n->root};
        if (n->access & G57_WRITES)
            w->writer = serial, w->items[0] = item, w->reader = 0;
        else
            newer_reader(o, q, n->root, &w->reader, &w->items[1], item);
        return;
    }
    if (n->access & G57_WRITES) { /* whoever comes later waits for this, and this has waited for all before, but for what is loose */
        set_loose(o, q, n->root, h->writer, h->writer_queue, true);
        for (uint32_t i = 0; i < 4; i++) set_loose(o, q, n->root, h->reader[i], h->reader_queue[i], false);
        for (uint32_t i = 0; i < o->readers.count; i++)
            if (more_readers(o)[i].root == n->root) set_loose(o, q, n->root, more_readers(o)[i].serial, more_readers(o)[i].queue, false);
        h->writer = serial, h->writer_queue = q->id, h->scratch[0] = item, h->scratch[1] = 0;
        memset(h->reader, 0, sizeof(h->reader));
        for (uint32_t i = 0; i < o->readers.count;)
            if (more_readers(o)[i].root == n->root)
                more_readers(o)[i] = more_readers(o)[--o->readers.count];
            else
                i++;
        return;
    }
    uint32_t free = 4;
    for (uint32_t i = 0; i < 4; i++) {
        if (h->reader[i] && h->reader_queue[i] == q->id) {
            newer_reader(o, q, n->root, &h->reader[i], &h->scratch[1], item);
            return;
        }
        if (free == 4 && (!h->reader[i] || has_ended(o, h->reader[i], h->reader_queue[i]))) free = i;
    }
    for (uint32_t i = 0; i < o->readers.count;) {
        struct g57m_reader *const r = &more_readers(o)[i];
        if (r->root == n->root && r->queue == q->id) {
            newer_reader(o, q, n->root, &r->serial, &r->items, item);
            return;
        }
        if (has_ended(o, r->serial, r->queue))
            *r = more_readers(o)[--o->readers.count];
        else
            i++;
    }
    if (free < 4)
        h->reader[free] = serial, h->reader_queue[free] = q->id, h->scratch[1] = item;
    else
        more_readers(o)[o->readers.count++] = (struct g57m_reader){n->root, serial, q->id, item};
}

/* ---- parts. All with the lock ---- */

static bool ring_room(struct g57m_queue *q, uint64_t more) {
    uint64_t room = q->room ? q->room : 64;
    while (room < q->given - q->read + more + 1) room *= 2;
    if (room == q->room) return true;
    struct g57m_sent *const ring = room <= UINT32_MAX ? calloc(room, sizeof(*ring)) : NULL;
    if (!ring) return false;
    for (uint64_t n = q->read + 1; n <= q->given; n++) ring[n & (room - 1)] = *sent(q, n);
    free(q->ring);
    q->ring = ring, q->room = (uint32_t)room;
    return true;
}
/* One submission, into the ring. The lists are copied */
static void emit(struct g57m_queue *q, struct g57m_commands *c, const struct g57k_submission *from, bool main) {
    struct g57m_order *const o = q->device->order;
    const struct g57_submit *const h = &from->head;
    const size_t items = h->items * sizeof(struct g57_item), waits = h->waits * sizeof(struct g57_point), signals = h->signals * sizeof(struct g57_point),
                 surfaces = h->surfaces * sizeof(struct g57_surface), ranges = h->ranges * sizeof(struct g57_range);
    struct g57k_submission *const r = malloc(sizeof(*r) + items + waits + signals + surfaces + ranges);
    if (r) {
        char *at = (char *)(r + 1);
        *r = *from, r->head.queue = q->handle, r->head.flags = o->part.parts ? G57_CONTINUES : 0;
        /* In the order of their alignment: the surfaces' is 4, and a range needs 8 */
#define LIST(name, bytes) if (bytes) r->name = memcpy(at, from->name, bytes), at += bytes
        LIST(item, items);
        LIST(wait, waits);
        LIST(signal, signals);
        LIST(range, ranges);
        LIST(surface, surfaces);
#undef LIST
    } else if (!c->end.error) { /* it still has its number, and is sent without anything */
        c->end.error = G57M_NO_MEMORY, c->end.why = "no memory to submit", c->dropped = true;
    }
    *sent(q, ++q->given) = (struct g57m_sent){.serial = o->part.serial, .commands = g57m_keep(c), .request = r, .unit = o->part.unit, .main = main};
    o->part.parts++;
}
static void open_part(struct g57m_order *o) {
    struct g57m_part *const p = &o->part;
    p->open = true, p->serial = atomic_load(&o->given) + 1;
    atomic_store(&o->given, p->serial);
    p->items = p->waits = p->signals = p->surfaces = 0, p->range.count = p->read_before.count = 0;
}
static uint32_t fold(struct g57_range *r, uint32_t count) {
    count = g57m_fold_ranges(r, count, kNeighbours);
    return count > G57_RANGES ? g57m_fold_ranges(r, count, ~0ull) : count;
}
static void close_part(struct g57m_queue *q, struct g57m_commands *c) {
    struct g57m_part *const p = &q->device->order->part;
    struct g57_range *const range = VEC(p->range, struct g57_range);
    const uint32_t ranges = fold(range, p->range.count), own = ranges < G57_RANGES ? ranges : G57_RANGES;
    uint32_t waits = 0;
    /* A queue's submissions are admitted in their order, so what waits before also waits for those behind */
    for (; p->waits - waits > G57_POINTS; waits += G57_POINTS) emit(q, c, &(struct g57k_submission){.head.waits = G57_POINTS, .wait = p->wait + waits}, false);
    /* More ranges than fit: submissions before clean the caches, and those behind empty them of what the GPU wrote */
    uint32_t written = own;
    if (ranges > own) {
        struct g57_range part[G57_RANGES];
        for (uint32_t i = own; i < ranges; i += G57_RANGES) {
            const uint32_t n = ranges - i < G57_RANGES ? ranges - i : G57_RANGES;
            memcpy(part, range + i, n * sizeof(*part));
            for (uint32_t k = 0; k < n; k++) part[k].access = G57_READS;
            emit(q, c, &(struct g57k_submission){.head = {.waits = p->waits - waits, .ranges = n}, .wait = p->wait + waits, .range = part}, false);
            waits = p->waits;
        }
        for (uint32_t i = 0; i < p->items; i++) p->item[i].flags |= G57_AFTER_EARLIER;
        for (uint32_t i = own; i < ranges; i++)
            if (range[i].access & G57_WRITES) range[written++] = range[i];
    }
    const bool last = written == own;
    emit(q, c, &(struct g57k_submission){.head = {.items = p->items, .waits = p->waits - waits, .signals = last ? p->signals : 0, .surfaces = p->surfaces, .ranges = own},
                                         .item = p->item, .wait = p->wait + waits, .signal = p->signal, .surface = p->surface, .range = range}, true);
    for (uint32_t i = own; i < written; i += G57_RANGES) {
        const uint32_t n = written - i < G57_RANGES ? written - i : G57_RANGES;
        emit(q, c, &(struct g57k_submission){.head = {.signals = i + n == written ? p->signals : 0, .ranges = n}, .signal = p->signal, .range = range + i}, false);
    }
    struct g57m_order *const o = q->device->order;
    for (uint32_t i = o->promises.count; i-- && promises(o)[i].serial == p->serial;)
        if (promises(o)[i].signal) promises(o)[i].number = q->given, o->looked = false;
    p->open = false;
}
/* False: too many together with what is there, and nothing has changed */
static bool add_surfaces(struct g57m_part *p, const struct g57_surface *s, uint32_t count) {
    uint32_t n = p->surfaces;
    for (uint32_t pass = 0; pass < 2; pass++) {
        n = p->surfaces;
        for (uint32_t i = 0; i < count; i++) {
            uint32_t k = 0;
            while (k < p->surfaces && p->surface[k].handle != s[i].handle) k++;
            if (k < p->surfaces) {
                if (pass) p->surface[k].access |= s[i].access;
            } else if (n == G57_SURFACES) {
                return false;
            } else {
                if (pass) p->surface[n] = s[i];
                n++;
            }
        }
    }
    p->surfaces = n;
    return true;
}
/* The same. A single unit may have any number. Room for all of a command buffer's is there */
static bool add_ranges(struct g57m_part *p, const struct g57_range *r, uint32_t count) {
    const size_t size = sizeof(*r);
    struct g57_range *const range = VEC(p->range, struct g57_range);
    if (p->items && p->range.count + count > G57_RANGES) p->range.count = fold(range, p->range.count);
    if (p->items && p->range.count + count > G57_RANGES) {
        if (p->range.count > G57_RANGES) return false; /* of its first unit alone */
        struct g57_range *const trial = VEC(p->trial, struct g57_range);
        if (p->range.count) memcpy(trial, range, p->range.count * size);
        if (count) memcpy(trial + p->range.count, r, count * size);
        const uint32_t n = fold(trial, p->range.count + count);
        if (n > G57_RANGES) return false;
        memcpy(range, trial, n * size), p->range.count = n;
        return true;
    }
    if (count) memcpy(range + p->range.count, r, count * size);
    p->range.count += count;
    return true;
}
static void new_part(struct g57m_queue *q, struct g57m_commands *c) {
    close_part(q, c);
    open_part(q->device->order);
}

static void find(const struct g57m_queue *q, const struct g57m_commands *c, const struct g57m_part_unit *u, struct depends *d) {
    struct g57m_order *const o = q->device->order;
    const struct g57m_part *const p = &o->part;
    *d = (struct depends){0};
    if (!o->looked) look_at_promises(o, false);
    o->asked = false;
    for (uint32_t i = 0; i < u->needs; i++) depends_on(o, q, &VEC(c->need, struct g57m_need)[u->need + i], d);
    for (uint32_t i = 0; i < u->fences; i++) {
        const struct g57m_fence *const f = VEC(c->fence, struct g57m_fence_use)[u->fence + i].fence;
        /* An update also waits for the one before, so that whoever waits for the newest waits for all. Between queues a fence promises nothing */
        const bool all = f->item == ~0u;
        if (f->queue != q->id) continue;
        after(o, q, d, f->serial, f->queue, all ? ~0ull : 1ull << f->item);
        d->earlier |= all && f->serial == p->serial;
    }
    if (u->after_last && p->items) d->items |= 1ull << (p->items - 1);
}
static void add_unit(struct g57m_queue *q, struct g57m_commands *c, uint32_t n) {
    struct g57m_order *const o = q->device->order;
    struct g57m_part *const p = &o->part;
    const struct g57m_part_unit *const u = &VEC(c->unit, struct g57m_part_unit)[n];
    if (!u->jobs) { /* only fences: who waits for them waits for all before this */
        for (uint32_t i = 0; i < u->fences; i++) {
            const struct g57m_fence_use *const f = &VEC(c->fence, struct g57m_fence_use)[u->fence + i];
            if (f->update) f->fence->serial = p->serial, f->fence->queue = q->id, f->fence->item = ~0u;
        }
        return;
    }
    if (p->items == G57_ITEMS || p->signals) new_part(q, c);
    struct depends d;
    find(q, c, u, &d);
    if (p->items && d.points) new_part(q, c), find(q, c, u, &d);
    const struct g57_surface *const surface = VEC(c->surface, struct g57_surface) + u->surface;
    const struct g57_range *const range = VEC(c->range, struct g57_range) + u->range;
    for (;;) {
        if (!p->items) { /* that they fit was looked at before */
            p->unit = n;
            add_surfaces(p, VEC(c->set_surface, struct g57_surface), c->set_surface.count);
            add_ranges(p, VEC(c->set_range, struct g57_range), c->set_range.count);
        }
        if (add_surfaces(p, surface, u->surfaces) && add_ranges(p, range, u->ranges)) break;
        new_part(q, c), find(q, c, u, &d);
    }
    for (uint32_t i = 0; i < d.points; i++) {
        const struct g57m_queue *const other = o->queue[d.point[i].place];
        p->wait[p->waits++] = (struct g57_point){other->handle, G57_REACHED, d.point[i].number};
        q->waited_id[d.point[i].place] = other->id, q->waited[d.point[i].place] = d.point[i].number;
    }
    const uint32_t place = p->items++;
    p->item[place] = u->item;
    p->item[place].after = d.items & ((1ull << place) - 1), p->item[place].flags = d.earlier ? G57_AFTER_EARLIER : 0;
    for (uint32_t i = 0; i < u->needs; i++) remember(o, q, &VEC(c->need, struct g57m_need)[u->need + i], 1ull << place);
    for (uint32_t i = 0; i < u->fences; i++) {
        const struct g57m_fence_use *const f = &VEC(c->fence, struct g57m_fence_use)[u->fence + i];
        if (f->update) f->fence->serial = p->serial, f->fence->queue = q->id, f->fence->item = place;
    }
}
static void number(struct g57m_queue *q, struct g57m_commands *c) {
    struct g57m_part *const p = &q->device->order->part;
    p->parts = 0, p->unit = 0;
    forget_promises(q->device->order);
    open_part(q->device->order);
    for (uint32_t i = 0; i < c->step.count; i++) {
        const struct g57m_step *const s = &VEC(c->step, struct g57m_step)[i];
        if (s->kind == G57M_UNIT) {
            if (!c->error) add_unit(q, c, s->unit);
        } else if (s->kind == G57M_WAIT) {
            if (p->items || p->signals || p->waits == G57_POINTS) new_part(q, c);
            p->wait[p->waits++] = (struct g57_point){s->timeline, G57_REACHED, s->value};
            promise(q->device->order, q, s);
        } else {
            if (p->signals == G57_POINTS) new_part(q, c);
            p->signal[p->signals++] = (struct g57_point){s->timeline, G57_REACHED, s->value};
            promise(q->device->order, q, s);
        }
    }
    close_part(q, c);
    sent(q, q->given)->last = true;
}

/* ---- a command buffer, before the lock ---- */

/* One unit with more surfaces than a submission has can't be cut */
static bool surfaces_fit(const struct g57m_commands *c, const struct g57m_part_unit *u) {
    const struct g57_surface *const a = VEC(c->surface, struct g57_surface) + u->surface, *const b = VEC(c->set_surface, struct g57_surface);
    uint32_t n = 0;
    if (u->surfaces + c->set_surface.count <= G57_SURFACES) return true;
    for (uint32_t i = 0, k = 0; i < u->surfaces || k < c->set_surface.count; n++) { /* both are sorted */
        const uint32_t x = i < u->surfaces ? a[i].handle : ~0u, y = k < c->set_surface.count ? b[k].handle : ~0u;
        i += x <= y, k += y <= x;
    }
    return n <= G57_SURFACES;
}
/* How many submissions it can become at most, and ranges in one of them */
static void prepare(struct g57m_commands *c, uint64_t *submissions, uint32_t *ranges) {
    c->set_range.count = g57m_fold_ranges(VEC(c->set_range, struct g57_range), c->set_range.count, 0);
    c->set_surface.count = g57m_fold_surfaces(VEC(c->set_surface, struct g57_surface), c->set_surface.count);
    *submissions = 1 + c->step.count, *ranges = 0;
    for (uint32_t i = 0; i < c->unit.count; i++) {
        const struct g57m_part_unit *const u = &VEC(c->unit, struct g57m_part_unit)[i];
        const uint32_t n = u->ranges + c->set_range.count;
        if (!surfaces_fit(c, u)) g57m_commands_fail(c, G57M_UNSUPPORTED, "one encoder uses more than 256 surfaces");
        *submissions += 4 + 2 * (n / G57_RANGES); /* points, the unit, and what doesn't fit, before and behind */
        if (n > *ranges) *ranges = n;
    }
    *ranges += G57_RANGES; /* what is there when a unit comes */
}

/* ---- telling ---- */

static void add_news(struct g57m_queue *q, struct g57m_commands *c, bool ended) {
    struct g57m_news *const n = &c->news[ended];
    n->next = NULL, *q->news_end = n, q->news_end = &n->next;
}
static void news_scheduled(struct g57m_queue *q, struct g57m_commands *c) {
    if (!c->scheduled) c->scheduled = true, add_news(q, g57m_keep(c), false);
}
/* Takes over the reference */
static void news_ended(struct g57m_queue *q, struct g57m_commands *c) {
    news_scheduled(q, c);
    add_news(q, c, true);
}
void g57m_queue_tell(struct g57m_queue *q) {
    struct g57m_order *const o = q->device->order;
    pthread_mutex_lock(&o->lock);
    if (!q->telling) {
        q->telling = true;
        for (struct g57m_news *n; (n = q->news);) {
            if (!(q->news = n->next)) q->news_end = &q->news;
            pthread_mutex_unlock(&o->lock);
            struct g57m_commands *const c = n->commands;
            (n->ended ? q->calls->ended : q->calls->scheduled)(c);
            g57m_drop(c);
            pthread_mutex_lock(&o->lock);
        }
        q->telling = false;
    }
    pthread_mutex_unlock(&o->lock);
}

/* ---- what the kernel has done ---- */

static void result(struct g57m_commands *c, const struct g57m_sent *s, const struct g57_record *r) {
    struct g57m_end *const e = &c->end;
    if (r->gpu_start && !e->gpu_start) e->gpu_start = r->gpu_start;
    if (r->gpu_end > e->gpu_end) e->gpu_end = r->gpu_end;
    if (r->result == G57_OK || e->result || e->error) return; /* the first one counts */
    e->result = r->result, e->status = r->status, e->address = r->address;
    uint32_t item = r->item; /* units without jobs are no items */
    for (uint32_t i = s->unit; s->main && i < c->unit.count; i++) {
        const struct g57m_part_unit *const u = &VEC(c->unit, struct g57m_part_unit)[i];
        if (!u->jobs || item--) continue;
        e->encoder = u->encoder;
        break;
    }
}
void g57m_queue_look(struct g57m_queue *q) {
    struct g57m_order *const o = q->device->order;
    if (!q->page) return;
    /* 'finished' first: what has ended was admitted */
    uint64_t finished = __atomic_load_n(&q->page->finished, __ATOMIC_ACQUIRE), admitted = __atomic_load_n(&q->page->admitted, __ATOMIC_ACQUIRE);
    if (finished > q->sent) finished = q->sent; /* the GPU can be faster than the call that gave it the work: whoever is in there looks again afterwards */
    const uint64_t by_kernel = finished;
    if (o->gone && !q->sending) finished = q->given; /* the GPU has no power, or the kernel has let go of us: nothing of it will run any more */
    if (admitted < finished) admitted = finished;
    if (admitted > q->given) admitted = q->given;
    for (; q->scheduled < admitted; q->scheduled++)
        if (sent(q, q->scheduled + 1)->last) news_scheduled(q, sent(q, q->scheduled + 1)->commands);
    const bool some = q->read < finished;
    while (q->read < finished) {
        const uint64_t n = q->read + 1;
        struct g57m_sent *const s = sent(q, n);
        struct g57m_commands *const c = s->commands;
        struct g57_record r = {.result = G57_GPU_GONE, .item = ~0u};
        if (n <= by_kernel) {
            const volatile struct g57_record *const from = &q->page->record[n % G57_RECORDS];
            r = (struct g57_record){from->number, from->result, from->status, from->item, 0, from->address, from->gpu_start, from->gpu_end, {0}};
        } else {
            c->end.raise = true;
        }
        result(c, s, &r);
        free(s->request);
        const bool last = s->last;
        *s = (struct g57m_sent){0};
        q->read = n;
        /* Each submission has a reference. The last one's goes with the news, and the others can't be the last there are */
        if (last)
            news_ended(q, c);
        else
            atomic_fetch_sub_explicit(&c->object.references, 1, memory_order_release);
    }
    if (q->sent < q->read) q->sent = q->read;
    if (!some) return;
    uint64_t ended = atomic_load(&o->given);
    for (uint32_t i = 0; i < G57M_QUEUES; i++) {
        const struct g57m_queue *const k = o->queue[i];
        if (k && k->read < k->given && sent(k, k->read + 1)->serial <= ended) ended = sent(k, k->read + 1)->serial - 1;
    }
    atomic_store(&o->ended, ended);
}

/* ---- sending ---- */

static void give_up(struct g57m_commands *c, enum g57m_error error, const char *why) {
    if (!c->end.error && !c->end.result) c->end.error = error, c->end.why = why;
    c->dropped = true;
}
void g57m_queue_send(struct g57m_queue *q) {
    struct g57m_order *const o = q->device->order;
    pthread_mutex_lock(&o->lock);
    if (q->sending) { /* whoever does it looks again before it stops */
        pthread_mutex_unlock(&o->lock);
        return;
    }
    q->sending = true;
    uint32_t bare = 0; /* 1: without items, which the kernel refused; 2: without anything */
    for (;;) {
        /* Before the decision to stop, and never after it: where all that was sent has ended, nobody would wait for anything and send the rest */
        g57m_queue_look(q);
        if (o->gone || q->sent == q->given || q->sent - q->read >= G57_UNFINISHED) break; /* so no record is lost either: there are more than that */
        const uint64_t n = q->sent + 1;
        struct g57m_sent *const s = sent(q, n);
        struct g57m_commands *const c = s->commands;
        struct g57k_submission now = s->request ? *s->request : (struct g57k_submission){.head.queue = q->handle};
        struct g57k_submission *const request = s->request;
        const bool dropped = c->dropped || bare;
        pthread_mutex_unlock(&o->lock);
        if (dropped) now.head.items = now.head.surfaces = now.head.ranges = 0;
        if (bare > 1) now.head.waits = now.head.signals = 0;
        uint64_t number = 0;
        const enum g57k_result r = g57k_submit(q->device->kernel, &now, &number);
        pthread_mutex_lock(&o->lock);
        if (r == G57K_OK && number == n) {
            sent(q, n)->request = NULL, q->sent = n, q->full_since = 0, bare = 0;
            free(request);
        } else if (r == G57K_FULL || r == G57K_BUSY) {
            if (!q->full_since) q->full_since = g57m_now_us();
            break;
        } else if (r == G57K_NO_MEMORY) {
            const uint64_t time = g57m_now_us();
            if (!q->full_since) q->full_since = time;
            if (dropped || time - q->full_since < kPatience) break; /* something may end, and give some back */
            give_up(c, G57M_NO_MEMORY, "no memory for a submission");
        } else if (r == G57K_REFUSED && bare < 2) {
            give_up(c, G57M_INVALID, "the driver refused it: something that it uses is gone");
            bare = dropped ? 2 : 1;
        } else { /* numbers that don't fit would mix up everything behind */
            o->gone = true;
        }
    }
    q->sending = false;
    if (o->gone) g57m_queue_look(q);
    struct g57_point kick[G57M_WAITERS];
    const uint32_t kicks = g57m_waiter_kick(q, kick);
    pthread_mutex_unlock(&o->lock);
    for (uint32_t i = 0; i < kicks; i++) g57k_signal(q->device->kernel, kick[i].timeline, kick[i].value);
}

/* ---- queues ---- */

/* The kernel's queue is made when the first work comes, as its level can't change any more then */
static bool open_queue(struct g57m_queue *q) {
    struct g57m_order *const o = q->device->order;
    bool good = true;
    pthread_mutex_lock(&q->opening);
    if (!q->handle) {
        struct g57k *const k = q->device->kernel;
        const enum g57_priority p = atomic_fetch_or(&q->priority, G57M_FIXED) & ~G57M_FIXED;
        uint32_t handle = 0, place = 0;
        const volatile struct g57_queue_page *page = NULL;
        enum g57k_result r = g57k_queue(k, p, &handle, &page);
        if (r == G57K_REFUSED && p == G57_HIGHEST_PRIORITY) r = g57k_queue(k, G57_NORMAL, &handle, &page); /* that is for the window server */
        good = r == G57K_OK;
        pthread_mutex_lock(&o->lock);
        if (r == G57K_GONE) o->gone = true;
        while (good && place < G57M_QUEUES && o->queue[place]) place++;
        if ((good &= place < G57M_QUEUES)) {
            q->id = ++o->ids * G57M_QUEUES + place; /* never 0, and not used again for 64 million queues */
            q->handle = handle, q->page = page;
            o->queue[place] = q;
        }
        pthread_mutex_unlock(&o->lock);
        if (good && !g57m_waiter_start(o, place)) {
            good = false;
            pthread_mutex_lock(&o->lock);
            o->queue[place] = NULL, q->handle = 0, q->page = NULL;
            pthread_mutex_unlock(&o->lock);
        }
        if (!good && handle) g57k_free(k, handle);
    }
    pthread_mutex_unlock(&q->opening);
    return good;
}
static void queue_gone(struct g57m_object *object) {
    struct g57m_queue *const q = (struct g57m_queue *)object;
    struct g57m_order *const o = q->device->order;
    if (q->handle) {
        pthread_mutex_lock(&o->lock);
        o->queue[q->id % G57M_QUEUES] = NULL;
        pthread_mutex_unlock(&o->lock);
        g57k_free(q->device->kernel, q->handle);
    }
    pthread_mutex_destroy(&q->opening);
    free(q->ring), free(q->own.at);
    free(q);
}
struct g57m_queue *g57m_queue_make(struct g57m_device *d, const struct g57m_queue_calls *calls, void *user, bool alone) {
    struct g57m_queue *const q = calloc(1, sizeof(*q));
    if (!q) return NULL;
    g57m_object_init(&q->object, queue_gone);
    pthread_mutex_init(&q->opening, NULL);
    atomic_init(&q->priority, G57_NORMAL);
    q->device = d, q->calls = calls, q->user = user, q->alone = alone, q->news_end = &q->news;
    return q;
}
bool g57m_queue_priority(struct g57m_queue *q, enum g57_priority p) {
    uint32_t old = atomic_load(&q->priority);
    while (!(old & G57M_FIXED))
        if (atomic_compare_exchange_weak(&q->priority, &old, (uint32_t)p)) return true;
    return (old & ~G57M_FIXED) == (uint32_t)p;
}
void g57m_submit(struct g57m_queue *q, struct g57m_commands *const *c, uint32_t count) {
    struct g57m_order *const o = q->device->order;
    const bool open = open_queue(q);
    for (uint32_t i = 0; i < count; i++) {
        uint64_t submissions;
        uint32_t ranges;
        prepare(c[i], &submissions, &ranges);
        pthread_mutex_lock(&o->lock);
        struct g57m_part *const p = &o->part;
        p->range.count = p->trial.count = 0;
        bool good = open;
        if (q->alone) forget_own(o, q);
        if (good && !c[i]->error &&
            !(ring_room(q, submissions) && g57m_vec_room(&p->range, ranges, sizeof(struct g57_range)) && g57m_vec_room(&p->trial, ranges, sizeof(struct g57_range)) &&
              g57m_vec_room(&p->read_before, c[i]->need.count, sizeof(struct g57m_resource *)) &&
              g57m_vec_room(&o->loose, 5 * c[i]->need.count + o->readers.count, sizeof(struct g57m_reader)) &&
              (q->alone ? g57m_vec_room(&q->own, c[i]->need.count, sizeof(struct g57m_own)) : g57m_vec_room(&o->readers, c[i]->need.count, sizeof(struct g57m_reader)))))
            c[i]->error = G57M_NO_MEMORY, c[i]->why = "no memory to submit";
        good = good && ring_room(q, 1 + c[i]->step.count) && g57m_vec_room(&o->promises, c[i]->step.count, sizeof(struct g57m_promise)) &&
               g57m_vec_room(&o->highest, 4 * (o->promises.count + c[i]->step.count) + 8, sizeof(struct g57m_highest));
        c[i]->end.error = c[i]->error, c[i]->end.why = c[i]->why;
        if (good) {
            number(q, c[i]);
        } else { /* there is no way to the kernel: no numbers, no memory */
            if (!c[i]->end.error) c[i]->end.error = G57M_NO_MEMORY, c[i]->end.why = o->gone ? "the GPU is gone" : "no queue for this command buffer";
            if (o->gone) c[i]->end.result = G57_GPU_GONE, c[i]->end.error = G57M_NO_ERROR;
            c[i]->end.raise = true;
            news_ended(q, g57m_keep(c[i]));
        }
        pthread_mutex_unlock(&o->lock);
        if (good) g57m_queue_send(q);
        g57m_queue_tell(q);
    }
}

/* ---- the device ---- */

bool g57m_order_open(struct g57m_device *d) {
    struct g57m_order *const o = calloc(1, sizeof(*o));
    if (!o) return false;
    o->device = d;
    pthread_mutex_init(&o->lock, NULL);
    d->order = o;
    return true;
}
void g57m_order_close(struct g57m_device *d) {
    struct g57m_order *const o = d->order;
    g57m_waiters_stop(o);
    pthread_mutex_destroy(&o->lock);
    free(o->part.range.at), free(o->part.trial.at), free(o->part.read_before.at), free(o->readers.at), free(o->loose.at), free(o->promises.at), free(o->highest.at);
    free(o);
    d->order = NULL;
}
