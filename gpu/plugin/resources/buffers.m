/* SPDX-License-Identifier: MIT */
/* Buffers, and what they have in common with textures */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "classes.h"

void astro_refuse(const char *what, const char *why) { fprintf(stderr, "AstroG57: %s: %s\n", what, why); }

bool astro_want(struct g57m_want *w, NSUInteger options) {
    const NSUInteger storage = ASTRO_STORAGE_MODE(options), cache = ASTRO_CACHE_MODE(options), tracking = ASTRO_TRACKING(options);
    if (storage > MTLStorageModePrivate || cache > MTLCPUCacheModeWriteCombined || tracking > MTLHazardTrackingModeTracked) return false;
    /* Managed is the same as Shared: the GPU has no memory of its own */
    w->place = storage == MTLStorageModePrivate ? G57M_PRIVATE : cache ? G57M_COMBINED : G57M_SHARED;
    w->tracked = tracking != MTLHazardTrackingModeUntracked;
    return true;
}

@implementation AstroG57Resource
- (id)initWithDevice:(id)d heap:(id)h options:(NSUInteger)o resource:(struct g57m_resource *)r from:(struct g57m_from *)f {
    if (!(self = [super init])) return g57m_drop(r), nil;
    return device = [d retain], heap = [h retain], options = o, resource = r, from = f, self;
}
- (void)dealloc {
    g57m_drop(resource);
    [heap release], [device release];
    [super dealloc];
}
- (struct g57m_resource *)astroResource { return resource; }
- (id)device { return device; }
- (NSUInteger)cpuCacheMode { return ASTRO_CACHE_MODE(options); }
- (NSUInteger)storageMode { return ASTRO_STORAGE_MODE(options); }
- (NSUInteger)hazardTrackingMode { return resource->tracked ? MTLHazardTrackingModeTracked : MTLHazardTrackingModeUntracked; }
- (NSUInteger)resourceOptions { return (options & 0xff) | [self hazardTrackingMode] << 8; }
- (NSUInteger)unfilteredResourceOptions { return options; }
- (NSUInteger)protectionOptions { return 0; }
- (id)heap { return heap; }
- (NSUInteger)heapOffset { return from->heap && from->heap->placement ? from->at : 0; } /* as documented, only for a placement heap */
- (NSUInteger)allocatedSize { return resource->bytes; }
- (void)makeAliasable { g57m_from_alias(from); }
- (BOOL)isAliasable { return from->heap && (from->heap->placement || atomic_load(&from->given)); }
- (NSUInteger)setPurgeableState:(NSUInteger)s { return g57m_purge(resource, from, (uint32_t)s); }
- (BOOL)isPurgeable { return g57m_purge(resource, from, 1) > 2; } /* volatile now, or empty */
/* Two share bytes if they lie in the same memory object, one over the other */
- (BOOL)doesAliasResource:(id)r {
    const struct g57m_resource *const o = [r astroResource];
    return o && o->bytes && resource->bytes && o->handle == resource->handle && o->offset < resource->offset + resource->bytes && resource->offset < o->offset + o->bytes;
}
- (BOOL)doesAliasAllResources:(const id *)r count:(NSUInteger)n {
    for (NSUInteger i = 0; i < n; i++) if (![self doesAliasResource:r[i]]) return NO;
    return YES;
}
- (BOOL)doesAliasAnyResources:(const id *)r count:(NSUInteger)n {
    for (NSUInteger i = 0; i < n; i++) if ([self doesAliasResource:r[i]]) return YES;
    return NO;
}
- (int)responsibleProcess { return process; }
- (void)setResponsibleProcess:(int)p { process = p; }
- (int)setOwnerWithIdentity:(uint32_t)task { return (int)0xe00002c2; } /* kIOReturnBadArgument: the kernel has no call for it */
/* Nothing is made later than its object */
- (BOOL)isComplete { return YES; }
- (BOOL)isWriteComplete { return YES; }
- (void)waitUntilComplete {}
@end

/* ---- the program's own pages ---- */

struct pages { void (^block)(void *, NSUInteger); void *cpu; NSUInteger bytes; };
static void pages_tell(void *context) {
    struct pages *const p = context;
    if (p->block) p->block(p->cpu, p->bytes), _Block_release((const void *)p->block);
    free(p);
}
/* From any thread, maybe one that must not wait for a program's code */
static void pages_done(void *context, void *cpu, uint64_t bytes) { dispatch_async_f(dispatch_get_global_queue(0, 0), context, pages_tell); }

id astro_buffer(id device, id heap, NSUInteger options, struct g57m_buffer *b) {
    return b ? [[AstroG57Buffer alloc] initWithDevice:device heap:heap options:options resource:&b->resource from:&b->from] : nil;
}

@implementation AstroG57Buffer
- (void)dealloc {
    if (surface) CFRelease(surface);
    [super dealloc];
}
- (NSUInteger)length { return ((struct g57m_buffer *)resource)->length; }
- (void *)contents { return resource->cpu; }
- (uint64_t)gpuAddress { return resource->gpu; }
- (void)didModifyRange:(NSRange)r {} /* each submission cleans what it uses */
- (void)addDebugMarker:(NSString *)m range:(NSRange)r {}
- (void)removeAllDebugMarkers {}
- (IOSurfaceRef)iosurface { return surface; }
- (IOSurfaceRef)_aneIOSurface { return NULL; }
- (id)newTextureWithDescriptor:(id)d offset:(NSUInteger)offset bytesPerRow:(NSUInteger)row {
    static const char what[] = "a texture in a buffer";
    if (!d) return nil;
    if (offset % G57M_ROW_ALIGN || offset >= [self length]) return astro_refuse(what, "the offset has to be a multiple of 64, inside of the buffer"), nil;
    if (!row) return astro_refuse(what, "the rows have no length"), nil;
    struct g57m_want w = {0};
    /* a new descriptor says "managed", which is the same as "shared" here */
    if (!astro_want(&w, [d resourceOptions]) || (w.place == G57M_PRIVATE) != ([self storageMode] == MTLStorageModePrivate)) return astro_refuse(what, "its storage mode is another one than the buffer's"), nil;
    w.offset = offset, w.under = resource;
    AstroG57Texture *const t = astro_texture_make(device, heap, d, &w, row);
    if (t) t->buffer = [self retain], t->buffer_offset = offset, t->buffer_row = row, t->options = options;
    return t;
}
@end

@implementation AstroG57Device (AstroBuffers)
- (id)newBufferWithLength:(NSUInteger)n options:(NSUInteger)o {
    struct g57m_want w = {0};
    if (!astro_want(&w, o)) return astro_refuse("a buffer", "there is no such memory"), nil;
    return astro_buffer(self, nil, o, g57m_buffer_make(&g57, &w, n));
}
- (id)newBufferWithBytes:(const void *)b length:(NSUInteger)n options:(NSUInteger)o {
    if (!b || ASTRO_STORAGE_MODE(o) == MTLStorageModePrivate) return astro_refuse("a buffer with contents", "the CPU can't write into private memory, or there is nothing to copy"), nil;
    AstroG57Buffer *const r = [self newBufferWithLength:n options:o];
    if (r) memcpy([r contents], b, n);
    return r;
}
- (id)newBufferWithBytesNoCopy:(void *)b length:(NSUInteger)n options:(NSUInteger)o deallocator:(void (^)(void *, NSUInteger))d {
    static const char what[] = "a buffer over a program's memory";
    struct g57m_want w = {0};
    if (!astro_want(&w, o) || w.place == G57M_PRIVATE) return astro_refuse(what, "it can't be private"), nil;
    if (!b || !n || ((uintptr_t)b | n) % G57_PAGE) return astro_refuse(what, "that has to be whole pages of 16 KB"), nil;
    struct pages *const p = calloc(1, sizeof(*p));
    if (!p) return nil;
    *p = (struct pages){d ? (void (^)(void *, NSUInteger))_Block_copy((const void *)d) : NULL, b, n};
    struct g57m_buffer *const c = g57m_buffer_import(&g57, w.tracked, b, n, pages_done, p);
    if (c) return astro_buffer(self, nil, o, c);
    if (p->block) _Block_release((const void *)p->block);
    free(p);
    return nil;
}
- (id)newBufferWithIOSurface:(IOSurfaceRef)s {
    const size_t bytes = s ? IOSurfaceGetAllocSize(s) : 0;
    struct g57m_resource *m = bytes ? g57m_take_surface(&g57, IOSurfaceGetID(s), bytes, true) : NULL;
    if (bytes && !m) m = g57m_take_surface(&g57, IOSurfaceGetID(s), bytes, false); /* maybe the program may only read it */
    if (!m) return nil;
    const struct g57m_want w = {.under = m};
    AstroG57Buffer *const r = astro_buffer(self, nil, 0, g57m_buffer_make(&g57, &w, bytes));
    g57m_drop(m); /* the buffer keeps it */
    if (r) r->surface = (IOSurfaceRef)CFRetain(s);
    return r;
}
- (id)newBufferWithDescriptor:(id)d {
    if (!d) return nil;
    if ([d iosurface]) return [self newBufferWithIOSurface:[d iosurface]];
    if ([d noCopy]) return [self newBufferWithBytesNoCopy:[d contents] length:[d length] options:[d resourceOptions] deallocator:[d deallocator]];
    return [d contents] ? [self newBufferWithBytes:[d contents] length:[d length] options:[d resourceOptions]] : [self newBufferWithLength:[d length] options:[d resourceOptions]];
}
- (MTLSizeAndAlign)heapBufferSizeAndAlignWithLength:(NSUInteger)n options:(NSUInteger)o {
    return n && n <= g57.info->largest_memory ? (MTLSizeAndAlign){(n + G57M_HEAP_ALIGN - 1) & -(NSUInteger)G57M_HEAP_ALIGN, G57M_HEAP_ALIGN} : (MTLSizeAndAlign){0, 0};
}
- (NSUInteger)currentAllocatedSize { return g57m_memory_used(&g57); }
@end
