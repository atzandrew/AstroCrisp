/* SPDX-License-Identifier: MIT */
/* Heaps, and residency sets */
#include <pthread.h>
#include <stdlib.h>

#include "classes.h"

@implementation AstroG57Heap
static AstroG57Heap *heap_make(id d, struct g57m_heap *h, NSInteger type, NSUInteger o) {
    /* the base tells these; untracked if nobody says otherwise */
    AstroG57Heap *const n = [[AstroG57Heap alloc] initWithType:type options:(o & 0xff) | (h->resource.tracked ? MTLHazardTrackingModeTracked : MTLHazardTrackingModeUntracked) << 8];
    if (!n) return g57m_drop(h), nil;
    return n->device = [d retain], n->heap = h, n->given = o, n;
}
- (void)dealloc { g57m_drop(heap), [device release], [super dealloc]; }
- (struct g57m_resource *)astroResource { return &heap->resource; }
- (id)device { return device; }
- (NSUInteger)unfilteredResourceOptions { return given; }
- (NSUInteger)protectionOptions { return 0; }
- (uint64_t)gpuAddress { return heap->resource.gpu; }
- (NSUInteger)size { return heap->piece.bytes; }
- (NSUInteger)allocatedSize { return heap->piece.bytes; }
- (NSUInteger)currentAllocatedSize { return heap->piece.bytes; }
- (NSUInteger)usedSize { return g57m_heap_used(heap); }
- (NSUInteger)maxAvailableSizeWithAlignment:(NSUInteger)a { return g57m_heap_largest(heap, a); }
- (NSUInteger)setPurgeableState:(NSUInteger)s { return g57m_purge(&heap->resource, NULL, (uint32_t)s); }

/* A resource has its heap's memory, whatever its options say: so they have to say the same */
static bool fits(AstroG57Heap *h, const char *what, NSUInteger options, bool placed, struct g57m_want *w) {
    if (!astro_want(w, options) || w->place != h->heap->piece.place) return astro_refuse(what, "its storage or cache mode is another one than the heap's"), false;
    if (placed != h->heap->placement) return astro_refuse(what, placed ? "only a placement heap takes offsets" : "a placement heap needs an offset"), false;
    return w->heap = h->heap, true;
}
static id buffer(AstroG57Heap *h, NSUInteger n, NSUInteger options, bool placed, NSUInteger offset) {
    struct g57m_want w = {.offset = offset};
    return fits(h, "a buffer in a heap", options, placed, &w) ? astro_buffer(h->device, h, options, g57m_buffer_make(h->heap->resource.device, &w, n)) : nil;
}
static id texture(AstroG57Heap *h, id d, bool placed, NSUInteger offset) {
    struct g57m_want w = {.offset = offset};
    return d && fits(h, "a texture in a heap", [d resourceOptions], placed, &w) ? astro_texture_make(h->device, h, d, &w, 0) : nil;
}
- (id)newBufferWithLength:(NSUInteger)n options:(NSUInteger)o { return buffer(self, n, o, false, 0); }
- (id)newBufferWithLength:(NSUInteger)n options:(NSUInteger)o offset:(NSUInteger)at { return buffer(self, n, o, true, at); }
- (id)newTextureWithDescriptor:(id)d { return texture(self, d, false, 0); }
- (id)newTextureWithDescriptor:(id)d offset:(NSUInteger)at { return texture(self, d, true, at); }
@end

@implementation AstroG57Device (AstroHeaps)
- (id)newHeapWithDescriptor:(id)d {
    enum { AUTOMATIC, PLACEMENT };
    struct g57m_want w = {0};
    if (!d) return nil;
    const NSUInteger o = [d resourceOptions];
    const NSInteger type = [d type];
    if (type != AUTOMATIC && type != PLACEMENT) return astro_refuse("a heap", "the GPU has no sparse textures"), nil;
    if (!astro_want(&w, o) || ![d size]) return astro_refuse("a heap", "there is no such memory"), nil;
    w.tracked = ASTRO_TRACKING(o) == MTLHazardTrackingModeTracked;
    struct g57m_heap *const h = g57m_heap_make(&g57, &w, [d size], type == PLACEMENT);
    return h ? heap_make(self, h, type, o) : nil;
}
- (id)allocResidencySet { return [AstroG57ResidencySet alloc]; } /* Metal initialises it */
@end

/* ---- residency sets ----
 *
 * Memory is always there for the GPU, so a set only says what the CPU's caches have to be cleaned of. What the program adds and removes counts from the next
 * commit on, and each commit makes a new list: a command buffer keeps the one it has met. */
@interface AstroG57ResidencySet () {
    id device;
    pthread_mutex_t lock;
    id *member;       /* retained, in no order */
    uint32_t *place;  /* a hash table of them: their number + 1. Twice as large as 'member' */
    uint32_t count, room;
    struct g57m_list *list;
    uint64_t bytes;   /* at the last commit */
    uint64_t begun, done; /* commits, so that one that looked earlier never takes the place of a later one */
}
@end
@implementation AstroG57ResidencySet
static void list_gone(struct g57m_object *o) {
    struct g57m_list *const l = (struct g57m_list *)o;
    for (uint32_t i = 0; i < l->count; i++) g57m_drop(l->resource[i]);
    free(l);
}
- (id)initWithDevice:(id)d descriptor:(id)e {
    if (!(self = [super init])) return nil;
    device = [d retain], pthread_mutex_init(&lock, NULL), room = 16;
    while (room < [e initialCapacity] && room < 1 << 20) room *= 2;
    member = malloc(room * sizeof(*member)), place = calloc(2 * (size_t)room, sizeof(*place)), list = calloc(1, sizeof(*list));
    if (list) g57m_object_init(&list->object, list_gone);
    if (!member || !place || !list) return [self release], nil;
    if ([e label]) [self setLabel:[e label]];
    return self;
}
- (void)dealloc {
    for (uint32_t i = 0; i < count; i++) [member[i] release];
    g57m_drop(list);
    free(member), free(place), pthread_mutex_destroy(&lock);
    [device release], [super dealloc];
}
- (id)device { return device; }

/* With the lock held, the next four. Where it is in the table, or where it would be */
static uint32_t hash(id o, uint32_t size) { return (uint32_t)((uintptr_t)o * 0x9e3779b97f4a7c15ull >> 40) & (size - 1); }
static uint32_t find(AstroG57ResidencySet *s, id o) {
    uint32_t i = hash(o, 2 * s->room);
    while (s->place[i] && s->member[s->place[i] - 1] != o) i = (i + 1) & (2 * s->room - 1);
    return i;
}
static bool add(AstroG57ResidencySet *s, id o) { /* false: it was there */
    if (s->place[find(s, o)]) return false;
    if (s->count == s->room) {
        id *const m = realloc(s->member, 2 * (size_t)s->room * sizeof(*m));
        uint32_t *const p = calloc(4 * (size_t)s->room, sizeof(*p));
        if (!m || !p) abort(); /* there is no way to tell, and a set that forgets would give wrong pictures */
        free(s->place), s->member = m, s->place = p, s->room *= 2;
        for (uint32_t i = 0; i < s->count; i++) s->place[find(s, m[i])] = i + 1;
    }
    s->place[find(s, o)] = s->count + 1, s->member[s->count++] = o;
    return true;
}
static bool take(AstroG57ResidencySet *s, id o) { /* false: it wasn't there */
    const uint32_t all = 2 * s->room - 1;
    uint32_t hole = find(s, o);
    if (!s->place[hole]) return false;
    const uint32_t n = s->place[hole] - 1, last = --s->count;
    s->place[find(s, s->member[last])] = n + 1; /* the last one gets its number */
    s->member[n] = s->member[last], s->place[hole] = 0;
    for (uint32_t i = (hole + 1) & all; s->place[i]; i = (i + 1) & all) { /* those that it had pushed further move up */
        const uint32_t home = hash(s->member[s->place[i] - 1], all + 1);
        if (((i - home) & all) >= ((i - hole) & all)) s->place[hole] = s->place[i], s->place[i] = 0, hole = i;
    }
    return true;
}
- (void)addAllocations:(const id *)a count:(NSUInteger)n {
    for (NSUInteger i = 0; i < n; i++) {
        if (!a[i]) continue;
        [a[i] retain];
        pthread_mutex_lock(&lock);
        const bool is_new = add(self, a[i]);
        pthread_mutex_unlock(&lock);
        if (!is_new) [a[i] release];
    }
}
- (void)removeAllocations:(const id *)a count:(NSUInteger)n {
    for (NSUInteger i = 0; i < n; i++) {
        pthread_mutex_lock(&lock);
        const bool was = a[i] && take(self, a[i]);
        pthread_mutex_unlock(&lock);
        if (was) [a[i] release];
    }
}
- (void)addAllocation:(id)a { [self addAllocations:&a count:1]; }
- (void)removeAllocation:(id)a { [self removeAllocations:&a count:1]; }
- (void)removeAllAllocations {
    pthread_mutex_lock(&lock);
    id *const old = member, *const empty = malloc(room * sizeof(*empty));
    const uint32_t n = count;
    if (!empty) abort();
    member = empty, count = 0;
    for (uint32_t i = 0; i < 2 * room; i++) place[i] = 0;
    pthread_mutex_unlock(&lock);
    for (uint32_t i = 0; i < n; i++) [old[i] release];
    free(old);
}
- (BOOL)containsAllocation:(id)a {
    pthread_mutex_lock(&lock);
    const bool there = a && place[find(self, a)];
    pthread_mutex_unlock(&lock);
    return there;
}
- (NSUInteger)allocationCount {
    pthread_mutex_lock(&lock);
    const uint32_t n = count;
    pthread_mutex_unlock(&lock);
    return n;
}
/* The members as they are now, retained for the caller, who can ask them without the lock */
static id *members(AstroG57ResidencySet *s, uint32_t *n, uint64_t *commit) {
    pthread_mutex_lock(&s->lock);
    id *const all = malloc((s->count + 1) * sizeof(*all));
    if (!all) abort();
    *n = s->count;
    if (commit) *commit = ++s->begun;
    for (uint32_t i = 0; i < s->count; i++) all[i] = [s->member[i] retain];
    pthread_mutex_unlock(&s->lock);
    return all;
}
- (NSArray *)allAllocations {
    uint32_t n;
    id *const all = members(self, &n, NULL);
    NSArray *const r = [NSArray arrayWithObjects:all count:n];
    for (uint32_t i = 0; i < n; i++) [all[i] release];
    free(all);
    return r;
}
- (void)commit {
    uint32_t n;
    uint64_t sum = 0, number;
    id *const all = members(self, &n, &number);
    struct g57m_list *const now = calloc(1, sizeof(*now) + n * sizeof(now->resource[0]));
    if (!now) abort();
    g57m_object_init(&now->object, list_gone);
    for (uint32_t i = 0; i < n; i++) {
        /* of a pipeline, for one, there is nothing to clean */
        struct g57m_resource *const r = [all[i] respondsToSelector:@selector(astroResource)] ? [all[i] astroResource] : NULL;
        if (r) now->resource[now->count++] = g57m_keep(r);
        sum += [all[i] allocatedSize];
        [all[i] release];
    }
    free(all);
    pthread_mutex_lock(&lock);
    struct g57m_list *old = now;
    if (number > done) old = list, list = now, bytes = sum, done = number;
    pthread_mutex_unlock(&lock);
    g57m_drop(old);
}
- (struct g57m_list *)astroList {
    pthread_mutex_lock(&lock);
    struct g57m_list *const l = g57m_keep(list);
    pthread_mutex_unlock(&lock);
    return l;
}
- (NSUInteger)allocatedSize {
    pthread_mutex_lock(&lock);
    const uint64_t n = bytes;
    pthread_mutex_unlock(&lock);
    return n;
}
- (void)requestResidency {}
- (void)endResidency {}
@end
