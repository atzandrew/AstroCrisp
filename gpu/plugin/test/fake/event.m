/* SPDX-License-Identifier: MIT */
/* Metal's shared event, as far as a program and the plug-in see it. In macOS it is an object of the kernel's with a port; here the port is a number, and the
 * event itself is in what stands in for the kernel (gpu/native/test/fake_g57.h). */
#include <stdatomic.h>
#include <stdlib.h>

#include "dispatch.h"
#include "fake.h"
#include "fake_g57.h"

#pragma clang diagnostic ignored "-Wincomplete-implementation"
typedef void (^listener_block)(id, uint64_t);
struct event { atomic_uint users; uint32_t port; };
static struct event *take(struct event *e) { return atomic_fetch_add(&e->users, 1), e; }
static void give(struct event *e) {
    if (atomic_fetch_sub(&e->users, 1) != 1) return;
    fake_event_free(e->port), free(e);
}

/* ---- for programs ---- */

@interface MTLSharedEventListener : NSObject {
    dispatch_queue_t queue;
}
@end
@implementation MTLSharedEventListener
- (id)initWithDispatchQueue:(dispatch_queue_t)q { return (self = [super init]) ? dispatch_retain(q), queue = q, self : nil; }
- (id)init {
    dispatch_queue_t q = dispatch_queue_create("a listener's", DISPATCH_QUEUE_SERIAL);
    self = [self initWithDispatchQueue:q];
    return dispatch_release(q), self;
}
- (void)dealloc { dispatch_release(queue), [super dealloc]; }
- (dispatch_queue_t)dispatchQueue { return queue; }
@end
@interface MTLSharedEventHandle : NSObject {
@public
    struct event *e;
}
@end
@implementation MTLSharedEventHandle
- (void)dealloc { give(e), [super dealloc]; }
@end

@interface _MTLSharedEvent () {
    struct event *e;
    NSString *label;
}
@end
struct told { dispatch_queue_t queue; listener_block block; id event; uint64_t value; };
static void tell(void *x) {
    struct told *const t = x;
    t->block(t->event, t->value), _Block_release((const void *)t->block), [t->event release], dispatch_release(t->queue), free(t);
}
static void reached(void *x, uint64_t value) {
    struct told *const t = x; /* told is what was asked for, not what there is */
    dispatch_async_f(t->queue, t, tell);
}
@implementation _MTLSharedEvent
- (id)init { return (self = [super init]) ? e = malloc(sizeof(*e)), atomic_init(&e->users, 1), e->port = fake_event_new(), self : nil; }
- (id)initWithOptions:(NSUInteger)o { return [self init]; }
- (id)initWithSharedEventHandle:(MTLSharedEventHandle *)h { return (self = [super init]) ? e = take(h->e), self : nil; }
- (id)newSharedEventHandle {
    MTLSharedEventHandle *const h = [MTLSharedEventHandle new];
    return h->e = take(e), h;
}
- (void)dealloc {
    if (e) give(e);
    [label release], [super dealloc];
}
- (uint32_t)eventPort { return e->port; }
- (uint64_t)signaledValue { return fake_event_value(e->port); }
- (void)setSignaledValue:(uint64_t)v { fake_event_signal(e->port, v); }
- (NSString *)label { return label; }
- (void)setLabel:(NSString *)l { NSString *const n = [l copy]; [label release], label = n; }
- (id)device { return nil; }
- (BOOL)waitUntilSignaledValue:(uint64_t)v timeoutMS:(uint64_t)ms { return fake_event_wait(e->port, v, ms * 1000); }
- (void)notifyListener:(MTLSharedEventListener *)l atValue:(uint64_t)v block:(listener_block)b {
    struct told *const t = malloc(sizeof(*t));
    *t = (struct told){[l dispatchQueue], (listener_block)_Block_copy((const void *)b), [self retain], v};
    dispatch_retain(t->queue);
    fake_event_listen(e->port, v, reached, t);
}
@end
