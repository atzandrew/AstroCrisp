/* SPDX-License-Identifier: MIT */
/* The queue, for the other Objective-C files of this folder. */
#pragma once
#include "../g57m_objc.h"
#include "../spi/commands.h"
#include "commands.h"

/* Residency sets, each with a reference. The lock guards the list alone: nothing is called with it held but retain */
struct astro_sets { pthread_mutex_t lock; id *set; uint32_t count, room; };
void astro_sets_change(struct astro_sets *s, const id *set, NSUInteger count, bool add);
void astro_sets_use(struct astro_sets *s, struct g57m_commands *c); /* as they are at their last commit */
void astro_sets_free(struct astro_sets *s);

@interface AstroG57Queue : _MTLCommandQueue {
@public
    AstroG57Device *owner;           /* the base class keeps it */
    struct g57m_queue *queue;
    struct astro_sets sets;
    dispatch_queue_t completion;     /* handlers run there, one command buffer after the other */
    NSUInteger priority, background; /* as Metal numbers them */
}
@end

@interface AstroG57Fence : _MTLFence {
    AstroG57Device *owner;
    struct g57m_fence *fence;
}
- (id)initWithDevice:(id)d;
@end
/* With a reference for the caller. NULL: not an event that the kernel can find */
struct g57m_event *astro_event(id e, struct g57m_device *d);

@interface AstroG57CommandBuffer ()
/* From commit, and before sending if it came by another way: what the residency sets hold now */
- (void)astroSeal;
@end
void astro_commands_scheduled(struct g57m_commands *c);
void astro_commands_ended(struct g57m_commands *c);
NSError *astro_end_error(const struct g57m_end *e); /* nil: it went well */
