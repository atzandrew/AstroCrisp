/* SPDX-License-Identifier: MIT */
/* The command buffer. Its state, its handlers and who waits for it are the base class's; it has to hear exactly once that it is scheduled and that it has
 * completed. Both are said on the queue's completion queue, in this order, and never on the thread that waits for the GPU. */
#include <stdlib.h>

#include "objects.h"

struct signal { id event; uint64_t value; bool signal; };

@interface AstroG57CommandBuffer () {
    struct astro_sets sets;
    struct signal *signals; /* events in both directions, kept as the references say */
    uint32_t signal_count, signal_room;
    bool sealed;
    NSUInteger protection;
    uint64_t sent;          /* when we gave it to the kernel */
}
@end

@implementation AstroG57CommandBuffer
- (id)initWithQueue:(id)q retainedReferences:(BOOL)r {
    if (!(self = [super initWithQueue:q retainedReferences:r])) return nil;
    pthread_mutex_init(&sets.lock, NULL);
    if ((commands = g57m_commands_make(((AstroG57Queue *)q)->queue, r))) {
        commands->user = self;
        return self;
    }
    [self release];
    return nil;
}
static void forget(AstroG57CommandBuffer *b) {
    for (uint32_t i = 0; [b retainedReferences] && i < b->signal_count; i++) [b->signals[i].event release];
    free(b->signals), b->signals = NULL, b->signal_count = b->signal_room = 0;
}
- (void)dealloc {
    forget(self);
    g57m_drop(commands);
    astro_sets_free(&sets);
    [super dealloc];
}
- (id)device { return [[self commandQueue] device]; }
- (struct g57m_commands *)astroCommands { return commands; }

/* ---- events ---- */

static void event(AstroG57CommandBuffer *b, id e, uint64_t value, bool signal) {
    struct g57m_event *const mine = e ? astro_event(e, g57m_commands_device(b->commands)) : NULL;
    if (!mine) {
        g57m_commands_fail(b->commands, G57M_INVALID, "an event that the driver doesn't know");
        return;
    }
    if (b->signal_count == b->signal_room) {
        struct signal *const more = realloc(b->signals, (b->signal_room * 2 + 4) * sizeof(*more));
        if (more) b->signals = more, b->signal_room = b->signal_room * 2 + 4;
    }
    if (b->signal_count < b->signal_room) {
        b->signals[b->signal_count++] = (struct signal){[b retainedReferences] ? [e retain] : e, value, signal};
        g57m_add_event(b->commands, mine, value, signal);
    } else {
        g57m_commands_fail(b->commands, G57M_NO_MEMORY, "no memory to encode");
    }
    g57m_drop(mine);
}
- (void)encodeWaitForEvent:(id)e value:(uint64_t)v { event(self, e, v, false); }
- (void)encodeSignalEvent:(id)e value:(uint64_t)v { event(self, e, v, true); }
/* The driver has no end for a wait but its value */
- (void)encodeWaitForEvent:(id)e value:(uint64_t)v timeout:(uint32_t)t {
    event(self, e, v, false);
    g57m_commands_fail(commands, G57M_UNSUPPORTED, "a wait for an event with a time limit isn't offered");
}

/* ---- residency, protection ---- */

- (void)useResidencySet:(id)s { astro_sets_change(&sets, &s, 1, true); }
- (void)useResidencySets:(const id *)s count:(NSUInteger)n { astro_sets_change(&sets, s, n, true); }
- (void)useInternalResidencySet:(id)s { [self useResidencySet:s]; }
- (void)useInternalResidencySets:(const id *)s count:(NSUInteger)n { [self useResidencySets:s count:n]; }
- (NSUInteger)protectionOptions { return protection; }
- (void)setProtectionOptions:(NSUInteger)o {
    protection = o;
    if (o) g57m_commands_fail(commands, G57M_UNSUPPORTED, "protected memory isn't offered");
}
/* Memory that a program may take back stands in the kernel's hands alone: nothing to note */
- (void)addPurgedResource:(id)r {}
- (void)addPurgedHeap:(id)h {}

/* ---- the way through ---- */

- (void)astroSeal {
    if (sealed) return;
    sealed = true;
    astro_sets_use(&((AstroG57Queue *)[self commandQueue])->sets, commands);
    astro_sets_use(&sets, commands);
    sent = mach_absolute_time();
}
- (void)commit {
    [self astroSeal];
    [super commit];
}

static uint64_t ticks(uint64_t us) {
    struct mach_timebase_info t;
    mach_timebase_info(&t);
    return (uint64_t)((__uint128_t)us * 1000 * t.denom / t.numer);
}
static void say_scheduled(void *context) {
    AstroG57CommandBuffer *const b = context;
    [b didScheduleWithStartTime:b->sent endTime:mach_absolute_time() error:nil];
}
static void say_completed(void *context) {
    AstroG57CommandBuffer *const b = context;
    const struct g57m_end end = b->commands->end;
    /* The kernel signals also what failed, but not when it is gone. Who waits for the value must not wait for ever */
    for (uint32_t i = 0; end.raise && i < b->signal_count; i++)
        if (b->signals[i].signal && [b->signals[i].event signaledValue] < b->signals[i].value) [b->signals[i].event setSignaledValue:b->signals[i].value];
    g57m_commands_empty(b->commands);
    forget(b);
    [(AstroG57Queue *)[b commandQueue] commandBufferDidComplete:b startTime:ticks(end.gpu_start) completionTime:ticks(end.gpu_end) error:astro_end_error(&end)];
    [b release];
}
static void say(struct g57m_commands *c, dispatch_function_t what) {
    dispatch_async_f(((AstroG57Queue *)c->queue->user)->completion, c->user, what);
}
void astro_commands_scheduled(struct g57m_commands *c) { say(c, say_scheduled); }
void astro_commands_ended(struct g57m_commands *c) { say(c, say_completed); }
@end
