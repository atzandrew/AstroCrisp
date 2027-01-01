/* SPDX-License-Identifier: MIT */
/* Dispatch queues on threads. Serial queues keep their order; concurrent ones have none that one could count on. Every block runs on a thread of ours with an
 * autorelease pool of its own, never on the thread that gave it, except with dispatch_sync. A thread is made whenever none is free, so that blocks that wait
 * for one another never lock up here: that there are too few threads is not what these tests look for. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "dispatch.h"
#include "fake.h"

@class FakeQueue;
struct work { struct work *next; dispatch_function_t f; void *context; FakeQueue *queue; pthread_cond_t *turn; int *state; };
@interface FakeQueue : NSObject {
@public
    struct work *first, **last;
    bool serial, running;
    FakeQueue *target; /* whose turn is needed, too */
    char label[96];
}
@end

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t something = PTHREAD_COND_INITIALIZER, nothing = PTHREAD_COND_INITIALIZER;
static struct work *ready, **ready_last = &ready; /* may run at once */
static unsigned idle, asked, starting, waiting /* in 'ready' */, threads, pending;
static __thread FakeQueue *current;

/* All with the lock held */
static void *worker(void *);
static void make_ready(struct work *w) {
    w->next = NULL, *ready_last = w, ready_last = &w->next;
    if (++waiting <= asked + starting) return; /* enough threads are on their way */
    if (idle > asked) { asked++, pthread_cond_signal(&something); return; }
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a), pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (starting++, ++threads > 1000 || pthread_create(&t, &a, worker, NULL)) fprintf(stderr, "FAIL fake: 1000 blocks wait at the same time in dispatch queues\n"), abort();
    pthread_attr_destroy(&a);
}
static void arrive(struct work *w, FakeQueue *q);
static void queue_next(FakeQueue *q) {
    struct work *const w = q->first;
    if (!w || q->running) return;
    if (!(q->first = w->next)) q->last = &q->first;
    q->running = true, arrive(w, q->target);
}
static void arrive(struct work *w, FakeQueue *q) { /* it has had its turn in all queues before q */
    while (q && !q->serial) q = q->target;
    if (q) w->next = NULL, *q->last = w, q->last = &w->next, queue_next(q);
    else if (w->turn) *w->state = 1, pthread_cond_signal(w->turn);
    else make_ready(w);
}
static void put(FakeQueue *q, struct work *w) { pending++, arrive(w, q); }
static bool serial(FakeQueue *q) {
    while (q && !q->serial) q = q->target;
    return q != nil;
}
/* Without the lock. Idle is only who has let go of the queue, too */
static void done(FakeQueue *q) {
    pthread_mutex_lock(&lock);
    for (FakeQueue *x = q; x; x = x->target) if (x->serial) x->running = false, queue_next(x);
    pthread_mutex_unlock(&lock);
    [q release];
    pthread_mutex_lock(&lock);
    if (!--pending) pthread_cond_broadcast(&nothing);
    pthread_mutex_unlock(&lock);
}
static void *worker(void *none) {
    pthread_mutex_lock(&lock);
    starting--;
    for (;;) {
        if (!ready) {
            idle++;
            while (!ready) {
                pthread_cond_wait(&something, &lock);
                if (asked) asked--;
            }
            idle--;
        }
        struct work *const w = ready;
        if (!(ready = w->next)) ready_last = &ready;
        waiting--;
        pthread_mutex_unlock(&lock);
        FakeQueue *const q = current = w->queue;
        void *const pool = objc_autoreleasePoolPush();
        w->f(w->context);
        objc_autoreleasePoolPop(pool);
        current = nil;
        free(w);
        done(q);
        pthread_mutex_lock(&lock);
    }
    return none;
}
void fake_idle(void) {
    pthread_mutex_lock(&lock);
    while (pending) pthread_cond_wait(&nothing, &lock);
    pthread_mutex_unlock(&lock);
}

@implementation FakeQueue
- (id)init { return (self = [super init]) ? last = &first, self : nil; }
- (void)dealloc {
    if (first) fake_wrong("the dispatch queue %s goes with work in it", label);
    [target release];
    [super dealloc];
}
@end

long _dispatch_queue_attr_concurrent;
dispatch_queue_t dispatch_queue_create(const char *label, dispatch_queue_attr_t a) {
    FakeQueue *const q = [FakeQueue new];
    q->serial = a != DISPATCH_QUEUE_CONCURRENT;
    snprintf(q->label, sizeof(q->label), "%s", label ? label : "");
    return (dispatch_queue_t)(void *)q;
}
dispatch_queue_t dispatch_queue_create_with_target(const char *label, dispatch_queue_attr_t a, dispatch_queue_t target) {
    const dispatch_queue_t q = dispatch_queue_create(label, a);
    return dispatch_set_target_queue(q, target), q;
}
void dispatch_set_target_queue(dispatch_queue_t x, dispatch_queue_t target) { /* before there is work in it */
    FakeQueue *const q = (FakeQueue *)(void *)x, *const t = [(FakeQueue *)(void *)target retain], *old;
    pthread_mutex_lock(&lock);
    if (q->first || q->running) fake_wrong("the target of the queue %s changes while it works", q->label);
    old = q->target, q->target = t;
    pthread_mutex_unlock(&lock);
    [old release];
}
dispatch_queue_attr_t dispatch_queue_attr_make_with_qos_class(dispatch_queue_attr_t a, unsigned qos, int relative) { return a; }
dispatch_queue_t dispatch_get_global_queue(long priority, unsigned long flags) {
    static pthread_mutex_t once = PTHREAD_MUTEX_INITIALIZER;
    static dispatch_queue_t q;
    pthread_mutex_lock(&once);
    if (!q) q = dispatch_queue_create("global", DISPATCH_QUEUE_CONCURRENT);
    pthread_mutex_unlock(&once);
    return q;
}
const char *dispatch_queue_get_label(dispatch_queue_t q) { return q ? ((FakeQueue *)(void *)q)->label : current ? current->label : "a thread"; }
void dispatch_retain(void *o) { [(id)o retain]; }
void dispatch_release(void *o) { [(id)o release]; }

static void call_block(void *b) { ((dispatch_block_t)b)(), _Block_release(b); }
void dispatch_async_f(dispatch_queue_t to, void *context, dispatch_function_t f) {
    struct work *const w = calloc(1, sizeof(*w));
    *w = (struct work){.f = f, .context = context, .queue = [(FakeQueue *)(void *)to retain]};
    pthread_mutex_lock(&lock);
    put(w->queue, w);
    pthread_mutex_unlock(&lock);
}
void dispatch_async(dispatch_queue_t q, dispatch_block_t b) { dispatch_async_f(q, _Block_copy((const void *)b), call_block); }
void dispatch_sync_f(dispatch_queue_t to, void *context, dispatch_function_t f) {
    FakeQueue *const q = [(FakeQueue *)(void *)to retain], *const before = current;
    for (FakeQueue *x = current; x; x = x->target) if (q->serial && x == q) fprintf(stderr, "FAIL fake: dispatch_sync to the queue %s from inside it waits for ever\n", q->label), abort();
    const bool turns = serial(q);
    if (turns) {
        pthread_cond_t turn = PTHREAD_COND_INITIALIZER;
        int state = 0;
        struct work w = {.queue = q, .turn = &turn, .state = &state};
        pthread_mutex_lock(&lock);
        put(q, &w);
        while (!state) pthread_cond_wait(&turn, &lock);
        pthread_mutex_unlock(&lock);
        pthread_cond_destroy(&turn);
    }
    current = q;
    f(context);
    current = before;
    if (turns) done(q); else [q release];
}
static void call_only(void *b) { ((dispatch_block_t)b)(); }
void dispatch_sync(dispatch_queue_t q, dispatch_block_t b) { dispatch_sync_f(q, (void *)b, call_only); }

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
dispatch_time_t dispatch_time(dispatch_time_t from, int64_t ns) { return from == DISPATCH_TIME_FOREVER ? from : (from ? from : now_ns()) + (uint64_t)ns; }
struct later { dispatch_time_t when; dispatch_queue_t q; dispatch_block_t b; };
static void *sleeper(void *x) {
    struct later *const l = x;
    const uint64_t now = now_ns();
    if (l->when > now) nanosleep(&(struct timespec){(time_t)((l->when - now) / 1000000000), (long)((l->when - now) % 1000000000)}, NULL);
    dispatch_async_f(l->q, (void *)l->b, call_block);
    pthread_mutex_lock(&lock);
    if (!--pending) pthread_cond_broadcast(&nothing);
    pthread_mutex_unlock(&lock);
    dispatch_release(l->q), free(l);
    return NULL;
}
void dispatch_after(dispatch_time_t when, dispatch_queue_t q, dispatch_block_t b) {
    struct later *const l = malloc(sizeof(*l));
    *l = (struct later){when, q, (dispatch_block_t)_Block_copy((const void *)b)};
    dispatch_retain(q);
    pthread_mutex_lock(&lock), pending++, pthread_mutex_unlock(&lock);
    pthread_t t;
    if (pthread_create(&t, NULL, sleeper, l)) abort();
    pthread_detach(t);
}
static pthread_mutex_t once_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t once_done = PTHREAD_COND_INITIALIZER;
void dispatch_once_f(dispatch_once_t *once, void *context, dispatch_function_t f) {
    pthread_mutex_lock(&once_lock);
    while (*once == 1) pthread_cond_wait(&once_done, &once_lock);
    if (!*once) {
        *once = 1;
        pthread_mutex_unlock(&once_lock);
        f(context);
        pthread_mutex_lock(&once_lock);
        *once = -1, pthread_cond_broadcast(&once_done);
    }
    pthread_mutex_unlock(&once_lock);
}
void dispatch_once(dispatch_once_t *once, dispatch_block_t b) { dispatch_once_f(once, (void *)b, call_only); }

/* ---- semaphores and groups ---- */

@interface FakeSemaphore : NSObject {
@public
    pthread_mutex_t m;
    pthread_cond_t c;
    long value, first;
    struct notify { struct notify *next; dispatch_queue_t q; dispatch_block_t b; } *notify;
}
@end
@implementation FakeSemaphore
- (id)init {
    if (!(self = [super init])) return nil;
    pthread_condattr_t a;
    pthread_condattr_init(&a), pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_mutex_init(&m, NULL), pthread_cond_init(&c, &a);
    return self;
}
- (void)dealloc {
    if (value < first) fake_wrong("a semaphore goes with %ld while it began with %ld: macOS ends the program there", value, first);
    pthread_mutex_destroy(&m), pthread_cond_destroy(&c);
    [super dealloc];
}
@end
/* With the lock: until 'value' is above 0, or for a group 0 */
static long wait_for(FakeSemaphore *s, bool group, dispatch_time_t until) {
    if (!until) until = now_ns();
    const struct timespec t = {(time_t)(until / 1000000000), (long)(until % 1000000000)};
    while (group ? s->value != 0 : s->value <= 0) {
        if (until == DISPATCH_TIME_FOREVER) pthread_cond_wait(&s->c, &s->m);
        else if (pthread_cond_timedwait(&s->c, &s->m, &t)) return 1;
    }
    return 0;
}
dispatch_semaphore_t dispatch_semaphore_create(long value) {
    FakeSemaphore *const s = [FakeSemaphore new];
    return s->value = s->first = value, (dispatch_semaphore_t)(void *)s;
}
long dispatch_semaphore_wait(dispatch_semaphore_t x, dispatch_time_t until) {
    FakeSemaphore *const s = (FakeSemaphore *)(void *)x;
    pthread_mutex_lock(&s->m);
    const long r = wait_for(s, false, until);
    if (!r) s->value--;
    pthread_mutex_unlock(&s->m);
    return r;
}
long dispatch_semaphore_signal(dispatch_semaphore_t x) {
    FakeSemaphore *const s = (FakeSemaphore *)(void *)x;
    pthread_mutex_lock(&s->m);
    s->value++, pthread_cond_signal(&s->c);
    pthread_mutex_unlock(&s->m);
    return 0;
}
dispatch_group_t dispatch_group_create(void) { return dispatch_semaphore_create(0); }
void dispatch_group_enter(dispatch_group_t x) {
    FakeSemaphore *const g = (FakeSemaphore *)(void *)x;
    pthread_mutex_lock(&g->m), g->value++, pthread_mutex_unlock(&g->m);
}
void dispatch_group_leave(dispatch_group_t x) {
    FakeSemaphore *const g = (FakeSemaphore *)(void *)x;
    struct notify *n = NULL;
    pthread_mutex_lock(&g->m);
    if (--g->value < 0) fprintf(stderr, "FAIL fake: dispatch_group_leave without enter\n"), abort();
    if (!g->value) n = g->notify, g->notify = NULL, pthread_cond_broadcast(&g->c);
    pthread_mutex_unlock(&g->m);
    while (n) {
        struct notify *const next = n->next;
        dispatch_async_f(n->q, (void *)n->b, call_block), dispatch_release(n->q), free(n);
        n = next;
    }
}
void dispatch_group_async(dispatch_group_t g, dispatch_queue_t q, dispatch_block_t b) {
    dispatch_retain(g), dispatch_group_enter(g);
    dispatch_async(q, ^{ b(), dispatch_group_leave(g), dispatch_release(g); });
}
void dispatch_group_notify(dispatch_group_t x, dispatch_queue_t q, dispatch_block_t b) {
    FakeSemaphore *const g = (FakeSemaphore *)(void *)x;
    pthread_mutex_lock(&g->m);
    const bool now = !g->value;
    if (!now) {
        struct notify *const n = malloc(sizeof(*n)), **at = &g->notify;
        *n = (struct notify){NULL, q, (dispatch_block_t)_Block_copy((const void *)b)}, dispatch_retain(q);
        while (*at) at = &(*at)->next;
        *at = n;
    }
    pthread_mutex_unlock(&g->m);
    if (now) dispatch_async(q, b);
}
long dispatch_group_wait(dispatch_group_t x, dispatch_time_t until) {
    FakeSemaphore *const g = (FakeSemaphore *)(void *)x;
    pthread_mutex_lock(&g->m);
    const long r = wait_for(g, true, until);
    pthread_mutex_unlock(&g->m);
    return r;
}

/* ---- data ---- */

@interface FakeData : NSData {
@public
    const void *bytes;
    size_t size;
    dispatch_block_t destructor;
    dispatch_queue_t queue;
}
@end
const dispatch_block_t _dispatch_data_destructor_free = ^{}, _dispatch_data_destructor_munmap = ^{};
@implementation FakeData
- (const void *)bytes { return bytes; }
- (NSUInteger)length { return size; }
- (void)dealloc {
    if (destructor == _dispatch_data_destructor_free) free((void *)bytes);
    else if (destructor) dispatch_async_f(queue ? queue : dispatch_get_global_queue(0, 0), (void *)destructor, call_block);
    if (queue) dispatch_release(queue);
    [super dealloc];
}
@end
dispatch_data_t dispatch_data_create(const void *b, size_t n, dispatch_queue_t q, dispatch_block_t destructor) {
    FakeData *const d = [FakeData new];
    d->bytes = b, d->size = n;
    if (!destructor) d->bytes = memcpy(malloc(n ? n : 1), b, n), d->destructor = _dispatch_data_destructor_free;
    else d->destructor = (dispatch_block_t)_Block_copy((const void *)destructor), d->queue = q;
    if (d->queue) dispatch_retain(d->queue);
    return (dispatch_data_t)(void *)d;
}
size_t dispatch_data_get_size(dispatch_data_t d) { return [(FakeData *)(void *)d length]; }
dispatch_data_t dispatch_data_create_map(dispatch_data_t d, const void **b, size_t *n) {
    if (b) *b = [(FakeData *)(void *)d bytes];
    if (n) *n = [(FakeData *)(void *)d length];
    return dispatch_retain(d), d;
}
