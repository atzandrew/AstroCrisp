/* SPDX-License-Identifier: MIT */
/* commands/ as a program sees it, on the stand-in for Metal's base classes, which ends the program when a rule of theirs is broken, or in macOS on the real ones
 * (commands_bases.sh): single cases, and then 8 threads on 4 queues with everything let go at every moment. Units are C functions on the fake GPU's thread.
 *   commands_metal_test [ROUNDS] */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "commands/objects.h"
#include "fake.h"
#include "fake_g57.h"
#include "program.h"

@interface NSObject (Spi) /* not in program.h: programs don't call these */
- (id)userInfo;
- (id)objectForKey:(id)k;
- (void)setProtectionOptions:(NSUInteger)o;
- (void)setCompletionQueue:(dispatch_queue_t)q;
- (void)encodeWaitForEvent:(id)e value:(uint64_t)v timeout:(uint32_t)t;
- (BOOL)setGPUPriority:(NSUInteger)p;
- (NSUInteger)getGPUPriority;
- (NSUInteger)getBackgroundGPUPriority;
- (NSString *)domain;
- (BOOL)isEqual:(id)o;
@end
#ifdef __APPLE__
void commands_macos(void);
extern atomic_uint commands_ports;
#endif
static AstroG57Device *device;
static atomic_uint clock_now = 1, resources_alive;

/* ---- work ---- */

struct record { atomic_uint runs, began, scheduled, completed; bool fails; id unit_of; };
static void run_unit(uint64_t argument, void *(*at)(uint64_t gpu, uint64_t bytes, bool writes)) {
    struct record *const r = (struct record *)argument;
    atomic_store(&r->began, atomic_fetch_add(&clock_now, 1));
    atomic_fetch_add(&r->runs, 1);
}
static void gone(struct g57m_object *o) { atomic_fetch_sub(&resources_alive, 1), free(o); }
static struct g57m_resource *new_resource(void) { /* only for order */
    struct g57m_resource *const r = calloc(1, sizeof(*r));
    g57m_object_init(&r->object, gone), atomic_fetch_add(&resources_alive, 1);
    return r->root = r, r->device = astro_device(device), r->bytes = 64, r->tracked = r->writable = true, r;
}
/* One unit that writes 'on' */
static void work(id buffer, struct record *r, struct g57m_resource *on, id fence, bool update) {
    struct g57m_commands *const c = [buffer astroCommands];
    struct g57m_piece p;
    if (!g57m_take(astro_device(device), G57M_JOBS, 256, 128, &p)) abort();
    g57m_commands_give(c, &p);
    uint32_t *const w = memset(p.cpu, 0, 256);
    const fake_g57_job job = run_unit;
    const uint64_t argument = (uintptr_t)r, next = r->fails ? p.gpu + 128 : 0;
    w[4] = 127 << 1, memcpy(w + 6, &next, 8), memcpy(w + 8, &job, 8), memcpy(w + 10, &argument, 8);
    const struct g57m_use use = {.resource = on, .access = 3};
    const struct g57m_fence_use f = {fence ? [fence astroFence] : NULL, update};
    if (on) g57m_commands_bind(c, on);
    CHECK(g57m_add_unit(c, &(struct g57m_unit){.item = {.kind = G57_COMPUTE, .first = p.gpu}, .use = &use, .uses = on != NULL, .fence = &f, .fences = fence != nil, .encoder = ((AstroG57CommandBuffer *)buffer)->encoders++}),
          "a unit is not taken");
}
static void watch(id buffer, struct record *r) {
    [buffer addScheduledHandler:^(id b) { CHECK(!atomic_load(&r->completed), "scheduled after completed"); atomic_fetch_add(&r->scheduled, 1); }];
    [buffer addCompletedHandler:^(id b) {
        CHECK(atomic_load(&r->scheduled) == 1, "completed, and scheduled %u times", atomic_load(&r->scheduled));
        CHECK([b status] == (r->fails ? 5 : 4), "status %lu, %s", [b status], [b error] ? [[[b error] localizedDescription] UTF8String] : "no error");
        atomic_fetch_add(&r->completed, 1);
    }];
}
static void check_error(id b, NSInteger code, const char *what) {
    [b waitUntilCompleted];
    NSError *const e = [b error];
    CHECK([b status] == 5 && e && [e code] == code, "%s: status %lu, code %ld, %s", what, [b status], e ? [e code] : -1l, e ? [[e localizedDescription] UTF8String] : "no error");
    CHECK([[e domain] isEqual:MTLCommandBufferErrorDomain], "%s: domain %s", what, e ? [[e domain] UTF8String] : "none");
}
/* The kernel has signalled it before the command buffer is over. Waiting for it is another way to see it, by the event's own means */
static bool has(id event, uint64_t v) { return [event waitUntilSignaledValue:v timeoutMS:10000] && [event signaledValue] == v; }

/* ---- single cases ---- */

static void order_of_enqueue(id q) { /* M2 */
    struct record r[2] = {0};
    struct g57m_resource *const on = new_resource();
    id a = [q commandBuffer], b = [q commandBuffer];
    work(a, &r[0], on, nil, false), work(b, &r[1], on, nil, false);
    watch(a, &r[0]), watch(b, &r[1]);
    [a enqueue], [b enqueue];
    [b commit];
    usleep(3000);
    CHECK(!atomic_load(&r[1].began), "the second one runs before the first is committed");
    [a commit];
    [b waitUntilCompleted];
    CHECK([a status] == 4, "the second one has ended before the first");
    CHECK(atomic_load(&r[0].began) < atomic_load(&r[1].began), "the order of enqueue isn't kept");
    CHECK([b GPUEndTime] >= [b GPUStartTime] && [b GPUStartTime] > 0 && [b kernelStartTime] > 0, "times %f to %f", [b GPUStartTime], [b GPUEndTime]);
    g57m_drop(on);
}
static void failures(id q) {
    struct record r[3] = {{.fails = true}, {0}, {0}};
    struct g57m_resource *const on = new_resource();
    id event = [device newSharedEvent], b = [q commandBuffer], next = [q commandBuffer];
    work(b, &r[0], on, nil, false), [b encodeSignalEvent:event value:1], work(b, &r[1], on, nil, false), [b encodeSignalEvent:event value:2];
    work(next, &r[2], on, nil, false);
    [b commit], [next commit];
    check_error(b, 1, "a job that fails");
    NSError *const below = [[[b error] userInfo] objectForKey:NSUnderlyingErrorKey];
    CHECK(below && [below code] == G57_JOB_FAULT && [[below domain] isEqual:@"AstroG57Error"], "the error below has code %ld", below ? [below code] : -1l);
    CHECK(has(event, 2), "signals of a failed one: %llu", (unsigned long long)[event signaledValue]);
    [next waitUntilCompleted];
    CHECK([next status] == 4 && !atomic_load(&r[1].runs) && atomic_load(&r[2].runs) == 1, "behind a failed one: status %lu, runs %u and %u", [next status], atomic_load(&r[1].runs), atomic_load(&r[2].runs));
    b = [q commandBuffer], [b setProtectionOptions:1], [b commit], check_error(b, 1, "protected memory");
    b = [q commandBuffer], [b encodeWaitForEvent:event value:2 timeout:5], [b commit], check_error(b, 1, "a wait with a time limit");
    b = [q commandBuffer], [b encodeWaitForEvent:nil value:2], [b commit], check_error(b, 9, "no event");
    b = [q commandBuffer], g57m_commands_fail([b astroCommands], G57M_NO_MEMORY, "test"), [b encodeSignalEvent:event value:3], [b commit], check_error(b, 8, "no memory");
    CHECK(has(event, 3), "signal of one that never ran: %llu", (unsigned long long)[event signaledValue]);
    [event release], g57m_drop(on);
}
static void codes(void) {
    static const int of[] = {[G57_PAGE_FAULT] = 3, [G57_JOB_FAULT] = 1, [G57_HEAP_FULL] = 8, [G57_NO_MEMORY] = 8, [G57_TOO_LONG] = 2, [G57_LOST] = 1, [G57_CANCELLED] = 1, [G57_GPU_GONE] = 11, [9] = 1};
    CHECK(!astro_end_error(&(struct g57m_end){.encoder = ~0u}), "an error for a good end");
    for (uint32_t i = 1; i <= 9; i++) {
        NSError *const e = astro_end_error(&(struct g57m_end){.result = i, .encoder = 7});
        CHECK([e code] == of[i] && [[e localizedDescription] length], "result %u gives %ld", i, [e code]);
    }
    CHECK([astro_library_error(3, "text") code] == 3, "the library's error");
}
static void events(id q, id q2) {
    struct record r[2] = {0};
    id event = [device newSharedEvent], other = [device newEvent];
    id a = [q commandBuffer], b = [q2 commandBufferWithUnretainedReferences];
    watch(a, &r[0]);
    [a encodeWaitForEvent:event value:1], work(a, &r[0], NULL, nil, false), [a encodeSignalEvent:other value:5], [a commit];
    [b encodeWaitForEvent:other value:5], work(b, &r[1], NULL, nil, false), [b commit];
    usleep(3000);
    CHECK(!atomic_load(&r[0].scheduled) && !atomic_load(&r[1].runs), "it doesn't wait for the event");
    [event setSignaledValue:1];
    [b waitUntilCompleted], [a waitUntilCompleted];
    CHECK(atomic_load(&r[0].began) < atomic_load(&r[1].began), "the events' order isn't kept");
    struct g57m_event *const e = astro_event(event, astro_device(device)), *const again = astro_event(event, astro_device(device));
    CHECK(e && e == again, "the kernel's handle is made each time");
    g57m_drop(e), g57m_drop(again), [event release], [other release];
}
@interface TestSet : NSObject { @public struct g57m_list *list; atomic_uint asked; } @end
@implementation TestSet
- (struct g57m_list *)astroList { return atomic_fetch_add(&asked, 1), g57m_keep(list); }
@end
static void sets(id q) {
    TestSet *const s = [TestSet new], *const t = [TestSet new];
    struct g57m_list *const list = calloc(1, sizeof(*list));
    g57m_object_init(&list->object, gone), atomic_fetch_add(&resources_alive, 1), s->list = t->list = list;
    id b = [q commandBuffer];
    [q addResidencySet:s], [q addResidencySet:s], [b useResidencySet:t];
    [b commit], [b waitUntilCompleted];
    CHECK(s->asked == 1 && t->asked == 1, "asked %u and %u times", s->asked, t->asked);
    [q removeResidencySet:s];
    b = [q commandBuffer], [b commit], [b waitUntilCompleted];
    CHECK(s->asked == 1, "a set is used after it was taken out");
    fake_idle();
    CHECK(fake_references(s) == 1, "the queue keeps %u references on a set", fake_references(s) - 1);
    CHECK(atomic_load(&list->object.references) == 1, "%u references on its list", atomic_load(&list->object.references));
    [s release], g57m_drop(list);
    [b waitUntilCompleted], [t autorelease];
}
static void fences_and_levels(id q) {
    struct record r[2] = {0};
    id fence = [device newFence], b = [q commandBuffer];
    CHECK([fence device] == device, "the fence's device");
    work(b, &r[0], NULL, fence, true), work(b, &r[1], NULL, fence, false);
    [fence release];
    [b commit], [b waitUntilCompleted];
    CHECK(atomic_load(&r[0].began) < atomic_load(&r[1].began), "the fence's order isn't kept");
    AstroG57Queue *const p = [device newCommandQueue];
    CHECK([p getGPUPriority] == 1 && [p getBackgroundGPUPriority] == 2, "levels %lu and %lu", [p getGPUPriority], [p getBackgroundGPUPriority]);
    CHECK([p setGPUPriority:3] && [p getGPUPriority] == 3 && ![p setGPUPriority:6] && [p getGPUPriority] == 3, "level %lu", [p getGPUPriority]);
    b = [p commandBuffer], [b commit], [b waitUntilCompleted];
    CHECK(![p setGPUPriority:1] && [p getGPUPriority] == 3, "the level changes after the first work");
    CHECK([b device] == device && [(id)p device] == device, "the device");
    [p release];
}

/* The GPU goes while one command buffer waits and before the next one comes: both end with an error, and who waits for their signals goes on. On a device of its own */
static void without_gpu(void) {
    AstroG57Device *const d = [[AstroG57Device alloc] initWithAcceleratorPort:0], *const keep = device;
    void *const pool = objc_autoreleasePoolPush();
    device = d;
    static struct record r[3] = {{.fails = true}, {.fails = true}, {.fails = true}};
    id never = [d newSharedEvent], event = [d newSharedEvent], q = [d newCommandQueue], b[3];
    for (uint32_t i = 0; i < 3; i++) {
        b[i] = [q commandBuffer];
        watch(b[i], &r[i]);
        if (!i) [b[i] encodeWaitForEvent:never value:1];
        work(b[i], &r[i], NULL, nil, false), [b[i] encodeSignalEvent:event value:i + 1];
    }
    [b[0] commit], [b[1] commit];
    usleep(3000);
    pthread_mutex_lock(&d->g57.order->lock);
    d->g57.order->gone = true; /* what the kernel's answer does */
    pthread_mutex_unlock(&d->g57.order->lock);
    [b[2] commit];
    for (uint32_t i = 0; i < 3; i++) check_error(b[i], 11, "the GPU is gone");
    CHECK(has(event, 3), "the signals of those that are lost: %llu", (unsigned long long)[event signaledValue]);
    for (uint32_t i = 0; i < 3; i++) CHECK(atomic_load(&r[i].scheduled) == 1 && atomic_load(&r[i].completed) == 1 && !atomic_load(&r[i].runs), "scheduled %u, completed %u", atomic_load(&r[i].scheduled), atomic_load(&r[i].completed));
    [q release], [event release];
    objc_autoreleasePoolPop(pool);
    device = keep, [d release], fake_idle();
    [never release]; /* not before the connection is closed: the GPU isn't really gone here, and whoever waits goes on when an event goes */
}

/* What we hang on an event: made at its first use, the same at the next one, with the device until the event goes. Then the device goes, too */
static void event_handle(void) {
    AstroG57Device *const d = [[AstroG57Device alloc] initWithAcceleratorPort:0], *const keep = device;
    const unsigned handles = fake_living("AstroG57EventHandle"), devices = fake_living("AstroG57Device");
    void *const pool = objc_autoreleasePoolPush();
    device = d;
    id event = [d newSharedEvent], q = [d newCommandQueue], b = [q commandBuffer];
    struct record r = {0};
    CHECK(fake_living("AstroG57EventHandle") == handles, "a handle before the first use");
    [b encodeWaitForEvent:event value:1], work(b, &r, NULL, nil, false), [b encodeSignalEvent:event value:2];
    CHECK(fake_living("AstroG57EventHandle") == handles + 1, "%u handles", fake_living("AstroG57EventHandle") - handles);
    [b commit], [event setSignaledValue:1], [b waitUntilCompleted];
    CHECK([b status] == 4 && atomic_load(&r.runs) == 1 && has(event, 2), "status %lu, runs %u", [b status], atomic_load(&r.runs));
    [q release], [d release];
    objc_autoreleasePoolPop(pool), fake_idle();
    CHECK(fake_living("AstroG57Device") == devices && fake_living("AstroG57EventHandle") == handles + 1, "the event's handle doesn't keep its device");
    [event release];
    for (uint32_t i = 0; i < 3000 && fake_living("AstroG57Device") != devices - 1; i++) usleep(1000);
    CHECK(fake_living("AstroG57EventHandle") == handles && fake_living("AstroG57Device") == devices - 1, "%u handles and %u devices are left", fake_living("AstroG57EventHandle") - handles,
          fake_living("AstroG57Device") + 1 - devices);
    device = keep;
}

static void hold(void *x) { while (!atomic_load((atomic_bool *)x)) usleep(100); }
/* Handlers run where the program wants them: nothing comes while its queue is busy */
static void own_completion_queue(void) {
    static atomic_bool go;
    struct record r = {0};
    const dispatch_queue_t mine = dispatch_queue_create("the program's", NULL);
    id q = [device newCommandQueue], b = [q commandBuffer];
    [q setCompletionQueue:mine];
    dispatch_async_f(mine, &go, hold);
    watch(b, &r), work(b, &r, NULL, nil, false), [b commit];
    for (uint32_t i = 0; i < 1000 && !atomic_load(&r.runs); i++) usleep(1000);
    usleep(5000);
    CHECK(atomic_load(&r.runs) && !atomic_load(&r.scheduled) && !atomic_load(&r.completed), "runs %u, scheduled %u, completed %u", atomic_load(&r.runs), atomic_load(&r.scheduled), atomic_load(&r.completed));
    atomic_store(&go, true);
    [b waitUntilCompleted];
    CHECK(atomic_load(&r.completed) == 1, "completed %u times", atomic_load(&r.completed));
    [q release], dispatch_release(mine);
}

/* Six enqueued in order and committed backwards, each with three handlers of both kinds: all once, in the order of adding, one command buffer after the other */
static void order_of_handlers(id q) {
    static atomic_uint turn;
    static uint32_t at[6][6];
    static struct record r[6];
    void *const pool = objc_autoreleasePoolPush();
    struct g57m_resource *const on = new_resource();
    id b[6];
    memset(at, 0, sizeof(at)), atomic_store(&turn, 0);
    for (uint32_t i = 0; i < 6; i++) b[i] = [q commandBuffer], work(b[i], &r[i], on, nil, false);
    for (uint32_t i = 0; i < 6; i++) {
        for (uint32_t k = 0; k < 3; k++) {
            [b[i] addScheduledHandler:^(id x) { at[i][k] = at[i][k] ? ~0u : atomic_fetch_add(&turn, 1) + 1; }];
            [b[i] addCompletedHandler:^(id x) { at[i][3 + k] = at[i][3 + k] ? ~0u : atomic_fetch_add(&turn, 1) + 1; }];
        }
        [b[i] enqueue];
    }
    for (uint32_t i = 6; i--;) [b[i] commit];
    [b[5] waitUntilCompleted];
    usleep(20000); /* one that comes a second time */
    CHECK(atomic_load(&turn) == 36, "%u handlers of 36 ran", atomic_load(&turn));
    for (uint32_t i = 0; i < 6; i++) {
        for (uint32_t k = 1; k < 6; k++) CHECK(at[i][k] > at[i][k - 1], "command buffer %u: handler %u is the %uth, and the one before it the %uth", i, k, at[i][k], at[i][k - 1]);
        if (i) CHECK(at[i][0] > at[i - 1][0] && at[i][3] > at[i - 1][5], "command buffer %u is told before %u", i, i - 1);
        if (i) CHECK(atomic_load(&r[i].began) > atomic_load(&r[i - 1].began), "%u runs before %u", i, i - 1);
    }
    g57m_drop(on);
    objc_autoreleasePoolPop(pool);
}

/* Who waits comes back after all handlers, however many wait */
struct waits { id b; atomic_uint *heard; bool scheduled; };
static void *one_waits(void *x) {
    struct waits *const w = x;
    void *const pool = objc_autoreleasePoolPush();
    if (w->scheduled) {
        [w->b waitUntilScheduled];
        CHECK([w->b status] >= 3, "scheduled, and the status is %lu", [w->b status]);
    } else {
        [w->b waitUntilCompleted];
        CHECK([w->b status] == 4 && atomic_load(w->heard) == 2, "back with status %lu and %u handlers", [w->b status], atomic_load(w->heard));
    }
    objc_autoreleasePoolPop(pool);
    return NULL;
}
static void many_wait(id q) {
    for (uint32_t round = 0; round < 8; round++) {
        void *const pool = objc_autoreleasePoolPush();
        atomic_uint heard = 0, *const h = &heard;
        struct record r = {0};
        id event = [device newSharedEvent], b = [q commandBuffer];
        [b encodeWaitForEvent:event value:1], work(b, &r, NULL, nil, false);
        for (uint32_t k = 0; k < 2; k++) [b addCompletedHandler:^(id x) { usleep(2000), atomic_fetch_add(h, 1); }];
        [b commit];
        pthread_t t[8];
        struct waits w[8];
        for (uint32_t i = 0; i < 8; i++) {
            w[i] = (struct waits){b, h, i % 4 == 3}, pthread_create(&t[i], NULL, one_waits, &w[i]);
            usleep(1000);
        }
        CHECK(!atomic_load(&heard) && [b status] < 3, "it doesn't wait for the event: status %lu", [b status]);
        [event setSignaledValue:1];
        for (uint32_t i = 0; i < 8; i++) pthread_join(t[i], NULL);
        [event release];
        objc_autoreleasePoolPop(pool);
    }
}

/* A queue with 3 places: who wants a fourth command buffer waits until one is over, and then it goes on so for 200 */
struct fill { id q; atomic_uint got; };
static void *fills(void *x) {
    struct fill *const f = x;
    for (uint32_t i = 0; i < 200; i++) {
        void *const pool = objc_autoreleasePoolPush();
        id b = [f->q commandBuffer];
        atomic_fetch_add(&f->got, 1);
        struct record *const r = calloc(1, sizeof(*r));
        watch(b, r), work(b, r, NULL, nil, false);
        [b addCompletedHandler:^(id y) { CHECK(atomic_load(&r->runs) == 1, "ran %u times", atomic_load(&r->runs)); free(r); }];
        [b commit];
        objc_autoreleasePoolPop(pool);
    }
    return NULL;
}
static void full_queue(void) {
    struct fill f = {.q = [device newCommandQueueWithMaxCommandBufferCount:3]};
    void *const pool = objc_autoreleasePoolPush();
    id event = [device newSharedEvent], first = [f.q commandBuffer];
    [first encodeWaitForEvent:event value:1], [first commit];
    pthread_t t;
    pthread_create(&t, NULL, fills, &f);
    for (uint32_t i = 0; i < 2000 && atomic_load(&f.got) < 2; i++) usleep(1000);
    usleep(50000);
    CHECK(atomic_load(&f.got) == 2, "%u more command buffers from a queue with 3 places", atomic_load(&f.got));
    [event setSignaledValue:1];
    pthread_join(t, NULL);
    CHECK(atomic_load(&f.got) == 200);
    id last = [f.q commandBuffer];
    [last commit], [last waitUntilCompleted];
    CHECK([last status] == 4, "status %lu", [last status]);
    [event release];
    objc_autoreleasePoolPop(pool);
    [f.q release];
}

/* Without references nothing is kept of what it uses; with them until it is over */
static void references(id q) {
    for (uint32_t retains = 0; retains < 2; retains++) {
        void *const pool = objc_autoreleasePoolPush();
        struct record r = {0};
        struct g57m_resource *const on = new_resource();
        id gate = [device newSharedEvent], mine = [device newSharedEvent], b = retains ? [q commandBuffer] : [q commandBufferWithUnretainedReferences];
        CHECK([b retainedReferences] == (BOOL)retains, "retainedReferences");
        const unsigned before = fake_references(mine);
        [b encodeWaitForEvent:gate value:1], work(b, &r, on, nil, false), [b encodeSignalEvent:mine value:1];
        CHECK(fake_references(mine) == before + retains && atomic_load(&on->object.references) == 1 + retains, "%s references: %u on the event, %u on the resource", retains ? "with" : "without",
              fake_references(mine) - before, atomic_load(&on->object.references) - 1);
        [b commit], [gate setSignaledValue:1], [b waitUntilCompleted];
        CHECK(atomic_load(&on->object.references) == 1 && has(mine, 1), "%u references on the resource", atomic_load(&on->object.references) - 1);
        for (uint32_t i = 0; i < 1000 && fake_references(mine) != before; i++) usleep(1000);
        CHECK(fake_references(mine) == before, "%u references on the event are left", fake_references(mine) - before);
        [gate release], [mine release], g57m_drop(on);
        objc_autoreleasePoolPop(pool);
    }
}

/* To and fro: the GPU signals 1, a listener hears it and answers 2, for which the next one waits on another queue, and so on */
static void events_both_ways(id q, id q2) {
    enum { TIMES = 20 };
    static struct record r[TIMES];
    static atomic_uint told;
    void *const pool = objc_autoreleasePoolPush();
    id event = [device newSharedEvent], listener = [objc_getClass("MTLSharedEventListener") new], last = nil;
    for (uint32_t i = 0; i < TIMES; i++) {
        [event notifyListener:listener atValue:2 * i + 1 block:^(id e, uint64_t v) {
            CHECK(v == 2 * i + 1 && atomic_load(&r[i].runs) == 1, "told %llu for %u after %u runs", (unsigned long long)v, 2 * i + 1, atomic_load(&r[i].runs));
            CHECK(i + 1 == TIMES || !atomic_load(&r[i + 1].runs), "the next one hasn't waited");
            atomic_fetch_add(&told, 1), [e setSignaledValue:v + 1];
        }];
        last = [i % 2 ? q : q2 commandBuffer];
        if (i) [last encodeWaitForEvent:event value:2 * i];
        work(last, &r[i], NULL, nil, false), [last encodeSignalEvent:event value:2 * i + 1], [last commit];
    }
    [last waitUntilCompleted];
    CHECK(has(event, 2 * TIMES), "it ends at %llu", (unsigned long long)[event signaledValue]);
    CHECK(atomic_load(&told) == TIMES, "told %u times", atomic_load(&told));
    [listener release], [event release];
    objc_autoreleasePoolPop(pool);
}

/* ---- everybody at once ---- */

enum { THREADS = 8, SHARED = 4 };
static id shared[SHARED];
static uint32_t rounds = 400;
static atomic_uint made, heard;
static uint64_t began; /* in macOS under QEMU it takes long, and one wants to see whether it goes on */
struct pair { struct record r[3]; atomic_uint left; struct g57m_resource *on; bool inner; };
static void pair_over(struct pair *p) {
    if (atomic_fetch_sub(&p->left, 1) != 1) return;
    for (uint32_t i = 0; i < 2; i++) {
        CHECK(atomic_load(&p->r[i].scheduled) == 1 && atomic_load(&p->r[i].completed) == 1, "scheduled %u, completed %u times", atomic_load(&p->r[i].scheduled), atomic_load(&p->r[i].completed));
        CHECK(atomic_load(&p->r[i].runs) == 1, "a unit ran %u times", atomic_load(&p->r[i].runs));
    }
    CHECK(atomic_load(&p->r[0].began) < atomic_load(&p->r[1].began), "the order of enqueue isn't kept");
    CHECK(!p->inner || atomic_load(&p->r[2].runs) == 1, "what the handler sent ran %u times", atomic_load(&p->r[2].runs));
    g57m_drop(p->on), free(p);
}
static void *one_thread(void *argument) {
    uint32_t seed = (uint32_t)(uintptr_t)argument * 7919 + 1;
#define ANY(n) ((seed = seed * 1103515245 + 12345) >> 16) % (n)
    void *const outer = objc_autoreleasePoolPush();
    id event = [device newSharedEvent];
    for (uint32_t i = 0; i < rounds; i++) {
        if (argument == (void *)1 || argument == (void *)101) if (i % 10 == 0) printf("round %u, %u of %u command buffers are over, %llu s\n", i, atomic_load(&heard), atomic_load(&made), (unsigned long long)(g57m_now_us() - began) / 1000000);
        void *const pool = objc_autoreleasePoolPush();
        struct pair *const p = calloc(1, sizeof(*p));
        const bool own = ANY(4) == 0, wrong_way = ANY(2), waits = ANY(4) == 0, bare = ANY(4) == 0;
        id q = own ? [device newCommandQueue] : [shared[ANY(SHARED)] retain];
        atomic_init(&p->left, 2), p->on = new_resource(), p->inner = ANY(3) == 0, p->r[0].fails = ANY(10) == 0;
        id b[2];
        for (uint32_t k = 0; k < 2; k++) {
            b[k] = [bare && k ? [q commandBufferWithUnretainedReferences] : [q commandBuffer] retain];
            watch(b[k], &p->r[k]);
            work(b[k], &p->r[k], p->on, nil, false);
        }
        /* Signalled by the first and waited for by the second. The event lives as long as this thread, which waits for its last one */
        if (ANY(3) == 0) [b[0] encodeSignalEvent:event value:i + 1], [b[1] encodeWaitForEvent:event value:i + 1];
        if (p->inner)
            [b[0] addCompletedHandler:^(id x) { /* commits and waits in a handler, on a queue of its own, which goes at once */
                id mine = [device newCommandQueue], y = [[mine commandBuffer] retain];
                work(y, &p->r[2], NULL, nil, false);
                [y commit], [mine release], [y waitUntilCompleted];
                CHECK([y status] == 4, "in a handler: status %lu", [y status]);
                [y release];
            }];
        for (uint32_t k = 0; k < 2; k++) [b[k] addCompletedHandler:^(id x) { atomic_fetch_add(&heard, 1), pair_over(p); }];
        atomic_fetch_add(&made, 2);
        [b[0] enqueue], [b[1] enqueue];
        if (own && ANY(2)) [q release], q = nil;
        [b[wrong_way] commit];
        if (ANY(4) == 0) usleep(ANY(200));
        if (ANY(2)) [b[wrong_way] release], b[wrong_way] = nil;
        id last = b[!wrong_way];
        [last commit];
        if (waits || i + 1 == rounds) [last waitUntilCompleted];
        [b[0] release], [b[1] release], [q release];
        if (ANY(50) == 0) { /* never committed */
            struct record never = {0};
            work([shared[0] commandBuffer], &never, NULL, nil, false);
        }
        objc_autoreleasePoolPop(pool);
    }
    while (atomic_load(&heard) < atomic_load(&made)) usleep(100);
    [event release];
    objc_autoreleasePoolPop(outer);
    return NULL;
}

int main(int count, char **argument) {
    if (count > 1) rounds = (uint32_t)atoi(argument[1]);
    setvbuf(stdout, NULL, _IOLBF, 0);
#ifdef __APPLE__
    commands_macos();
#endif
    began = g57m_now_us();
    void *pool = objc_autoreleasePoolPush();
    device = [[AstroG57Device alloc] initWithAcceleratorPort:0];
    if (!device) return 2;
    for (uint32_t i = 0; i < SHARED; i++) shared[i] = [device newCommandQueue];
    order_of_enqueue(shared[0]), failures(shared[0]), codes(), events(shared[0], shared[1]), sets(shared[2]), fences_and_levels(shared[0]), own_completion_queue(), without_gpu(), event_handle();
    order_of_handlers(shared[0]), many_wait(shared[1]), full_queue(), references(shared[2]), events_both_ways(shared[2], shared[3]);
    printf("single cases: %llu s\n", (unsigned long long)(g57m_now_us() - began) / 1000000);
    for (uint32_t k = 0; k < 2; k++) {
        fake_g57_set(&(struct fake_g57_settings){.newest_first = k, .quiet_us = 20, .late_us = k ? 50 : 0});
        pthread_t t[THREADS];
        for (uintptr_t i = 0; i < THREADS; i++) pthread_create(&t[i], NULL, one_thread, (void *)(i + 1 + k * 100));
        for (uint32_t i = 0; i < THREADS; i++) pthread_join(t[i], NULL);
    }
    objc_autoreleasePoolPop(pool);
    fake_idle();
    /* The device goes with the last queue, which goes with its last command buffer */
    pool = objc_autoreleasePoolPush();
    id last = [[shared[0] commandBuffer] retain];
    objc_autoreleasePoolPop(pool);
    for (uint32_t i = 0; i < SHARED; i++) [shared[i] release];
    [last commit], [last release], [device release];
    fake_idle();
    for (uint32_t i = 0; i < 2000 && fake_living("AstroG57"); i++) usleep(1000), fake_idle();
    CHECK(fake_living("AstroG57") == 0, "%u objects are left", fake_living("AstroG57"));
    if (fake_living("AstroG57")) fake_print_living("AstroG57");
    CHECK(atomic_load(&resources_alive) == 0, "%u resources are left", atomic_load(&resources_alive));
    CHECK(atomic_load(&heard) == atomic_load(&made), "%u of %u command buffers were heard of", atomic_load(&heard), atomic_load(&made));
#ifdef __APPLE__
    CHECK(atomic_load(&commands_ports) > 0, "no event had a port");
    printf("%u events of macOS's with a port\n", atomic_load(&commands_ports));
#endif
    CHECK(fake_wrongs() == 0, "%u rules broken", fake_wrongs());
    return check_end("commands, as Metal");
}
