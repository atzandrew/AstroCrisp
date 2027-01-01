/* SPDX-License-Identifier: MIT */
/* kernel_access.h on Linux's own driver, for Debian on the phone: the plug-in's GPU code runs on the real GPU there, without macOS.
 *
 * panfrost chooses addresses itself and has no queues. So there is one large buffer object, all addresses that the plug-in asks for lie in it (see
 * __wrap_g57m_memory_open), and one thread runs submissions, one chain at a time, as the kernel driver does.
 *
 * What is different, and so isn't proven by it: the CPU's memory is never cached; the GPU may write everywhere in the large buffer and execute it, and an address in it
 * that nobody has doesn't fault; nothing is ever stopped; panfrost ends a chain after half a second. Surfaces and a program's own pages are refused.
 *
 * G57_PANFROST_MB: size of the large buffer, 1536. NO_GPU=1, with fake_panfrost.c: chains are only looked at (jobs_places). */
#include <errno.h>
#include <linux/sync_file.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>

#include "drm-uapi/panfrost_drm.h"
#include "fake_g57.h"
#include "g57m.h"
#include "kernel.h"

int panfrost_open_node(void); /* ../../native/test/open_node.c, or fake_panfrost.c */

enum { HANDLES = 1 << 16, PAGES_MOST = (2u << 20) / 16, CONNECTIONS = 16, EVENTS = 4096 };
enum kind { NOTHING, MEMORY, HEAP, QUEUE, TIMELINE };
struct object {
    enum kind kind;
    uint32_t references; /* the handle's, and those of submissions */
    /* memory and heaps */
    uint64_t address, bytes;
    uint32_t type, cpu;
    enum g57_purge purge;
    /* timelines: the value, or an event's port */
    uint64_t *at;
    uint32_t port;
    /* queues */
    struct g57_queue_page *page;
    struct object *next_busy;
    struct work *first, **last;
    uint64_t given;
    uint32_t priority, unfinished;
    bool failed;  /* the newest that ended */
    bool closing; /* its handle is gone: what still waits for a point is cancelled, the rest runs to its end */
};
struct work { struct work *next; uint64_t number, order; struct object *queue; struct g57k_submission s; struct object **wait, **signal, **heap; };
struct retired { struct retired *next; uint64_t address, bytes, order; uint32_t flags; }; /* freed, but work from before may still use it. 'flags': for jobs_places */
struct g57k {
    int fd;
    uint32_t buffer, done; /* handles: the large buffer, and a syncobj */
    uint64_t gpu, bytes;
    uint8_t *cpu;
    struct g57_info info;
    bool dry, stop;
    pthread_mutex_t lock;
    pthread_cond_t change;
    pthread_t thread;
    struct object *handle[HANDLES], *busy; /* 'busy': queues with work, also those without a handle */
    uint32_t last, unfinished;
    uint8_t used[PAGES_MOST / 8]; /* pages that were given out once: not zero any more */
    struct retired *retired;
    uint64_t submitted, ended; /* submissions of all queues. 'ended': all up to this one */
    struct g57_counters counters;
};

static uint64_t now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

/* ---- shared events: numbers, for every connection of this process ---- */

struct told { struct told *next; uint64_t value; void (*call)(void *, uint64_t); void *context; };
static struct { uint64_t value; bool used; struct told *told; } events[EVENTS];
static pthread_mutex_t event_lock = PTHREAD_MUTEX_INITIALIZER, connection_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t event_change = PTHREAD_COND_INITIALIZER;
static struct g57k *connections[CONNECTIONS]; /* their threads may wait for an event */

uint32_t fake_event_new(void) {
    uint32_t n = 0;
    pthread_mutex_lock(&event_lock);
    while (n < EVENTS && events[n].used) n++;
    if (n == EVENTS) abort();
    events[n].value = 0, events[n].told = NULL, events[n].used = true;
    pthread_mutex_unlock(&event_lock);
    return n + 1;
}
uint64_t fake_event_value(uint32_t port) {
    pthread_mutex_lock(&event_lock);
    const uint64_t v = events[port - 1].value;
    pthread_mutex_unlock(&event_lock);
    return v;
}
static bool event_used(uint32_t port) {
    pthread_mutex_lock(&event_lock);
    const bool used = port && port <= EVENTS && events[port - 1].used;
    pthread_mutex_unlock(&event_lock);
    return used;
}
static void tell(uint32_t port, uint64_t value) { /* without any lock */
    struct told *now = NULL;
    pthread_mutex_lock(&event_lock);
    if (value > events[port - 1].value) events[port - 1].value = value;
    value = events[port - 1].value;
    for (struct told **t = &events[port - 1].told; *t;) {
        struct told *const x = *t;
        if (x->value <= value) *t = x->next, x->next = now, now = x; else t = &x->next;
    }
    pthread_cond_broadcast(&event_change);
    pthread_mutex_unlock(&event_lock);
    for (struct told *x; (x = now);) now = x->next, x->call(x->context, value), free(x);
}
void fake_event_signal(uint32_t port, uint64_t value) {
    tell(port, value);
    pthread_mutex_lock(&connection_lock);
    for (unsigned i = 0; i < CONNECTIONS; i++) {
        struct g57k *const k = connections[i];
        if (k) pthread_mutex_lock(&k->lock), pthread_cond_broadcast(&k->change), pthread_mutex_unlock(&k->lock);
    }
    pthread_mutex_unlock(&connection_lock);
}
void fake_event_free(uint32_t port) {
    fake_event_signal(port, ~0ull);
    pthread_mutex_lock(&event_lock);
    events[port - 1].used = false;
    pthread_mutex_unlock(&event_lock);
}
bool fake_event_wait(uint32_t port, uint64_t value, uint64_t timeout_us) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    const uint64_t seconds = timeout_us / 1000000, ns = (uint64_t)t.tv_nsec + timeout_us % 1000000 * 1000;
    t.tv_sec += (time_t)((seconds < 1u << 30 ? seconds : 1u << 30) + ns / 1000000000), t.tv_nsec = (long)(ns % 1000000000);
    int late = 0;
    pthread_mutex_lock(&event_lock);
    while (events[port - 1].value < value && !late) late = pthread_cond_timedwait(&event_change, &event_lock, &t);
    const bool there = events[port - 1].value >= value;
    pthread_mutex_unlock(&event_lock);
    return there;
}
void fake_event_listen(uint32_t port, uint64_t value, void (*call)(void *, uint64_t), void *context) {
    struct told *const t = malloc(sizeof(*t));
    pthread_mutex_lock(&event_lock);
    *t = (struct told){events[port - 1].told, value, call, context}, events[port - 1].told = t;
    pthread_mutex_unlock(&event_lock);
    tell(port, 0); /* it may be there already */
}

/* ---- opening ---- */

static uint32_t param(int fd, uint32_t what) {
    struct drm_panfrost_get_param p = {.param = what};
    return drmIoctl(fd, DRM_IOCTL_PANFROST_GET_PARAM, &p) ? 0 : (uint32_t)p.value;
}
static void *runner(void *k);
enum g57k_result g57k_open(uint32_t service, uint32_t type, struct g57k **to) {
    *to = NULL;
    if (type != G57_DRAW) return G57K_REFUSED;
    const int fd = panfrost_open_node();
    if (fd < 0) return G57K_GONE;
    struct g57k *const k = calloc(1, sizeof(*k));
    k->fd = fd, k->dry = getenv("NO_GPU") != NULL;
    /* Code lies in it, too, and what can be executed panfrost aligns to its own size: below 2 GB, then. A second device gets what is left */
    for (uint64_t mb = getenv("G57_PANFROST_MB") ? strtoull(getenv("G57_PANFROST_MB"), NULL, 0) : 1536; mb >= 96 && !k->buffer; mb /= 2) {
        struct drm_panfrost_create_bo bo = {.size = (uint32_t)(mb << 20)};
        if (mb < 2048 && !drmIoctl(fd, DRM_IOCTL_PANFROST_CREATE_BO, &bo)) k->buffer = bo.handle, k->gpu = bo.offset, k->bytes = mb << 20;
    }
    struct drm_panfrost_mmap_bo map = {.handle = k->buffer};
    k->cpu = !k->buffer || drmIoctl(fd, DRM_IOCTL_PANFROST_MMAP_BO, &map) || drmSyncobjCreate(fd, 0, &k->done)
                 ? MAP_FAILED : mmap(NULL, k->bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)map.offset);
    if (k->cpu == MAP_FAILED) return close(fd), free(k), G57K_NO_MEMORY;
    k->info = (struct g57_info){.version = G57_VERSION, .gpu_id = param(fd, DRM_PANFROST_PARAM_GPU_PROD_ID) << 16 | param(fd, DRM_PANFROST_PARAM_GPU_REVISION),
        .cores = param(fd, DRM_PANFROST_PARAM_SHADER_PRESENT), .tiler_features = param(fd, DRM_PANFROST_PARAM_TILER_FEATURES),
        .memory_features = param(fd, DRM_PANFROST_PARAM_MEM_FEATURES), .core_features = param(fd, DRM_PANFROST_PARAM_CORE_FEATURES),
        .thread_features = param(fd, DRM_PANFROST_PARAM_THREAD_FEATURES), .threads = param(fd, DRM_PANFROST_PARAM_MAX_THREADS),
        .group_threads = param(fd, DRM_PANFROST_PARAM_THREAD_MAX_WORKGROUP_SZ), .stacks = param(fd, DRM_PANFROST_PARAM_THREAD_TLS_ALLOC),
        .memory_limit = k->bytes, .largest_memory = k->bytes};
    for (uint32_t i = 0; i < 4; i++) k->info.texture_features[i] = param(fd, DRM_PANFROST_PARAM_TEXTURE_FEATURES0 + i);
    pthread_condattr_t a;
    pthread_condattr_init(&a), pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_mutex_init(&k->lock, NULL), pthread_cond_init(&k->change, &a);
    pthread_mutex_lock(&connection_lock);
    unsigned place = 0;
    while (place < CONNECTIONS && connections[place]) place++;
    if (place == CONNECTIONS || pthread_create(&k->thread, NULL, runner, k)) abort();
    connections[place] = k;
    pthread_mutex_unlock(&connection_lock);
    return *to = k, G57K_OK;
}
const struct g57_info *g57k_info(const struct g57k *k) { return &k->info; }

uint64_t panfrost_base(const struct g57k *k) { return k->gpu; }
/* The plug-in's map of addresses begins where the large buffer is. Linked with --wrap=g57m_memory_open */
bool __real_g57m_memory_open(struct g57m_device *d, uint64_t base);
bool __wrap_g57m_memory_open(struct g57m_device *d, uint64_t base) { return __real_g57m_memory_open(d, d->kernel->gpu); }

/* ---- objects. All with the lock ---- */

static struct object *find(struct g57k *k, uint32_t handle, enum kind kind) {
    struct object *const o = handle && handle < HANDLES ? k->handle[handle] : NULL;
    return o && (!kind || o->kind == kind) ? o : NULL;
}
static struct object *find_point(struct g57k *k, uint32_t handle) {
    struct object *const o = find(k, handle, NOTHING);
    return o && (o->kind == QUEUE || o->kind == TIMELINE) ? o : NULL;
}
static struct object *make(struct g57k *k, enum kind kind, uint32_t *handle) {
    for (uint32_t n = 1; n < HANDLES; n++) { /* a handle is used again as late as possible */
        k->last = k->last % (HANDLES - 1) + 1;
        if (k->handle[k->last]) continue;
        struct object *const o = calloc(1, sizeof(*o));
        o->kind = kind, o->references = 1, k->counters.objects++;
        return k->handle[*handle = k->last] = o;
    }
    return NULL;
}
static uint32_t job_flags(const struct object *o) { return o->kind == HEAP ? 0 : o->type == G57_CODE ? MEMORY_CODE : o->type == G57_TABLES ? MEMORY_READ : 0; }
static void let_go(struct g57k *k, struct object *o) {
    if (--o->references) return;
    if (o->kind == MEMORY || o->kind == HEAP) { /* its addresses come back when all that was given until now has ended */
        struct retired *const r = malloc(sizeof(*r));
        *r = (struct retired){k->retired, o->address, o->bytes, k->submitted, job_flags(o)}, k->retired = r;
        k->counters.bytes -= o->bytes;
    }
    k->counters.objects--;
    free(o->page), free(o->at), free(o);
}
static void forget_retired(struct g57k *k) {
    k->ended = k->submitted;
    for (const struct object *q = k->busy; q; q = q->next_busy)
        if (q->first && q->first->order <= k->ended) k->ended = q->first->order - 1;
    for (struct retired **r = &k->retired; *r;) {
        struct retired *const x = *r;
        if (x->order <= k->ended) *r = x->next, free(x); else r = &x->next;
    }
}
/* In the large buffer, and nobody else's */
static enum g57k_result place(struct g57k *k, uint64_t address, uint64_t bytes, uint64_t unit) {
    if ((address | bytes) % unit || !bytes) return G57K_REFUSED;
    if (address < k->gpu || bytes > k->bytes || address - k->gpu > k->bytes - bytes) return G57K_NO_MEMORY;
    for (uint32_t i = 1; i < HANDLES; i++) {
        const struct object *const o = k->handle[i];
        if (o && (o->kind == MEMORY || o->kind == HEAP) && address < o->address + o->bytes && o->address < address + bytes) return G57K_REFUSED;
    }
    forget_retired(k);
    for (const struct retired *r = k->retired; r; r = r->next)
        if (address < r->address + r->bytes && r->address < address + bytes) return G57K_BUSY;
    return G57K_OK;
}
static void zero(struct g57k *k, uint64_t address, uint64_t bytes) {
    for (uint64_t at = address - k->gpu, end = at + bytes; at < end; at += G57_PAGE) {
        const uint64_t page = at / G57_PAGE;
        if (k->used[page / 8] >> page % 8 & 1) memset(k->cpu + at, 0, G57_PAGE);
        k->used[page / 8] |= (uint8_t)(1 << page % 8);
    }
}
enum g57k_result g57k_memory(struct g57k *k, uint64_t address, uint64_t bytes, enum g57_kind kind, enum g57_cpu cpu, struct g57_memory_made *made) {
    *made = (struct g57_memory_made){0};
    if (kind > G57_CODE || cpu > G57_WRITE_COMBINED) return G57K_REFUSED;
    pthread_mutex_lock(&k->lock);
    enum g57k_result r = place(k, address, bytes, G57_PAGE);
    struct object *const o = r ? NULL : make(k, MEMORY, &made->handle);
    if (!r && !o) r = G57K_NO_MEMORY;
    if (o) {
        o->address = address, o->bytes = bytes, o->type = kind, o->cpu = cpu, k->counters.bytes += bytes, zero(k, address, bytes);
        made->bytes = bytes, made->cpu = cpu == G57_NO_CPU ? 0 : (uintptr_t)(k->cpu + (address - k->gpu));
    }
    pthread_mutex_unlock(&k->lock);
    return r;
}
enum g57k_result g57k_surface(struct g57k *k, uint64_t address, uint32_t surface, bool writes, struct g57_memory_made *made) {
    return *made = (struct g57_memory_made){0}, G57K_REFUSED;
}
enum g57k_result g57k_import(struct g57k *k, uint64_t address, void *cpu, uint64_t bytes, bool writes, struct g57_memory_made *made) {
    return *made = (struct g57_memory_made){0}, G57K_REFUSED;
}
/* Nothing is ever taken away, which Metal allows */
enum g57k_result g57k_purge(struct g57k *k, uint32_t handle, enum g57_purge state, enum g57_purge *before) {
    if (state > G57_PURGE_EMPTY) return G57K_REFUSED;
    pthread_mutex_lock(&k->lock);
    struct object *const o = find(k, handle, MEMORY);
    if (o && before) *before = o->purge ? o->purge : G57_PURGE_KEEP;
    if (o && state != G57_PURGE_ASK) o->purge = state;
    pthread_mutex_unlock(&k->lock);
    return o ? G57K_OK : G57K_REFUSED;
}
/* All of it at once, and not only when the tiler gets there */
enum g57k_result g57k_heap(struct g57k *k, uint64_t address, uint64_t bytes, uint32_t *handle) {
    *handle = 0;
    if (bytes >> 32) return G57K_REFUSED;
    pthread_mutex_lock(&k->lock);
    enum g57k_result r = place(k, address, bytes, 2 << 20);
    struct object *const o = r ? NULL : make(k, HEAP, handle);
    if (!r && !o) r = G57K_NO_MEMORY;
    if (o) o->address = address, o->bytes = bytes, k->counters.bytes += bytes, zero(k, address, bytes);
    pthread_mutex_unlock(&k->lock);
    return r;
}
enum g57k_result g57k_queue(struct g57k *k, enum g57_priority priority, uint32_t *handle, const volatile struct g57_queue_page **page) {
    *handle = 0, *page = NULL;
    if (priority >= G57_HIGHEST_PRIORITY) return G57K_REFUSED; /* the window server's */
    pthread_mutex_lock(&k->lock);
    struct object *const q = make(k, QUEUE, handle);
    if (q) *page = q->page = calloc(1, sizeof(*q->page)), q->last = &q->first, q->priority = priority, k->counters.queues++;
    pthread_mutex_unlock(&k->lock);
    return q ? G57K_OK : G57K_NO_MEMORY;
}
enum g57k_result g57k_timeline(struct g57k *k, uint32_t *handle, const volatile uint64_t **value) {
    *handle = 0, *value = NULL;
    pthread_mutex_lock(&k->lock);
    struct object *const t = make(k, TIMELINE, handle);
    if (t) *value = t->at = calloc(1, sizeof(*t->at));
    pthread_mutex_unlock(&k->lock);
    return t ? G57K_OK : G57K_NO_MEMORY;
}
enum g57k_result g57k_event(struct g57k *k, uint32_t port, uint32_t *handle) {
    *handle = 0;
    if (!event_used(port)) return G57K_REFUSED;
    pthread_mutex_lock(&k->lock);
    struct object *const t = make(k, TIMELINE, handle);
    if (t) t->port = port;
    pthread_mutex_unlock(&k->lock);
    return t ? G57K_OK : G57K_NO_MEMORY;
}
void g57k_free(struct g57k *k, uint32_t handle) {
    pthread_mutex_lock(&k->lock);
    struct object *const o = find(k, handle, NOTHING);
    if (o) k->counters.queues -= o->kind == QUEUE, o->closing = true, k->handle[handle] = NULL, let_go(k, o), pthread_cond_broadcast(&k->change);
    pthread_mutex_unlock(&k->lock);
}

/* ---- timelines ---- */

static uint64_t value_of(const struct object *o, bool admitted) {
    if (o->kind == QUEUE) return __atomic_load_n(admitted ? &o->page->admitted : &o->page->finished, __ATOMIC_ACQUIRE);
    return o->port ? fake_event_value(o->port) : __atomic_load_n(o->at, __ATOMIC_ACQUIRE);
}
/* An event's listeners are called, so the lock is given back for that */
static void raise_to(struct g57k *k, struct object *t, uint64_t value) {
    if (t->port) pthread_mutex_unlock(&k->lock), fake_event_signal(t->port, value), pthread_mutex_lock(&k->lock);
    else if (value > *t->at) __atomic_store_n(t->at, value, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&k->change);
}
enum g57k_result g57k_signal(struct g57k *k, uint32_t timeline, uint64_t value) {
    pthread_mutex_lock(&k->lock);
    struct object *const t = find(k, timeline, TIMELINE);
    if (t) t->references++, raise_to(k, t, value), let_go(k, t);
    pthread_mutex_unlock(&k->lock);
    return t ? G57K_OK : G57K_REFUSED;
}
enum g57k_result g57k_wait(struct g57k *k, const struct g57_point *point, uint32_t points, bool all, uint64_t timeout_us) {
    struct object *o[G57_WAIT_POINTS];
    if (!points || points > G57_WAIT_POINTS) return G57K_REFUSED;
    const uint64_t most = 1ull << 50, until = now_us() + (timeout_us < most ? timeout_us : most);
    const struct timespec t = {(time_t)(until / 1000000), (long)(until % 1000000 * 1000)};
    enum g57k_result r = G57K_OK;
    uint32_t n = 0;
    pthread_mutex_lock(&k->lock);
    for (; n < points && !r; n++) {
        o[n] = find_point(k, point[n].timeline);
        if (!o[n] || point[n].kind > G57_ADMITTED || (point[n].kind && o[n]->kind != QUEUE)) { r = G57K_REFUSED; break; }
        o[n]->references++;
    }
    while (!r) {
        uint32_t there = 0;
        for (uint32_t i = 0; i < points; i++) there += value_of(o[i], point[i].kind) >= point[i].value;
        if (all ? there == points : there) break;
        if (k->stop) r = G57K_GONE;
        else if (now_us() >= until) r = G57K_TIMED_OUT;
        else pthread_cond_timedwait(&k->change, &k->lock, &t);
    }
    while (n) let_go(k, o[--n]);
    pthread_mutex_unlock(&k->lock);
    return r;
}

/* ---- submissions ---- */

static bool chain_place(uint64_t at) { return !(at % 128) && at >= G57_LOWEST && at < G57_HIGHEST; }
/* What the kernel driver refuses is refused here, or a mistake is seen in macOS only */
static enum g57k_result look_at(struct g57k *k, const struct g57k_submission *s) {
    const struct g57_submit *const h = &s->head;
    const struct object *const q = find(k, h->queue, QUEUE);
    if (!q || h->flags & ~(uint32_t)G57_CONTINUES || h->items > G57_ITEMS || h->waits > G57_POINTS || h->signals > G57_POINTS || h->surfaces || h->ranges > G57_RANGES)
        return G57K_REFUSED;
    for (uint32_t i = 0; i < h->items; i++) {
        const struct g57_item *const x = &s->item[i];
        if (x->zero || x->flags & ~(uint32_t)G57_AFTER_EARLIER || x->after >> i) return G57K_REFUSED;
        if (x->kind == G57_COMPUTE) {
            if (!chain_place(x->first) || x->fragment || x->heap) return G57K_REFUSED;
        } else if (x->kind != G57_PASS || !chain_place(x->fragment) || (x->first ? !chain_place(x->first) || !find(k, x->heap, HEAP) : x->heap != 0)) {
            return G57K_REFUSED;
        }
    }
    for (uint32_t i = 0; i < h->waits; i++) {
        const struct object *const o = find_point(k, s->wait[i].timeline);
        if (!o || o == q || s->wait[i].kind) return G57K_REFUSED; /* its own queue would never get there */
    }
    for (uint32_t i = 0; i < h->signals; i++)
        if (!find(k, s->signal[i].timeline, TIMELINE) || s->signal[i].kind) return G57K_REFUSED;
    for (uint32_t i = 0; i < h->ranges; i++) {
        const struct g57_range *const r = &s->range[i];
        const struct object *const o = find(k, r->handle, MEMORY);
        if (!o || !r->access || r->access & ~(uint32_t)(G57_READS | G57_WRITES) || !r->bytes || o->cpu != G57_CACHED || r->offset > o->bytes || r->bytes > o->bytes - r->offset ||
            (r->access & G57_WRITES && o->type != G57_DATA)) return G57K_REFUSED;
    }
    return G57K_OK;
}
static void *copy(const void *from, size_t bytes) { return bytes ? memcpy(malloc(bytes), from, bytes) : NULL; }
static bool may_run(const struct work *w) {
    for (uint32_t i = 0; i < w->s.head.waits; i++)
        if (value_of(w->wait[i], false) < w->s.wait[i].value) return false;
    return true;
}
/* Admitted: the longest row from the queue's first on that has nothing to wait for */
static void admit(struct object *q) {
    for (const struct work *w = q->first; w && may_run(w); w = w->next)
        if (w->number > q->page->admitted) __atomic_store_n(&q->page->admitted, w->number, __ATOMIC_RELEASE);
}
enum g57k_result g57k_submit(struct g57k *k, const struct g57k_submission *s, uint64_t *number) {
    *number = 0;
    pthread_mutex_lock(&k->lock);
    enum g57k_result r = k->stop ? G57K_GONE : look_at(k, s);
    struct object *const q = find(k, s->head.queue, QUEUE);
    if (!r && (q->unfinished == G57_UNFINISHED || k->unfinished == G57_UNFINISHED_ALL)) r = G57K_FULL;
    if (!r) {
        struct work *const w = calloc(1, sizeof(*w));
        const struct g57_submit *const h = &s->head;
        w->s = *s, w->queue = q, q->references++;
        w->s.item = copy(s->item, h->items * sizeof(*s->item)), w->s.wait = copy(s->wait, h->waits * sizeof(*s->wait));
        w->s.signal = copy(s->signal, h->signals * sizeof(*s->signal)), w->s.surface = NULL, w->s.range = NULL; /* no caches here */
        w->wait = calloc(h->waits + 1u, sizeof(void *)), w->signal = calloc(h->signals + 1u, sizeof(void *)), w->heap = calloc(h->items + 1u, sizeof(void *));
        for (uint32_t i = 0; i < h->waits; i++) (w->wait[i] = find_point(k, s->wait[i].timeline))->references++;
        for (uint32_t i = 0; i < h->signals; i++) (w->signal[i] = find(k, s->signal[i].timeline, TIMELINE))->references++;
        for (uint32_t i = 0; i < h->items; i++)
            if (s->item[i].heap) (w->heap[i] = find(k, s->item[i].heap, HEAP))->references++;
        *number = w->number = ++q->given, w->order = ++k->submitted;
        if (!q->first) q->next_busy = k->busy, k->busy = q;
        *q->last = w, q->last = &w->next, q->unfinished++, k->unfinished++, k->counters.submissions++;
        admit(q);
        pthread_cond_broadcast(&k->change);
    }
    pthread_mutex_unlock(&k->lock);
    return r;
}

/* ---- the GPU's thread ---- */

/* panfrost only says that something was wrong. What, the chain's headers say */
static void why(const struct g57k *k, uint64_t at, struct g57_record *r) {
    r->result = G57_JOB_FAULT;
    for (uint32_t n = 0; at && n < 1u << 20; n++) {
        if (at < k->gpu || at - k->gpu > k->bytes - 128) { r->result = G57_PAGE_FAULT, r->address = at; return; }
        const uint32_t *const h = (const uint32_t *)(const void *)(k->cpu + (at - k->gpu));
        const uint32_t type = h[0] & 0xff;
        if (type != 1) { /* not done. 0x48: a bus fault, 0x60: no memory for the tiler, from 0xc0 on: the MMU's */
            r->status = h[0], r->address = (uint64_t)h[3] << 32 | h[2];
            r->result = type == 0x60 ? G57_HEAP_FULL : type == 0x48 || type >= 0xc0 ? G57_PAGE_FAULT : G57_JOB_FAULT;
            return;
        }
        at = (uint64_t)h[7] << 32 | h[6];
    }
}
static const char *places(struct g57k *k, uint64_t chain) {
    pthread_mutex_lock(&k->lock);
    unsigned n = 0;
    for (const struct retired *r = k->retired; r; r = r->next) n++;
    struct memory *const all = calloc(k->counters.objects + n + 1, sizeof(*all));
    n = 0;
    for (uint32_t i = 1; i < HANDLES; i++) {
        const struct object *const o = k->handle[i];
        if (!o || (o->kind != MEMORY && o->kind != HEAP)) continue;
        all[n++] = (struct memory){.at = {.gpu = o->address, .cpu = k->cpu + (o->address - k->gpu)}, .size = o->bytes, .handle = i,
                                   .flags = job_flags(o)};
    }
    for (const struct retired *r = k->retired; r; r = r->next)
        all[n] = (struct memory){.at = {.gpu = r->address, .cpu = k->cpu + (r->address - k->gpu)}, .size = r->bytes, .handle = HANDLES + n, .flags = r->flags}, n++;
    pthread_mutex_unlock(&k->lock);
    const char *const wrong = jobs_places(all, n, chain);
    return free(all), wrong;
}
static void chain(struct g57k *k, uint64_t at, bool fragment, struct g57_record *r) {
    const char *const wrong = k->dry ? places(k, at) : NULL;
    if (wrong) { fprintf(stderr, "FAIL kernel_panfrost: %s\n", wrong), r->result = G57_JOB_FAULT; return; }
    struct drm_panfrost_submit submit = {.jc = at, .bo_handles = (uintptr_t)&k->buffer, .bo_handle_count = 1, .out_sync = k->done, .requirements = fragment ? PANFROST_JD_REQ_FS : 0};
    struct timespec now;
    __sync_synchronize();
    clock_gettime(CLOCK_MONOTONIC, &now);
    const uint64_t began = now_us();
    if (!r->gpu_start) r->gpu_start = began;
    const bool bad = drmSyncobjReset(k->fd, &k->done, 1) || drmIoctl(k->fd, DRM_IOCTL_PANFROST_SUBMIT, &submit) ||
                     drmSyncobjWait(k->fd, &k->done, 1, (now.tv_sec + 30) * 1000000000ll + now.tv_nsec, 0, NULL);
    __sync_synchronize();
    r->gpu_end = now_us();
    if (bad) { r->result = G57_GPU_GONE; return; }
    __atomic_fetch_add(&k->counters.chains, 1, __ATOMIC_RELAXED);
    if (k->dry) return;
    int file = -1;
    struct sync_file_info info = {0};
    if (drmSyncobjExportSyncFile(k->fd, k->done, &file) || ioctl(file, SYNC_IOC_FILE_INFO, &info)) r->result = G57_GPU_GONE;
    if (file >= 0) close(file);
    if (info.status >= 0) return;
    if (r->gpu_end - began >= 490000) r->result = G57_TOO_LONG; else why(k, at, r);
}
/* The queue's first work is over: with the lock, which events take away for a moment */
static void finish(struct g57k *k, struct object *q, struct g57_record r) {
    struct work *const w = q->first;
    const struct g57_submit *const h = &w->s.head;
    struct g57_record *const to = &q->page->record[w->number % G57_RECORDS];
    r.number = 0, *to = r, __atomic_store_n(&to->number, w->number, __ATOMIC_RELEASE);
    q->failed = r.result != G57_OK, k->counters.faults += r.result == G57_PAGE_FAULT;
    q->first = w->next, q->unfinished--, k->unfinished--;
    if (!q->first) {
        struct object **b = &k->busy;
        while (*b != q) b = &(*b)->next_busy;
        *b = q->next_busy, q->last = &q->first;
    }
    __atomic_store_n(&q->page->finished, w->number, __ATOMIC_RELEASE);
    for (uint32_t i = 0; i < h->signals; i++) raise_to(k, w->signal[i], w->s.signal[i].value), let_go(k, w->signal[i]);
    for (uint32_t i = 0; i < h->waits; i++) let_go(k, w->wait[i]);
    for (uint32_t i = 0; i < h->items; i++) if (w->heap[i]) let_go(k, w->heap[i]);
    let_go(k, q);
    free((void *)w->s.item), free((void *)w->s.wait), free((void *)w->s.signal), free(w->wait), free(w->signal), free(w->heap), free(w);
    forget_retired(k);
    pthread_cond_broadcast(&k->change);
}
/* The queue with the highest priority whose first work may run; of several, the oldest work */
static struct object *choose(struct g57k *k) {
    struct object *best = NULL;
    for (struct object *q = k->busy; q; q = q->next_busy) {
        admit(q);
        if (q->page->admitted < q->first->number && !q->closing) continue;
        if (!best || q->priority > best->priority || (q->priority == best->priority && q->first->order < best->first->order)) best = q;
    }
    return best;
}
static void *runner(void *x) {
    struct g57k *const k = x;
    pthread_mutex_lock(&k->lock);
    while (!k->stop) {
        struct object *const q = choose(k);
        pthread_cond_broadcast(&k->change); /* more may be admitted now */
        if (!q) { pthread_cond_wait(&k->change, &k->lock); continue; }
        const struct work *const w = q->first;
        struct g57_record r = {.result = (w->s.head.flags & G57_CONTINUES && q->failed) || q->page->admitted < w->number ? G57_CANCELLED : G57_OK};
        pthread_mutex_unlock(&k->lock);
        for (uint32_t i = 0; i < w->s.head.items && !r.result; i++) {
            const struct g57_item *const item = &w->s.item[i];
            r.item = i;
            if (item->first) chain(k, item->first, false, &r);
            if (!r.result && item->kind == G57_PASS) chain(k, item->fragment, true, &r);
        }
        if (!r.result) r.item = 0;
        pthread_mutex_lock(&k->lock);
        finish(k, q, r);
    }
    while (k->busy) finish(k, k->busy, (struct g57_record){.result = G57_CANCELLED});
    pthread_mutex_unlock(&k->lock);
    return NULL;
}
void g57k_close(struct g57k *k) {
    if (!k) return;
    pthread_mutex_lock(&k->lock);
    k->stop = true, pthread_cond_broadcast(&k->change);
    pthread_mutex_unlock(&k->lock);
    pthread_join(k->thread, NULL);
    pthread_mutex_lock(&connection_lock);
    for (unsigned i = 0; i < CONNECTIONS; i++) if (connections[i] == k) connections[i] = NULL;
    pthread_mutex_unlock(&connection_lock);
    for (uint32_t i = 1; i < HANDLES; i++) if (k->handle[i]) let_go(k, k->handle[i]);
    forget_retired(k);
    munmap(k->cpu, k->bytes), close(k->fd);
    pthread_mutex_destroy(&k->lock), pthread_cond_destroy(&k->change), free(k);
}
enum g57k_result g57k_counters(struct g57k *k, struct g57_counters *to) {
    pthread_mutex_lock(&k->lock);
    *to = k->counters, to->programs = to->connections = 1;
    for (const struct retired *r = k->retired; r; r = r->next) to->retiring++;
    pthread_mutex_unlock(&k->lock);
    return G57K_OK;
}
