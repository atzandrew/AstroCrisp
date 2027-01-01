/* SPDX-License-Identifier: MIT */
/* Metal's base classes for drivers: what a queue, a command buffer and an encoder do by themselves, with the plug-in's classes below them. ../bases_test.m shows
 * that the plug-in's classes get the same calls in the same order from these as from the real ones. Stricter than those: see fake_wrong(). */
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "dispatch.h"
#include "fake.h"

#pragma clang diagnostic ignored "-Wincomplete-implementation"
#pragma clang diagnostic ignored "-Wobjc-missing-super-calls"

/* Time as mach_absolute_time has it on the Astro: 13 MHz */
struct mach_timebase_info { uint32_t numer, denom; };
int mach_timebase_info(struct mach_timebase_info *i) { return *i = (struct mach_timebase_info){1000, 13}, 0; }
uint64_t mach_absolute_time(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 13000000u + (uint64_t)t.tv_nsec * 13 / 1000;
}
int pthread_attr_set_qos_class_np(pthread_attr_t *a, unsigned qos, int relative) { return 0; }
NSString *const MTLCommandBufferErrorDomain = @"MTLCommandBufferErrorDomain", *const MTLLibraryErrorDomain = @"MTLLibraryErrorDomain";
static double seconds(uint64_t ticks) { return (double)ticks / 13e6; }

/* ---- what everything has ---- */

@interface _MTLObjectWithLabel () {
    NSString *label;
    pthread_mutex_t label_lock;
}
@end
@implementation _MTLObjectWithLabel
- (id)init { return (self = [super init]) ? pthread_mutex_init(&label_lock, NULL), self : nil; }
- (void)dealloc { [label release], pthread_mutex_destroy(&label_lock), [super dealloc]; }
- (NSString *)retainedLabel {
    pthread_mutex_lock(&label_lock);
    NSString *const l = [label retain];
    pthread_mutex_unlock(&label_lock);
    return l;
}
- (NSString *)label { return [[self retainedLabel] autorelease]; }
- (void)setLabel:(NSString *)l {
    NSString *const n = [l copy];
    pthread_mutex_lock(&label_lock);
    NSString *const old = label;
    label = n;
    pthread_mutex_unlock(&label_lock);
    [old release];
}
@end
@implementation _MTLAllocation
- (id)initWithAllocationType:(NSInteger)t { return [super init]; }
@end
@implementation _MTLResource
- (NSInteger)compressionType { return 0; }
- (float)minLOD { return 0; }
- (NSUInteger)bufferOffset { return 0; }
- (NSInteger)sparseBufferTier { return 0; }
- (NSInteger)sparseTextureTier { return 0; }
@end
@interface _MTLHeap () {
    NSInteger type;
    NSUInteger options;
}
@end
@implementation _MTLHeap
- (id)initWithType:(NSInteger)t options:(NSUInteger)o { return (self = [super init]) ? type = t, options = o, self : nil; }
- (NSInteger)type { return type; }
- (NSUInteger)resourceOptions { return options; }
- (NSUInteger)storageMode { return ASTRO_STORAGE_MODE(options); }
- (NSUInteger)cpuCacheMode { return ASTRO_CACHE_MODE(options); }
- (NSUInteger)hazardTrackingMode { return ASTRO_TRACKING(options); }
@end
@implementation _MTLFence
@end
@implementation _MTLRenderPipelineState
@end
@implementation _MTLComputePipelineState
@end
/* These two stand on NSObject and have a label that can't be set. Their gpuResourceID ends the program in macOS: a driver has its own. Here nobody has one then */
@interface _MTLSamplerState () {
    id dev;
    NSString *label;
}
@end
@implementation _MTLSamplerState
- (id)initWithDevice:(id)d samplerDescriptor:(id)e { return (self = [super init]) ? dev = [d retain], label = [[e label] copy], self : nil; }
- (void)dealloc { [dev release], [label release], [super dealloc]; }
- (id)device { return dev; }
- (NSString *)label { return label; }
- (NSUInteger)pixelFormat { return 0; }
@end
@interface _MTLDepthStencilState () {
    id dev;
    NSString *label;
}
@end
@implementation _MTLDepthStencilState
- (id)initWithDevice:(id)d depthStencilDescriptor:(id)e { return (self = [super init]) ? dev = [d retain], label = [[e label] copy], self : nil; }
- (void)dealloc { [dev release], [label release], [super dealloc]; }
- (id)device { return dev; }
- (NSString *)label { return label; }
@end
@interface MTLArchitecture : NSObject
@end
@implementation MTLArchitecture
- (id)initWithCPUType:(int)t cpuSubtype:(int)s { return [super init]; }
- (NSString *)name { return nil; }
@end

/* ---- the device ---- */

@interface NSObject (Descriptors)
- (NSUInteger)errorOptions;
- (void)present;
@end
@interface _MTLDevice (Asked) /* what the base class asks the device that stands on it */
- (BOOL)supportsSampleCount:(NSUInteger)n;
@end
@interface NSObject (DeviceMakers)
- (id)newCommandQueueWithDescriptor:(id)d;
- (void)setMaxCommandBufferCount:(NSUInteger)n;
- (id)newSharedEvent;
- (id)initWithOptions:(NSUInteger)o;
- (id)allocResidencySet;
- (id)initWithDevice:(id)d descriptor:(id)e;
@end
@implementation _MTLDevice
- (id)initWithAcceleratorPort:(uint32_t)port { return [self init]; }
- (NSString *)name { return nil; }
- (id)newCommandQueue { return [self newCommandQueueWithDescriptor:[[objc_getClass("MTLCommandQueueDescriptor") new] autorelease]]; }
- (id)newCommandQueueWithMaxCommandBufferCount:(NSUInteger)n {
    id d = [[objc_getClass("MTLCommandQueueDescriptor") new] autorelease];
    [d setMaxCommandBufferCount:n];
    return [self newCommandQueueWithDescriptor:d];
}
- (id)newCommandQueueWithDescriptor:(id)d { return nil; }
- (id)newSharedEvent { return [[objc_getClass("_MTLSharedEvent") alloc] initWithOptions:0]; }
- (id)newEvent { return [self newSharedEvent]; }
- (BOOL)supportsTextureSampleCount:(NSUInteger)n { return [self supportsSampleCount:n]; }
- (id)newLibraryWithSource:(id)source options:(id)o error:(NSError **)e { /* macOS's compiler, which isn't here */
    if (e) *e = [NSError errorWithDomain:@"MTLLibraryErrorDomain" code:3 userInfo:@{@"NSLocalizedDescription": @"there is no Metal compiler here"}];
    return nil;
}
- (id)compiler { return nil; }
- (id)allocResidencySet { return nil; } /* the driver's own class */
- (id)newResidencySetWithDescriptor:(id)d error:(NSError **)e {
    if (e) *e = nil;
    return [[self allocResidencySet] initWithDevice:self descriptor:d];
}
@end

/* ---- queue and command buffer ---- */

enum { NOT_ENQUEUED, ENQUEUED, COMMITTED, SCHEDULED, COMPLETED, FAILED };
typedef void (^handler)(id);

@interface _MTLCommandBuffer () {
@public
    _MTLCommandQueue *queue;
    id encoder; /* not retained */
    pthread_mutex_t m;
    pthread_cond_t c;
    NSUInteger status;
    NSError *error;
    struct handlers { handler *b; unsigned count; } on_scheduled, on_completed;
    bool retains, committed, scheduled, completed /* seen by who waits */, place, schedule_said, complete_said;
    uint64_t kernel[2], gpu[2];
    NSMutableArray *kept;
    NSUInteger error_options;
}
@end
@interface _MTLCommandBuffer (Inside)
- (id)device; /* the driver's: this class has none */
- (void)didCompleteWithStartTime:(uint64_t)from endTime:(uint64_t)to error:(NSError *)e;
@end
@interface _MTLCommandQueue () {
@public
    id dev;
    NSUInteger most;
    dispatch_semaphore_t places;
    dispatch_queue_t sending, completing;
    pthread_mutex_t m;
    NSMutableArray *pending, *submitted;
}
@end
@interface _MTLCommandQueue (Inside)
- (void)_submitAvailableCommandBuffers;
- (id)commandBuffer;
- (id)commandBufferWithUnretainedReferences;
- (NSUInteger)maxCommandBufferCount;
- (BOOL)commitSynchronously;
- (id)initWithDevice:(id)d maxCommandBufferCount:(NSUInteger)n;
@end

@implementation _MTLCommandQueue
- (id)initWithDevice:(id)d { return [self initWithDevice:d descriptor:[[objc_getClass("MTLCommandQueueDescriptor") new] autorelease]]; }
- (id)initWithDevice:(id)d maxCommandBufferCount:(NSUInteger)n {
    id e = [[objc_getClass("MTLCommandQueueDescriptor") new] autorelease];
    [e setMaxCommandBufferCount:n];
    return [self initWithDevice:d descriptor:e];
}
- (id)initWithDevice:(id)d descriptor:(id)e {
    if (!(self = [super init])) return nil;
    dev = [d retain], most = e ? [e maxCommandBufferCount] : 64;
    if (!most) { fake_wrong("a queue with room for no command buffer"); most = 1; }
    places = dispatch_semaphore_create((long)most);
    sending = dispatch_queue_create("metal: sends", DISPATCH_QUEUE_SERIAL), completing = dispatch_queue_create("metal: completes", DISPATCH_QUEUE_SERIAL);
    pthread_mutex_init(&m, NULL);
    pending = [NSMutableArray new], submitted = [NSMutableArray new];
    return self;
}
- (void)dealloc {
    if ([pending count] || [submitted count]) fake_wrong("a queue goes with %lu command buffers pending and %lu submitted", [pending count], [submitted count]);
    [pending release], [submitted release], dispatch_release(places), dispatch_release(sending), dispatch_release(completing), pthread_mutex_destroy(&m), [dev release];
    [super dealloc];
}
- (NSUInteger)maxCommandBufferCount { return most; }
- (dispatch_queue_t)completionQueue { return NULL; } /* only if the program's descriptor had one */
- (dispatch_queue_t)commitQueue { return NULL; }
- (BOOL)commitSynchronously { return NO; }
- (BOOL)disableCrossQueueHazardTracking { return NO; }
- (NSUInteger)qosLevel { return 0; }
- (id)commandBufferWithDescriptor:(id)d {
    _MTLCommandBuffer *const b = [d retainedReferences] ? [self commandBuffer] : [self commandBufferWithUnretainedReferences];
    if (b) b->error_options = (NSUInteger)[d errorOptions];
    return b;
}
- (void)enqueueCommandBuffer:(_MTLCommandBuffer *)b {
    pthread_mutex_lock(&m);
    if ([pending containsObject:b]) fake_wrong("a command buffer is enqueued twice"); else [pending addObject:b];
    pthread_mutex_unlock(&m);
}
- (void)commitCommandBuffer:(_MTLCommandBuffer *)b wake:(BOOL)w {
    if (!w) return;
    [self retain];
    dispatch_async(sending, ^{ [self _submitAvailableCommandBuffers], [self release]; });
}
/* Those at the head that are committed, in the order of enqueue. Only on 'sending' */
- (void)_submitAvailableCommandBuffers {
    for (;;) {
        enum { MOST = 32 };
        id b[MOST];
        NSUInteger n = 0;
        pthread_mutex_lock(&m);
        while (n < MOST && n < [pending count]) {
            _MTLCommandBuffer *const x = [pending objectAtIndex:n];
            pthread_mutex_lock(&x->m);
            const bool ready = x->committed;
            pthread_mutex_unlock(&x->m);
            if (!ready) break;
            b[n++] = [x retain];
        }
        for (NSUInteger i = 0; i < n; i++) [submitted addObject:b[i]];
        for (NSUInteger i = 0; i < n; i++) [pending removeObjectAtIndex:0];
        pthread_mutex_unlock(&m);
        if (!n) return;
        [self submitCommandBuffers:b count:n];
        for (NSUInteger i = 0; i < n; i++) [b[i] release];
    }
}
- (void)submitCommandBuffers:(id *)b count:(NSUInteger)n {}
- (void)submitCommandBuffer:(id)b { [self submitCommandBuffers:&b count:1]; }
- (void)commandBufferDidComplete:(_MTLCommandBuffer *)b startTime:(uint64_t)from completionTime:(uint64_t)to error:(NSError *)e {
    [b retain];
    pthread_mutex_lock(&m);
    const NSUInteger at = [submitted indexOfObject:b];
    if (at >= [submitted count]) fake_wrong("a command buffer completes that isn't submitted, or that has completed already");
    else {
        if (at) fake_wrong("a command buffer completes before %lu earlier ones of its queue", at);
        [submitted removeObjectAtIndex:at];
    }
    pthread_mutex_unlock(&m);
    [b didCompleteWithStartTime:from endTime:to error:e];
    [b release];
}
- (void)finish { dispatch_sync(sending, ^{}); }
@end

@implementation _MTLCommandBuffer
- (id)initWithQueue:(id)q retainedReferences:(BOOL)r {
    if (!(self = [super init])) return nil;
    queue = [q retain], retains = r;
    pthread_mutex_init(&m, NULL), pthread_cond_init(&c, NULL);
    dispatch_semaphore_wait(queue->places, DISPATCH_TIME_FOREVER), place = true;
    return self;
}
static void give_place(_MTLCommandBuffer *b) {
    if (b->place) b->place = false, dispatch_semaphore_signal(b->queue->places);
}
static void drop_handlers(struct handlers *h) {
    for (unsigned i = 0; i < h->count; i++) _Block_release((const void *)h->b[i]);
    free(h->b), *h = (struct handlers){0};
}
- (void)dealloc {
    if (encoder) fake_wrong("a command buffer goes while an encoder is open");
    if (committed && !complete_said) fake_wrong("a command buffer goes that is committed and has not completed");
    drop_handlers(&on_scheduled), drop_handlers(&on_completed);
    give_place(self);
    pthread_mutex_destroy(&m), pthread_cond_destroy(&c);
    [kept release], [error release], [queue release];
    [super dealloc];
}
- (id)commandQueue { return queue; }
- (BOOL)retainedReferences { return retains; }
- (NSUInteger)errorOptions { return error_options; }
- (void)setErrorOptions:(NSUInteger)o { error_options = o; }
- (void)_addRetainedObject:(id)o {
    if (!kept) kept = [NSMutableArray new];
    [kept addObject:o];
}
- (void)setCurrentCommandEncoder:(id)e {
    if (e && encoder) fake_wrong("an encoder begins while another one of this command buffer is open");
    if (e && committed) fake_wrong("an encoder begins in a command buffer that is committed");
    encoder = e;
}
- (NSUInteger)status {
    pthread_mutex_lock(&m);
    const NSUInteger s = status;
    pthread_mutex_unlock(&m);
    return s;
}
- (NSError *)error {
    pthread_mutex_lock(&m);
    NSError *const e = [error retain];
    pthread_mutex_unlock(&m);
    return [e autorelease];
}
- (BOOL)isCommitted { return [self status] >= COMMITTED; }

- (void)enqueue {
    pthread_mutex_lock(&m);
    const bool first = status == NOT_ENQUEUED;
    if (first) status = ENQUEUED;
    pthread_mutex_unlock(&m);
    if (first) [self device], [queue enqueueCommandBuffer:self]; /* asks for it here, in commit and at the end, so a driver's class has to have it */
}
- (void)commit {
    if (encoder) fake_wrong("a command buffer is committed while an encoder is open");
    [self enqueue];
    pthread_mutex_lock(&m);
    const bool again = committed;
    committed = true;
    if (!again) status = COMMITTED;
    pthread_mutex_unlock(&m);
    if (again) { fake_wrong("a command buffer is committed twice"); return; }
    [self device];
    [queue commitCommandBuffer:self wake:YES];
}
static void add_handler(_MTLCommandBuffer *self, struct handlers *h, handler b, const char *what) {
    pthread_mutex_lock(&self->m);
    if (self->committed) fake_wrong("a %s handler is added after commit", what);
    h->b = realloc(h->b, (h->count + 1) * sizeof(*h->b));
    h->b[h->count++] = (handler)_Block_copy((const void *)b);
    pthread_mutex_unlock(&self->m);
}
- (void)addScheduledHandler:(handler)b { add_handler(self, &on_scheduled, b, "scheduled"); }
- (void)addCompletedHandler:(handler)b { add_handler(self, &on_completed, b, "completed"); }
static void run_handlers(_MTLCommandBuffer *self, struct handlers *h) {
    pthread_mutex_lock(&self->m);
    struct handlers all = *h;
    *h = (struct handlers){0};
    pthread_mutex_unlock(&self->m);
    for (unsigned i = 0; i < all.count; i++) all.b[i](self);
    drop_handlers(&all);
}
- (void)didScheduleWithStartTime:(uint64_t)from endTime:(uint64_t)to error:(NSError *)e {
    pthread_mutex_lock(&m);
    if (!committed) fake_wrong("a command buffer is scheduled that is not committed");
    if (schedule_said) fake_wrong("a command buffer is scheduled twice");
    if (complete_said) fake_wrong("a command buffer is scheduled after it has completed");
    schedule_said = true;
    if (status < SCHEDULED) status = SCHEDULED;
    kernel[0] = from, kernel[1] = to;
    if (e && !error) error = [e retain];
    if (e) status = FAILED;
    pthread_mutex_unlock(&m);
    run_handlers(self, &on_scheduled);
    pthread_mutex_lock(&m);
    scheduled = true, pthread_cond_broadcast(&c);
    pthread_mutex_unlock(&m);
}
- (void)didCompleteWithStartTime:(uint64_t)from endTime:(uint64_t)to error:(NSError *)e {
    pthread_mutex_lock(&m);
    const bool again = complete_said;
    if (again) fake_wrong("a command buffer completes twice");
    else if (!schedule_said) fake_wrong("a command buffer completes that was not scheduled");
    complete_said = true;
    if (e && !error) error = [e retain];
    status = error ? FAILED : COMPLETED, gpu[0] = from, gpu[1] = to;
    pthread_mutex_unlock(&m);
    if (again) return;
    [self device];
    run_handlers(self, &on_completed);
    give_place(self);
    pthread_mutex_lock(&m);
    completed = true, pthread_cond_broadcast(&c);
    pthread_mutex_unlock(&m);
}
static void wait_for(_MTLCommandBuffer *b, const bool *what, const char *name) {
    pthread_mutex_lock(&b->m);
    if (!b->committed) fake_wrong("somebody waits until a command buffer is %s that is not committed", name);
    else while (!*what) pthread_cond_wait(&b->c, &b->m);
    pthread_mutex_unlock(&b->m);
}
- (void)waitUntilScheduled { wait_for(self, &scheduled, "scheduled"); }
- (void)waitUntilCompleted { wait_for(self, &completed, "completed"); }
- (CFTimeInterval)kernelStartTime { return seconds(kernel[0]); }
- (CFTimeInterval)kernelEndTime { return seconds(kernel[1]); }
- (CFTimeInterval)GPUStartTime { return seconds(gpu[0]); }
- (CFTimeInterval)GPUEndTime { return seconds(gpu[1]); }
- (void)presentDrawable:(id)d { [self addScheduledHandler:^(id b) { [d present]; }]; }
- (void)pushDebugGroup:(NSString *)s {}
- (void)popDebugGroup {}
- (NSArray *)logs { return nil; }
@end

/* ---- encoders ---- */

@interface _MTLCommandEncoder () {
    _MTLCommandBuffer *buffer;
    bool ended, inside;
}
@end
@implementation _MTLCommandEncoder
- (id)initWithCommandBuffer:(id)b {
    if (!(self = [super init])) return nil;
    buffer = [b retain];
    inside = [buffer->encoder isKindOfClass:[_MTLParallelRenderCommandEncoder class]]; /* one of several: theirs is the one that counts */
    if (!inside) [buffer setCurrentCommandEncoder:self];
    return self;
}
- (id)commandBuffer { return buffer; }
- (id)device { return [buffer device]; }
- (void)endEncoding {
    if (ended) fake_wrong("endEncoding of a %s twice", object_getClassName(self)); else if (!inside) [buffer setCurrentCommandEncoder:nil];
    ended = true;
}
- (void)dealloc {
    if (!ended) fake_wrong("a %s goes without endEncoding, or its endEncoding doesn't call super's", object_getClassName(self));
    if (!ended && !inside) [buffer setCurrentCommandEncoder:nil];
    [buffer release];
    [super dealloc];
}
- (void)insertDebugSignpost:(NSString *)s {}
- (void)pushDebugGroup:(NSString *)s {}
- (void)popDebugGroup {}
- (void)useResidencySet:(id)s {}
- (void)useResidencySets:(const id *)s count:(NSUInteger)n {}
@end

@interface NSObject (Parallel)
- (id)_renderCommandEncoderCommon;
- (void)setOwnedByParallelEncoder:(BOOL)y;
@end
@interface _MTLParallelRenderCommandEncoder () {
    _MTLCommandBuffer *buffer;
    bool ended;
}
@end
@implementation _MTLParallelRenderCommandEncoder
- (id)initWithCommandBuffer:(id)b renderPassDescriptor:(id)d {
    if (!(self = [super init])) return nil;
    buffer = [b retain], [buffer setCurrentCommandEncoder:self];
    return self;
}
- (id)commandBuffer { return buffer; }
- (id)device { return [buffer device]; }
- (void)endEncoding {
    if (ended) fake_wrong("endEncoding of a %s twice", object_getClassName(self)); else [buffer setCurrentCommandEncoder:nil];
    ended = true;
}
- (void)dealloc {
    if (!ended) fake_wrong("a %s goes without endEncoding, or its endEncoding doesn't call super's", object_getClassName(self)), [buffer setCurrentCommandEncoder:nil];
    [buffer release];
    [super dealloc];
}
- (void)insertDebugSignpost:(NSString *)s {}
- (void)pushDebugGroup:(NSString *)s {}
- (void)popDebugGroup {}
@end
