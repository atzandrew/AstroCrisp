/* SPDX-License-Identifier: MIT */
/* The command queue. Order, places for command buffers and the thread that sends are the base class's; it calls submitCommandBuffers:count: in the order of enqueue. */
#include <stdlib.h>

#include "objects.h"

/* ---- residency sets ---- */

void astro_sets_change(struct astro_sets *s, const id *set, NSUInteger count, bool add) {
    for (NSUInteger i = 0; i < count; i++) {
        id gone = nil;
        if (!set[i]) continue;
        pthread_mutex_lock(&s->lock);
        uint32_t k = 0;
        while (k < s->count && s->set[k] != set[i]) k++;
        if (add && k == s->count) {
            if (s->count == s->room) {
                id *const more = realloc(s->set, (s->room * 2 + 4) * sizeof(*more));
                if (more) s->set = more, s->room = s->room * 2 + 4;
            }
            if (s->count < s->room) s->set[s->count++] = [set[i] retain];
        } else if (!add && k < s->count) {
            gone = s->set[k], s->set[k] = s->set[--s->count];
        }
        pthread_mutex_unlock(&s->lock);
        [gone release];
    }
}
void astro_sets_use(struct astro_sets *s, struct g57m_commands *c) {
    pthread_mutex_lock(&s->lock);
    const uint32_t count = s->count;
    id *const set = count ? malloc(count * sizeof(*set)) : NULL;
    for (uint32_t i = 0; set && i < count; i++) set[i] = [s->set[i] retain];
    pthread_mutex_unlock(&s->lock);
    if (count && !set) g57m_commands_fail(c, G57M_NO_MEMORY, "no memory for residency sets");
    for (uint32_t i = 0; set && i < count; i++) {
        struct g57m_list *const list = [set[i] astroList];
        g57m_add_residency(c, list);
        g57m_drop(list);
        [set[i] release];
    }
    free(set);
}
void astro_sets_free(struct astro_sets *s) {
    for (uint32_t i = 0; i < s->count; i++) [s->set[i] release];
    free(s->set);
    pthread_mutex_destroy(&s->lock);
}

/* ---- the queue ---- */

static const struct g57m_queue_calls calls = {astro_commands_scheduled, astro_commands_ended};

@implementation AstroG57Queue
- (id)initWithDevice:(id)d descriptor:(id)e {
    if (!(self = [super initWithDevice:d descriptor:e])) return nil;
    pthread_mutex_init(&sets.lock, NULL);
    owner = d, priority = 1, background = 2;
    completion = dispatch_queue_create("AstroG57 completion", dispatch_queue_attr_make_with_qos_class(NULL, QOS_CLASS_USER_INTERACTIVE, 0));
    if (completion && [self completionQueue]) [self setCompletionQueue:[self completionQueue]];
    queue = g57m_queue_make(astro_device(d), &calls, self, [self disableCrossQueueHazardTracking]);
    if (queue && completion) return self;
    [self release];
    return nil;
}
- (void)dealloc {
    g57m_drop(queue);
    if (completion) dispatch_release(completion);
    if (owner) astro_sets_free(&sets);
    [super dealloc]; /* lets go of the device, so this comes last */
}
- (id)device { return owner; }

- (id)commandBuffer { return [[[AstroG57CommandBuffer alloc] initWithQueue:self retainedReferences:YES] autorelease]; }
- (id)commandBufferWithUnretainedReferences { return [[[AstroG57CommandBuffer alloc] initWithQueue:self retainedReferences:NO] autorelease]; }

- (void)submitCommandBuffers:(id *)b count:(NSUInteger)n {
    enum { MOST = 32 };
    [self retain]; /* the last command buffer may be over, and let go of us, before we are out of here */
    for (NSUInteger at = 0; at < n; at += MOST) {
        struct g57m_commands *c[MOST];
        const uint32_t count = n - at < MOST ? (uint32_t)(n - at) : MOST;
        for (uint32_t i = 0; i < count; i++) {
            AstroG57CommandBuffer *const x = [b[at + i] retain]; /* until it has completed */
            [x astroSeal];
            c[i] = x->commands;
        }
        g57m_submit(queue, c, count);
    }
    [self release];
}
/* Ours stays in between: so the order holds while the program changes its queue, and if that one runs several blocks at a time */
- (void)setCompletionQueue:(dispatch_queue_t)q {
    if (q) dispatch_set_target_queue(completion, q);
}

/* Metal's numbers: 0 high, 1 normal, 2 low, 3 background. What counts is the value when the first work comes: our kernel's queue keeps its level. The second one
 * is for programs that macOS has put into the background, which our driver doesn't know of */
static BOOL set(AstroG57Queue *q, NSUInteger p) {
    if (p > 5) return NO;
    if (!g57m_queue_priority(q->queue, p == 0 ? G57_HIGHEST_PRIORITY : p == 2 || p == 3 ? G57_BACKGROUND : G57_NORMAL)) return NO;
    return q->priority = p, YES;
}
- (BOOL)setGPUPriority:(NSUInteger)p { return set(self, p); }
- (BOOL)setGPUPriority:(NSUInteger)p offset:(unsigned short)o { return set(self, p); }
- (NSUInteger)getGPUPriority { return priority; }
- (BOOL)setBackgroundGPUPriority:(NSUInteger)p { return p > 5 ? NO : (background = p, YES); }
- (BOOL)setBackgroundGPUPriority:(NSUInteger)p offset:(unsigned short)o { return [self setBackgroundGPUPriority:p]; }
- (NSUInteger)getBackgroundGPUPriority { return background; }

- (void)addResidencySet:(id)s { astro_sets_change(&sets, &s, 1, true); }
- (void)addResidencySets:(const id *)s count:(NSUInteger)n { astro_sets_change(&sets, s, n, true); }
- (void)removeResidencySet:(id)s { astro_sets_change(&sets, &s, 1, false); }
- (void)removeResidencySets:(const id *)s count:(NSUInteger)n { astro_sets_change(&sets, s, n, false); }
- (void)addInternalResidencySet:(id)s { [self addResidencySet:s]; }
- (void)addInternalResidencySets:(const id *)s count:(NSUInteger)n { [self addResidencySets:s count:n]; }
- (void)removeInternalResidencySet:(id)s { [self removeResidencySet:s]; }
- (void)removeInternalResidencySets:(const id *)s count:(NSUInteger)n { [self removeResidencySets:s count:n]; }
@end

@implementation AstroG57Device (Commands)
- (id)newCommandQueueWithDescriptor:(id)e { return [[AstroG57Queue alloc] initWithDevice:self descriptor:e]; }
- (id)newFence { return [[AstroG57Fence alloc] initWithDevice:self]; }
@end
