/* SPDX-License-Identifier: MIT */
/* Fences, and what we know of an event. Events are Metal's own objects, which are IOSurface's shared events: making them, their value, listeners and handing them
 * to other programs need nothing from us. The kernel driver waits for them and signals them by their port. */
#include "objects.h"

@implementation AstroG57Fence
- (id)initWithDevice:(id)d {
    if (!(self = [super init])) return nil;
    owner = [d retain], fence = g57m_fence_make();
    if (fence) return self;
    [self release];
    return nil;
}
- (void)dealloc {
    g57m_drop(fence);
    [owner release];
    [super dealloc];
}
- (id)device { return owner; }
- (struct g57m_fence *)astroFence { return fence; }
@end

/* Hangs on the event, so the kernel's handle is made once and goes with it. Keeps the device: the handle is of its connection */
@interface AstroG57EventHandle : NSObject {
@public
    AstroG57Device *owner;
    struct g57m_event *event;
}
@end
@implementation AstroG57EventHandle
- (void)dealloc {
    g57m_drop(event);
    [owner release];
    [super dealloc];
}
@end

static const char key;
struct g57m_event *astro_event(id e, struct g57m_device *d) {
    AstroG57EventHandle *h = objc_getAssociatedObject(e, &key);
    if (h && h->event->device == d) return g57m_keep(h->event);
    struct g57m_event *const event = [e respondsToSelector:@selector(eventPort)] ? g57m_event_make(d, [e eventPort]) : NULL;
    if (!event) return NULL;
    /* Two threads may do this at once. Then there are two handles for a while, and both are right */
    h = [AstroG57EventHandle new];
    h->owner = [(id)d->object retain], h->event = g57m_keep(event);
    objc_setAssociatedObject(e, &key, h, ASTRO_ASSOCIATION_RETAIN);
    [h release];
    return event;
}
