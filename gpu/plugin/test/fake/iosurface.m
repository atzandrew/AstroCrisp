/* SPDX-License-Identifier: MIT */
#include "iosurface.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "fake.h"
#include "fake_g57.h"

enum { SURFACES = 1024, PLANES = 4, PAGE = 16384 };
@interface FakeSurface : NSObject {
@public
    uint32_t number, format, planes, seed;
    struct fake_plane plane[PLANES];
    size_t bytes;
    void *at;
    unsigned uses[2];
    int now;
}
@end
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static FakeSurface *table[SURFACES]; /* number - 1. Not retained */
static uint32_t last;
static FakeSurface *of(IOSurfaceRef s) { return (FakeSurface *)(void *)s; }

@implementation FakeSurface
- (void)dealloc {
    pthread_mutex_lock(&lock);
    table[number - 1] = nil;
    pthread_mutex_unlock(&lock);
    if (now) fake_wrong("the last reference to an IOSurface goes while the GPU has it: in macOS its memory is the kernel's, here it is gone");
    free(at), [super dealloc];
}
@end
IOSurfaceRef fake_surface_make(uint32_t format, const struct fake_plane *plane, unsigned planes) {
    FakeSurface *const s = [FakeSurface new];
    for (unsigned i = 0; i < planes && i < PLANES; i++) {
        struct fake_plane p = plane[i];
        if (!p.row_bytes) p.row_bytes = (p.width * p.bytes_per_element + 63) & ~63u;
        p.offset = (uint32_t)s->bytes, s->bytes += ((size_t)p.row_bytes * p.height + PAGE - 1) & ~(size_t)(PAGE - 1);
        s->plane[i] = p;
    }
    s->planes = planes, s->format = format, s->at = aligned_alloc(PAGE, s->bytes), memset(s->at, 0, s->bytes);
    pthread_mutex_lock(&lock);
    do last = last % SURFACES + 1; while (table[last - 1]);
    table[last - 1] = s, s->number = last;
    pthread_mutex_unlock(&lock);
    return (IOSurfaceRef)(void *)s;
}
bool fake_surface_memory(uint32_t n, void **at, uint64_t *bytes) {
    pthread_mutex_lock(&lock);
    FakeSurface *const s = n && n <= SURFACES ? table[n - 1] : nil;
    if (s) *at = s->at, *bytes = s->bytes;
    pthread_mutex_unlock(&lock);
    return s != nil;
}
void fake_surface_used(uint32_t n, bool writes, bool begins) {
    pthread_mutex_lock(&lock);
    FakeSurface *const s = n && n <= SURFACES ? table[n - 1] : nil;
    if (s && begins) s->uses[writes]++, s->now++;
    if (s && !begins) s->now--, s->seed += writes;
    pthread_mutex_unlock(&lock);
}
#define READ(type, name, what) \
    type name { \
        pthread_mutex_lock(&lock); \
        const type r = (type)(what); \
        pthread_mutex_unlock(&lock); \
        return r; \
    }
READ(unsigned, fake_surface_uses(IOSurfaceRef s, bool writes), of(s)->uses[writes])
READ(bool, fake_surface_in_use(IOSurfaceRef s), of(s)->now > 0)
READ(uint32_t, IOSurfaceGetSeed(IOSurfaceRef s), of(s)->seed)

void *CFRetain(const void *o) { return [(id)o retain]; }
void CFRelease(const void *o) { [(id)o release]; }
IOSurfaceRef IOSurfaceLookup(uint32_t n) {
    pthread_mutex_lock(&lock);
    FakeSurface *const s = n && n <= SURFACES ? [table[n - 1] retain] : nil;
    pthread_mutex_unlock(&lock);
    return (IOSurfaceRef)(void *)s;
}
uint32_t IOSurfaceGetID(IOSurfaceRef s) { return of(s)->number; }
size_t IOSurfaceGetWidthOfPlane(IOSurfaceRef s, size_t p) { return of(s)->plane[p].width; }
size_t IOSurfaceGetHeightOfPlane(IOSurfaceRef s, size_t p) { return of(s)->plane[p].height; }
size_t IOSurfaceGetBytesPerRowOfPlane(IOSurfaceRef s, size_t p) { return of(s)->plane[p].row_bytes; }
size_t IOSurfaceGetBytesPerElementOfPlane(IOSurfaceRef s, size_t p) { return of(s)->plane[p].bytes_per_element; }
size_t IOSurfaceGetOffsetOfPlane(IOSurfaceRef s, size_t p) { return of(s)->plane[p].offset; }
void *IOSurfaceGetBaseAddressOfPlane(IOSurfaceRef s, size_t p) { return (char *)of(s)->at + of(s)->plane[p].offset; }
size_t IOSurfaceGetWidth(IOSurfaceRef s) { return IOSurfaceGetWidthOfPlane(s, 0); }
size_t IOSurfaceGetHeight(IOSurfaceRef s) { return IOSurfaceGetHeightOfPlane(s, 0); }
size_t IOSurfaceGetBytesPerRow(IOSurfaceRef s) { return IOSurfaceGetBytesPerRowOfPlane(s, 0); }
size_t IOSurfaceGetBytesPerElement(IOSurfaceRef s) { return IOSurfaceGetBytesPerElementOfPlane(s, 0); }
void *IOSurfaceGetBaseAddress(IOSurfaceRef s) { return of(s)->at; }
size_t IOSurfaceGetAllocSize(IOSurfaceRef s) { return of(s)->bytes; }
size_t IOSurfaceGetPlaneCount(IOSurfaceRef s) { return of(s)->planes > 1 ? of(s)->planes : 0; } /* 0 for what has no planes, as in macOS */
uint32_t IOSurfaceGetPixelFormat(IOSurfaceRef s) { return of(s)->format; }
int IOSurfaceLock(IOSurfaceRef s, uint32_t options, uint32_t *seed) { return seed ? *seed = IOSurfaceGetSeed(s), 0 : 0; }
int IOSurfaceUnlock(IOSurfaceRef s, uint32_t options, uint32_t *seed) {
    pthread_mutex_lock(&lock);
    if (!(options & 1)) of(s)->seed++; /* not read only */
    if (seed) *seed = of(s)->seed;
    pthread_mutex_unlock(&lock);
    return 0;
}
