/* SPDX-License-Identifier: MIT */
/* The stand-in for macOS itself: references, blocks, dispatch queues, a queue's order and its rules. With a driver of ten lines below it. */
#include <pthread.h>
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "dispatch.h"
#include "fake.h"
#include "program.h"

/* A driver whose command buffers end at once, or as 'wrong' says */
enum wrong { RIGHT, TWICE, NEVER_SCHEDULED, BACKWARDS, NO_SUPER };
static enum wrong wrong;
@interface TinyBuffer : _MTLCommandBuffer
@end
@implementation TinyBuffer
- (id)device { return nil; }
@end
@interface TinyEncoder : _MTLCommandEncoder
@end
@implementation TinyEncoder
- (void)endEncoding { if (wrong != NO_SUPER) [super endEncoding]; }
@end
@interface TinyQueue : _MTLCommandQueue {
@public
    dispatch_queue_t gpu;
    atomic_uint given;
}
@end
@implementation TinyQueue
- (id)initWithDevice:(id)d descriptor:(id)e { return (self = [super initWithDevice:d descriptor:e]) ? gpu = dispatch_queue_create("gpu", NULL), self : nil; }
- (void)dealloc { dispatch_release(gpu), [super dealloc]; }
- (id)commandBuffer { return [[[TinyBuffer alloc] initWithQueue:self retainedReferences:YES] autorelease]; }
- (void)submitCommandBuffers:(id *)b count:(NSUInteger)n {
    atomic_fetch_add(&given, (unsigned)n);
    for (NSUInteger i = 0; i < n; i++) {
        _MTLCommandBuffer *const x = [b[wrong == BACKWARDS ? n - 1 - i : i] retain];
        [self retain];
        dispatch_async(gpu, ^{
            if (wrong != NEVER_SCHEDULED) [x didScheduleWithStartTime:1 endTime:2 error:nil];
            [self commandBufferDidComplete:x startTime:3 completionTime:4 error:nil];
            if (wrong == TWICE) [self commandBufferDidComplete:x startTime:3 completionTime:4 error:nil];
            [x release], [self release];
        });
    }
}
@end
@interface TinyDevice : _MTLDevice
@end
@implementation TinyDevice
- (id)newCommandQueueWithDescriptor:(id)d { return [[TinyQueue alloc] initWithDevice:self descriptor:d]; }
@end

static id device;
static void *commits(void *q) {
    for (int i = 0; i < 300; i++) {
        void *const pool = objc_autoreleasePoolPush();
        __block int order = 0;
        id b = [(id)q commandBuffer];
        [b addScheduledHandler:^(id x) { CHECK([x status] == 3, "%lu", [x status]), CHECK(order++ == 0, "%d", order); }];
        [b addCompletedHandler:^(id x) { CHECK([x status] == 4, "%lu", [x status]), CHECK(order++ == 1, "%d", order); }];
        [b addCompletedHandler:^(id x) { CHECK(order++ == 2, "%d", order); }];
        [[[[TinyEncoder alloc] initWithCommandBuffer:b] autorelease] endEncoding];
        [b commit];
        if (i % 3 == 0) [b waitUntilCompleted], CHECK(order == 3, "%d handlers", order);
        objc_autoreleasePoolPop(pool);
    }
    return NULL;
}
static void broken(enum wrong w, unsigned says) {
    void *const pool = objc_autoreleasePoolPush();
    const unsigned before = fake_wrongs();
    wrong = w, fake_on_purpose(true);
    id q = [device newCommandQueue], b = [q commandBuffer], c = [q commandBuffer];
    [b enqueue];
    if (w == NO_SUPER) [[[[TinyEncoder alloc] initWithCommandBuffer:b] autorelease] endEncoding];
    [c commit], [b commit];
    fake_idle();
    [q release];
    objc_autoreleasePoolPop(pool);
    fake_idle();
    wrong = RIGHT, fake_on_purpose(false);
    CHECK(fake_wrongs() - before == says, "mistake %d is found %u times, not %u", w, fake_wrongs() - before, says);
    fake_expect_wrong(says);
}

void objc_setAssociatedObject(id o, const void *key, id v, uintptr_t policy);
id objc_getAssociatedObject(id o, const void *key);
static void associated(void) {
    static const char key;
    NSObject *const o = [NSObject new], *const hangs = [NSObject new];
    objc_setAssociatedObject(o, &key, hangs, 1 /* retained */);
    void *const pool = objc_autoreleasePoolPush(); /* what is asked for is autoreleased */
    CHECK(objc_getAssociatedObject(o, &key) == hangs, "");
    objc_autoreleasePoolPop(pool);
    CHECK(fake_references(hangs) == 2, "%u", fake_references(hangs));
    [o release];
    CHECK(fake_references(hangs) == 1, "%u", fake_references(hangs)), [hangs release];
}
int main(void) {
    associated();
    void *pool = objc_autoreleasePoolPush();
    const unsigned base = fake_living("");
    NSString *const f = [NSString stringWithFormat:@"%@ %5.2f %lu %s%%", @"abc", 1.5, 1ul << 40, "x"];
    CHECK([f isEqual:@"abc  1.50 1099511627776 x%"], "%s", [f UTF8String]);
    id d = [[objc_getClass("MTLTextureDescriptor") new] autorelease], e = [[d copy] autorelease];
    CHECK([d isEqual:e] && e != d, "a copy of a descriptor");
    id p = [[objc_getClass("MTLRenderPassDescriptor") new] autorelease];
    CHECK([[p copy] autorelease] != p, "a copy of a pass");

    /* queues */
    device = [TinyDevice new];
    {
        __block int n = 0, wrong_order = 0;
        dispatch_queue_t s = dispatch_queue_create("serial", NULL);
        for (int i = 0; i < 1000; i++) dispatch_async(s, ^{ wrong_order += n++ != i; });
        dispatch_sync(s, ^{ CHECK(n == 1000 && !wrong_order, "%d %d", n, wrong_order); });
        dispatch_release(s);
        dispatch_queue_t t = dispatch_queue_create("target", NULL), one = dispatch_queue_create_with_target("one", NULL, t), two = dispatch_queue_create("two", NULL);
        dispatch_set_target_queue(two, t);
        n = 0, wrong_order = 0;
        __block int inside = 0, second = 0;
        for (int i = 0; i < 200; i++) {
            dispatch_async(one, ^{ wrong_order += inside++ || n++ != i, usleep(10), inside--; });
            dispatch_async(two, ^{ wrong_order += inside++ || second++ != i, usleep(10), inside--; });
        }
        dispatch_sync(one, ^{ wrong_order += inside++ != 0, inside--; }), dispatch_sync(two, ^{ wrong_order += inside++ != 0, inside--; });
        CHECK(n == 200 && second == 200 && !wrong_order, "two queues with one target: %d %d %d", n, second, wrong_order);
        dispatch_release(one), dispatch_release(two), dispatch_release(t);
        dispatch_group_t g = dispatch_group_create();
        __block atomic_int m = 0;
        for (int i = 0; i < 100; i++) dispatch_group_async(g, dispatch_get_global_queue(0, 0), ^{ atomic_fetch_add(&m, 1); });
        CHECK(!dispatch_group_wait(g, DISPATCH_TIME_FOREVER) && atomic_load(&m) == 100, "%d", atomic_load(&m));
        dispatch_release(g);
    }
    /* eight threads, two queues of eight places */
    id q[2] = {[device newCommandQueueWithMaxCommandBufferCount:8], [device newCommandQueueWithMaxCommandBufferCount:8]};
    pthread_t t[8];
    for (int i = 0; i < 8; i++) pthread_create(t + i, NULL, commits, q[i & 1]);
    for (int i = 0; i < 8; i++) pthread_join(t[i], NULL);
    fake_idle();
    CHECK(atomic_load(&((TinyQueue *)q[0])->given) == 1200 && atomic_load(&((TinyQueue *)q[1])->given) == 1200, "given");
    /* the order of enqueue counts, not that of commit */
    {
        __block int n = 0;
        id a = [q[0] commandBuffer], b = [q[0] commandBuffer];
        [a enqueue], [b enqueue];
        [a addCompletedHandler:^(id x) { CHECK(n++ == 0, "%d", n); }], [b addCompletedHandler:^(id x) { CHECK(n++ == 1, "%d", n); }];
        [b commit], usleep(20000), CHECK([b status] == 2, "%lu", [b status]);
        [a commit], [b waitUntilCompleted], CHECK(n == 2, "%d", n);
        CHECK([a GPUStartTime] * 13e6 == 3 && [a GPUEndTime] * 13e6 == 4, "times %g %g", [a GPUStartTime], [a GPUEndTime]);
    }
    fake_idle(), [q[0] release], [q[1] release];
    /* events */
    {
        id s = [device newSharedEvent], l = [[objc_getClass("MTLSharedEventListener") new] autorelease], h = [s newSharedEventHandle];
        __block atomic_ulong told = 0;
        [s notifyListener:l atValue:5 block:^(id x, uint64_t v) { atomic_store(&told, v); }];
        CHECK(![s waitUntilSignaledValue:5 timeoutMS:10], "too early");
        [s setSignaledValue:4], usleep(20000), CHECK(!atomic_load(&told), "told at 4 already");
        dispatch_async(dispatch_get_global_queue(0, 0), ^{ [s setSignaledValue:7]; });
        CHECK([s waitUntilSignaledValue:5 timeoutMS:5000], "never");
        for (int i = 0; i < 1000 && !atomic_load(&told); i++) usleep(1000);
        fake_idle(), CHECK(atomic_load(&told) == 5, "%lu", atomic_load(&told));
        [s release], [h release];
    }
    /* what the stand-in has to notice: the buffer that came second waits for the first, so both are given together */
    broken(TWICE, 4), broken(NEVER_SCHEDULED, 2), broken(BACKWARDS, 1), broken(NO_SUPER, 2);
    [device release], device = nil;
    objc_autoreleasePoolPop(pool);
    fake_idle();
    const unsigned left = fake_living("") - base;
    CHECK(left <= 1, "%u objects are left", left); /* the global queue */
    if (left > 1) fake_print_living("");
    return check_end("fake");
}
