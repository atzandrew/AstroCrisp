/* SPDX-License-Identifier: MIT */
/* In place of kernel_mach.c: a kernel that does everything as late and in as strange an order as kext/g57/g57_calls.h allows, and refuses everything else. It
 * works only when the test says so, one thing at a time */
#pragma once
#include "commands_program.h"

static const bool kernel_shows_all = true;
enum { MOST_HANDLES = 4096, KEPT = G57_UNFINISHED + 1 };
enum { FREE, MEMORY, QUEUE, TIMELINE, EVENT };
struct work {
    struct g57_submit head;
    struct g57_item item[G57_ITEMS];
    struct g57_point wait[G57_POINTS], signal[G57_POINTS];
    struct g57_surface surface[G57_SURFACES];
    struct g57_range range[G57_RANGES];
    uint64_t began, over;
    uint32_t result, bad;
};
struct line { /* a queue */
    uint32_t handle, priority;
    bool there;
    uint64_t given;
    struct g57_queue_page page;
    struct work work[KEPT];
};
static struct { uint8_t kind; uint32_t at; volatile uint64_t value; } handle[MOST_HANDLES];
static struct line *line[QUEUES + 4];
static uint32_t lines, objects, full_every, memory_every, refuse_every;
static uint32_t die_after; /* so many steps. 0: never */
static bool may_be_high, dead, no_memory; /* the GPU is gone; there is none for submissions with items */
static uint64_t submissions, longest, most_points, fulls;
static uint64_t event_value[EVENTS + 1];
static pthread_cond_t something = PTHREAD_COND_INITIALIZER;
static bool newest;
static pthread_t test_thread;
static bool kernel_step(void);
static struct g57_info info = {.version = G57_VERSION};

static uint32_t new_handle(uint8_t kind, uint32_t at) {
    static uint32_t last;
    for (uint32_t i = 0; i < MOST_HANDLES; i++) {
        last = last % (MOST_HANDLES - 1) + 1;
        if (!handle[last].kind) return handle[last].kind = kind, handle[last].at = at, handle[last].value = 0, objects++, last;
    }
    abort();
}
static uint64_t kernel_event_value(uint32_t e) { return event_value[e]; }
static uint64_t kernel_chain(uint32_t unit) { return ((uint64_t)unit + 1) << 32; }
static struct work *work_of(struct line *l, uint64_t n) { return &l->work[n % KEPT]; }

/* ---- the calls ---- */

enum g57k_result g57k_open(uint32_t service, uint32_t type, struct g57k **to) { return *to = (struct g57k *)&info, G57K_OK; }
void g57k_close(struct g57k *k) {}
const struct g57_info *g57k_info(const struct g57k *k) { return &info; }
enum g57k_result g57k_memory(struct g57k *k, uint64_t address, uint64_t bytes, enum g57_kind kind, enum g57_cpu cpu, struct g57_memory_made *made) {
    pthread_mutex_lock(&world);
    *made = (struct g57_memory_made){.cpu = 4096, .bytes = bytes, .handle = new_handle(MEMORY, ~0u)};
    pthread_mutex_unlock(&world);
    return G57K_OK;
}
enum g57k_result g57k_surface(struct g57k *k, uint64_t a, uint32_t s, bool w, struct g57_memory_made *m) { return G57K_REFUSED; }
enum g57k_result g57k_import(struct g57k *k, uint64_t a, void *c, uint64_t b, bool w, struct g57_memory_made *m) { return G57K_REFUSED; }
enum g57k_result g57k_purge(struct g57k *k, uint32_t h, enum g57_purge s, enum g57_purge *b) { return G57K_REFUSED; }
enum g57k_result g57k_heap(struct g57k *k, uint64_t a, uint64_t b, uint32_t *h) { return G57K_REFUSED; }
enum g57k_result g57k_counters(struct g57k *k, struct g57_counters *to) { return G57K_REFUSED; }
enum g57k_result g57k_queue(struct g57k *k, enum g57_priority p, uint32_t *to, const volatile struct g57_queue_page **page) {
    if (p == G57_HIGHEST_PRIORITY && !may_be_high) return G57K_REFUSED;
    pthread_mutex_lock(&world);
    uint32_t i = 0;
    while (i < lines && line[i]->there) i++;
    if (i == lines) line[lines++] = malloc(sizeof(struct line));
    struct line *const l = line[i];
    l->there = true, l->given = 0, l->priority = p, memset(&l->page, 0, sizeof(l->page));
    *to = l->handle = new_handle(QUEUE, i), *page = &l->page;
    pthread_mutex_unlock(&world);
    return G57K_OK;
}
enum g57k_result g57k_timeline(struct g57k *k, uint32_t *to, const volatile uint64_t **value) {
    pthread_mutex_lock(&world);
    *to = new_handle(TIMELINE, 0), *value = &handle[*to].value;
    pthread_mutex_unlock(&world);
    return G57K_OK;
}
enum g57k_result g57k_event(struct g57k *k, uint32_t port, uint32_t *to) {
    pthread_mutex_lock(&world);
    *to = new_handle(EVENT, port);
    pthread_mutex_unlock(&world);
    return G57K_OK;
}
enum g57k_result g57k_signal(struct g57k *k, uint32_t t, uint64_t value) {
    pthread_mutex_lock(&world);
    RIGHT(t < MOST_HANDLES && handle[t].kind == TIMELINE, "a signal for %u", t);
    if (handle[t].value < value) handle[t].value = value;
    pthread_cond_broadcast(&something);
    pthread_mutex_unlock(&world);
    return G57K_OK;
}
void g57k_free(struct g57k *k, uint32_t h) {
    pthread_mutex_lock(&world);
    RIGHT(h && h < MOST_HANDLES && handle[h].kind, "handle %u is given back and isn't there", h);
    if (handle[h].kind == QUEUE) {
        struct line *const l = line[handle[h].at];
        RIGHT(dead || l->page.finished == l->given, "a queue goes with %llu of %llu finished", (unsigned long long)l->page.finished, (unsigned long long)l->given);
        l->there = false;
    }
    handle[h].kind = FREE, objects--;
    pthread_mutex_unlock(&world);
}
static bool reached(const struct g57_point *p) {
    const uint32_t at = handle[p->timeline].at;
    switch (handle[p->timeline].kind) {
    case QUEUE: return (p->kind == G57_ADMITTED ? line[at]->page.admitted : line[at]->page.finished) >= p->value;
    case TIMELINE: return handle[p->timeline].value >= p->value;
    case EVENT: return event_value[at] >= p->value;
    default: return true; /* whoever waits for what is gone goes on */
    }
}
enum g57k_result g57k_wait(struct g57k *k, const struct g57_point *point, uint32_t points, bool all, uint64_t timeout_us) {
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    if (timeout_us != ~0ull) until.tv_nsec += timeout_us % 1000000 * 1000, until.tv_sec += timeout_us / 1000000 + until.tv_nsec / 1000000000, until.tv_nsec %= 1000000000;
    pthread_mutex_lock(&world);
    RIGHT(points && points <= G57_WAIT_POINTS, "%u points to wait for", points);
    for (;;) {
        uint32_t n = 0;
        if (dead) return pthread_mutex_unlock(&world), G57K_GONE;
        for (uint32_t i = 0; i < points; i++) n += reached(&point[i]);
        if (all ? n == points : n > 0) return pthread_mutex_unlock(&world), G57K_OK;
        if (!timeout_us) { /* and what was asked for comes right after the answer */
            pthread_mutex_unlock(&world);
            for (uint32_t i = 0; pthread_equal(pthread_self(), test_thread) && i < 3; i++) kernel_step();
            return G57K_TIMED_OUT;
        }
        if (timeout_us == ~0ull) pthread_cond_wait(&something, &world);
        else if (pthread_cond_timedwait(&something, &world, &until)) return pthread_mutex_unlock(&world), G57K_TIMED_OUT;
    }
}
static uint32_t of_item(const struct g57_item *i) { return (uint32_t)(i->first >> 32) - 1; }
/* A wait for another queue has to be for the first item, and for something in that very submission: else what nobody has to wait for is held up */
static uint32_t with_reason;
static void look_for_reasons(const struct work *w) {
    for (uint32_t i = 0; i < w->head.waits; i++) {
        if (handle[w->wait[i].timeline].kind != QUEUE || !w->head.items) continue;
        struct line *const other = line[handle[w->wait[i].timeline].at];
        const struct work *const o = work_of(other, w->wait[i].value);
        if (w->wait[i].value > other->given || w->wait[i].value + KEPT <= other->given || !o->head.items) continue;
        const struct unit *const u = &units[of_item(&w->item[0])];
        bool reason = false;
        for (uint32_t k = 0; k < o->head.items; k++) reason |= conflict(&units[of_item(&o->item[k])], u);
        with_reason += reason;
        if (!reason) { show_unit(of_item(&w->item[0])); for (uint32_t k = 0; k < o->head.items; k++) show_unit(of_item(&o->item[k])); }
        RIGHT(reason, "unit %u waits for submission %llu of another queue, and for nothing in it", of_item(&w->item[0]), (unsigned long long)w->wait[i].value);
    }
}
static uint32_t sometimes; /* 'any' belongs to the test's thread */
static uint64_t all_over_at; /* in the call that gives a queue its submission of this number, everything ends. 0: never */
enum g57k_result g57k_submit(struct g57k *k, const struct g57k_submission *s, uint64_t *number) {
    const struct g57_submit *const h = &s->head;
    enum g57k_result r = G57K_OK;
    pthread_mutex_lock(&world);
    RIGHT(handle[h->queue].kind == QUEUE, "handle %u is no queue", h->queue);
    RIGHT(h->items <= G57_ITEMS && h->waits <= G57_POINTS && h->signals <= G57_POINTS && h->surfaces <= G57_SURFACES && h->ranges <= G57_RANGES, "%u items, %u waits, %u signals, %u surfaces, %u ranges",
          h->items, h->waits, h->signals, h->surfaces, h->ranges);
    struct line *const l = line[handle[h->queue].at];
    sometimes++;
    if (dead) r = G57K_GONE;
    else if (l->given - l->page.finished >= G57_UNFINISHED || (full_every && sometimes % full_every == 0)) r = G57K_FULL, fulls++;
    else if (memory_every && sometimes % memory_every == 0) r = G57K_NO_MEMORY;
    else if (no_memory && h->items) r = G57K_NO_MEMORY;
    else if (refuse_every && h->items && sometimes % refuse_every == 0) {
        for (uint32_t i = 0; i < h->items; i++) {
            struct unit *const u = &units[(uint32_t)(s->item[i].first >> 32) - 1];
            u->refused = buffers[u->buffer].refused = true;
        }
        r = G57K_REFUSED;
    }
    if (!r) {
        struct work *const w = work_of(l, ++l->given);
        *number = l->given, submissions++;
        w->head = *h, w->began = w->over = 0, w->result = G57_OK, w->bad = ~0u;
        if (h->items) memcpy(w->item, s->item, h->items * sizeof(*s->item));
        if (h->waits) memcpy(w->wait, s->wait, h->waits * sizeof(*s->wait));
        if (h->signals) memcpy(w->signal, s->signal, h->signals * sizeof(*s->signal));
        if (h->surfaces) memcpy(w->surface, s->surface, h->surfaces * sizeof(*s->surface));
        if (h->ranges) memcpy(w->range, s->range, h->ranges * sizeof(*s->range));
        for (uint32_t i = 0; i < h->items; i++) RIGHT(w->item[i].first && !(w->item[i].after >> i), "item %u waits for %llx", i, (unsigned long long)w->item[i].after);
        for (uint32_t i = 0; i < h->waits; i++) RIGHT(handle[w->wait[i].timeline].kind && w->wait[i].timeline != h->queue && !w->wait[i].kind, "waits for %u", w->wait[i].timeline);
        for (uint32_t i = 0; i < h->signals; i++) RIGHT(handle[w->signal[i].timeline].kind == EVENT, "signals %u", w->signal[i].timeline);
        for (uint32_t i = 0; i < h->ranges; i++) {
            RIGHT(handle[w->range[i].handle].kind == MEMORY && w->range[i].bytes && w->range[i].offset + w->range[i].bytes <= 4 * BLOCK, "range of %u", w->range[i].handle);
            RIGHT(!(w->range[i].access & G57_WRITES) || resources[handle[w->range[i].handle].at].writable, "range of %u, which the GPU may not write", w->range[i].handle);
            for (uint32_t n = 0; n < i; n++) RIGHT(w->range[n].handle != w->range[i].handle || w->range[n].offset != w->range[i].offset, "a range twice");
        }
        look_for_reasons(w);
        if (most_points < h->waits) most_points = h->waits;
        if (longest < h->items) longest = h->items;
    }
    const bool quick = !r && (sometimes % 61 == 0 || *number == all_over_at) && pthread_equal(pthread_self(), test_thread);
    pthread_mutex_unlock(&world);
    if (quick) { /* all is over before the caller knows the number, and the waiting thread has seen it */
        while (kernel_step()) {}
        usleep(200);
    }
    return r;
}

/* ---- the GPU. With 'world' ---- */

static void touch(const struct work *w, bool after) {
    for (uint32_t i = 0; i < w->head.ranges; i++) {
        const struct g57_range *const r = &w->range[i];
        const uint32_t from = block_of[handle[r->handle].at];
        for (uint64_t n = r->offset / BLOCK; n * BLOCK < r->offset + r->bytes; n++)
            if (!after) memory[from + n].cleaned = now;
            else if (r->access & G57_WRITES) memory[from + n].forgotten = now;
    }
}
static bool admit(struct line *l) {
    const uint64_t n = l->page.admitted + 1;
    if (n > l->given) return false;
    struct work *const w = work_of(l, n);
    for (uint32_t i = 0; i < w->head.waits; i++)
        if (!reached(&w->wait[i])) return false;
    now++, touch(w, false);
    __atomic_store_n(&l->page.admitted, n, __ATOMIC_RELEASE);
    return true;
}
static bool begin(struct line *l, uint64_t n) {
    struct work *const w = work_of(l, n);
    const bool first = l->page.finished + 1 == n; /* all before it have ended */
    const uint64_t all = w->head.items == 64 ? ~0ull : (1ull << w->head.items) - 1;
    if (w->head.flags & G57_CONTINUES) {
        if (!first) return false;
        if (n > 1 && l->page.record[(n - 1) % G57_RECORDS].result && !w->began && w->over != all) {
            for (uint32_t i = 0; i < w->head.items; i++) unit_dropped(of_item(&w->item[i]));
            return w->over = all, w->result = G57_CANCELLED, true;
        }
    }
    uint64_t ready = 0;
    for (uint32_t i = 0; i < w->head.items; i++)
        if (!(w->began >> i & 1) && !(w->over >> i & 1) && (w->item[i].after & ~w->over) == 0 && (first || !(w->item[i].flags & G57_AFTER_EARLIER))) ready |= 1ull << i;
    if (!ready) return false;
    uint32_t i = 63 - (uint32_t)__builtin_clzll(ready);
    while (!newest && (!(ready >> i & 1) || (ready & ((1ull << i) - 1) && any(2)))) i = i ? i - 1 : 63;
    const struct unit *const u = &units[of_item(&w->item[i])];
    unit_begins(of_item(&w->item[i]));
    for (uint32_t k = 0; k < u->uses; k++) {
        const struct g57m_resource *const r = &resources[u->use[k].resource];
        bool named = !r->surface;
        for (uint32_t m = 0; m < w->head.surfaces; m++) named |= w->surface[m].handle == r->handle && (w->surface[m].access & u->use[k].access) == u->use[k].access;
        RIGHT(named, "unit %u uses a surface that isn't named", of_item(&w->item[i]));
    }
    return w->began |= 1ull << i, true;
}
static bool end(struct line *l, uint64_t n) {
    struct work *const w = work_of(l, n);
    const uint64_t all = w->head.items == 64 ? ~0ull : (1ull << w->head.items) - 1, running = w->began & ~w->over;
    if (running) {
        uint32_t i = any(64);
        while (!(running >> i & 1)) i = (i + 1) % 64;
        const uint32_t u = of_item(&w->item[i]);
        unit_ends(u, !units[u].fails);
        w->over |= 1ull << i;
        if (units[u].fails && !w->result) { /* what hasn't begun doesn't any more */
            w->result = G57_JOB_FAULT, w->bad = i;
            for (uint32_t k = 0; k < w->head.items; k++)
                if (!(w->began >> k & 1)) unit_dropped(of_item(&w->item[k])), w->over |= 1ull << k;
        }
        return true;
    }
    if (w->over != all || l->page.finished + 1 != n) return false;
    if ((w->head.flags & G57_CONTINUES) && !w->head.items && n > 1 && l->page.record[(n - 1) % G57_RECORDS].result) w->result = G57_CANCELLED;
    now++, touch(w, true);
    for (uint32_t i = 0; i < w->head.signals; i++) {
        const uint32_t e = handle[w->signal[i].timeline].at;
        event_raised(e, w->signal[i].value, event_value[e]);
        if (event_value[e] < w->signal[i].value) event_value[e] = w->signal[i].value;
    }
    l->page.record[n % G57_RECORDS] = (struct g57_record){.number = n, .result = w->result, .item = w->bad, .gpu_start = now, .gpu_end = now + 1};
    __atomic_store_n(&l->page.finished, n, __ATOMIC_RELEASE);
    return true;
}
static bool kernel_step(void) {
    bool some = false;
    pthread_mutex_lock(&world);
    if (die_after && !--die_after) dead = world_gone = true, pthread_cond_broadcast(&something);
    if (dead) return pthread_mutex_unlock(&world), false;
    const uint32_t kind = any(3), from = lines ? any(lines) : 0;
    for (uint32_t t = 0; t < 3 && !some; t++)
        for (uint32_t i = 0; i < lines && !some; i++) {
            struct line *const l = line[(from + i) % lines];
            if (!l->there) continue;
            const uint32_t what = (kind + t) % 3;
            if (!what) some = admit(l);
            for (uint64_t n = l->page.admitted; what && !some && n > l->page.finished; n--) some = what == 1 ? begin(l, n) : end(l, n);
        }
    if (some) pthread_cond_broadcast(&something);
    pthread_mutex_unlock(&world);
    return some;
}
static void kernel_signal_event(uint32_t e, uint64_t value) {
    pthread_mutex_lock(&world);
    if (event_value[e] < value) event_value[e] = value;
    pthread_cond_broadcast(&something);
    pthread_mutex_unlock(&world);
}
static void memory_of(uint32_t n, struct g57m_resource *r) { r->handle = new_handle(MEMORY, n); }


/* The device, with resources, over this kernel */
static bool open_all(void) {
    test_thread = pthread_self();
    g57k_open(0, 0, &device.kernel);
    device.info = &info;
    if (!g57m_memory_open(&device, 0) || !g57m_order_open(&device)) return false;
    make_resources(memory_of);
    return true;
}
static void close_all(void) {
    g57m_order_close(&device);
    g57m_memory_close(&device);
    for (uint32_t i = 0; i < ROOTS; i++) g57k_free(device.kernel, resources[i].handle);
    for (uint32_t i = 0; i < LISTS; i++) free(lists[i]);
    CHECK(!objects, "%u things of the kernel's are left", objects);
}
static void new_events(void) {
    memset(event_value, 0, sizeof(event_value));
    for (uint32_t i = 0; i < EVENTS; i++) events[i] = g57m_event_make(&device, i);
}
static void drop_events(void) {
    for (uint32_t i = 0; i < EVENTS; i++) g57m_drop(events[i]);
}
