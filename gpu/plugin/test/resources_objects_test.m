/* SPDX-License-Identifier: MIT */
/* The classes of resources/ on the stand-in for Metal, as a program calls them: what it gets, what is refused, what is left at the end, and all of it from many threads */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "fake.h"
#include "iosurface.h"
#include "program.h"
#include "resources/classes.h"

@interface NSObject (More)
- (id)initWithDevice:(id)d descriptor:(id)e;
- (void)setLabel:(NSString *)l;
- (NSString *)label;
- (id)heap;
- (NSUInteger)heapOffset;
- (NSUInteger)length;
- (NSUInteger)storageMode;
- (NSUInteger)hazardTrackingMode;
- (NSUInteger)setPurgeableState:(NSUInteger)s;
- (BOOL)isPurgeable;
- (void)makeAliasable;
- (BOOL)isAliasable;
- (BOOL)doesAliasResource:(id)r;
- (int)setOwnerWithIdentity:(uint32_t)t;
- (MTLResourceID)gpuResourceID;
- (id)parentTexture;
- (id)rootResource;
- (id)buffer;
- (NSUInteger)parentRelativeLevel;
- (NSUInteger)parentRelativeSlice;
- (BOOL)isShareable;
- (NSUInteger)iosurfacePlane;
- (uint32_t)swizzleKey;
- (NSUInteger)usedSize;
- (NSUInteger)currentAllocatedSize;
- (NSUInteger)maxAvailableSizeWithAlignment:(NSUInteger)a;
- (id)newBufferWithLength:(NSUInteger)n options:(NSUInteger)o offset:(NSUInteger)at;
- (id)newTextureWithDescriptor:(id)d offset:(NSUInteger)at;
- (id)newTextureWithDescriptor:(id)d offset:(NSUInteger)o bytesPerRow:(NSUInteger)r;
- (id)newTextureViewWithPixelFormat:(NSUInteger)f textureType:(NSUInteger)t levels:(NSRange)l slices:(NSRange)s;
- (id)newTextureViewWithPixelFormat:(NSUInteger)f textureType:(NSUInteger)t levels:(NSRange)l slices:(NSRange)s swizzle:(MTLTextureSwizzleChannels)w;
- (void)getBytes:(void *)b bytesPerRow:(NSUInteger)row bytesPerImage:(NSUInteger)i fromRegion:(MTLRegion)r mipmapLevel:(NSUInteger)l slice:(NSUInteger)s;
- (void)getBytes:(void *)b bytesPerRow:(NSUInteger)row fromRegion:(MTLRegion)r mipmapLevel:(NSUInteger)l;
- (void)replaceRegion:(MTLRegion)r mipmapLevel:(NSUInteger)l slice:(NSUInteger)s withBytes:(const void *)b bytesPerRow:(NSUInteger)row bytesPerImage:(NSUInteger)i;
- (void)replaceRegion:(MTLRegion)r mipmapLevel:(NSUInteger)l withBytes:(const void *)b bytesPerRow:(NSUInteger)row;
- (MTLSizeAndAlign)heapTextureSizeAndAlignWithDescriptor:(id)d;
- (MTLSizeAndAlign)heapBufferSizeAndAlignWithLength:(NSUInteger)n options:(NSUInteger)o;
- (void)addAllocation:(id)a;
- (void)addAllocations:(const id *)a count:(NSUInteger)n;
- (void)removeAllocation:(id)a;
- (void)removeAllAllocations;
- (BOOL)containsAllocation:(id)a;
- (NSUInteger)allocationCount;
- (NSArray *)allAllocations;
- (void)requestResidency;
- (id)newArgumentEncoderWithLayout:(id)l;
- (id)newIndirectArgumentBufferLayoutWithStructType:(id)t;
- (id)newArgumentEncoderForBufferAtIndex:(NSUInteger)i;
- (NSUInteger)encodedLength;
- (NSUInteger)alignment;
- (NSUInteger)constantOffsetAtIndex:(NSUInteger)i;
- (void)setArgumentBuffer:(id)b offset:(NSUInteger)o;
- (void)setArgumentBuffer:(id)b startOffset:(NSUInteger)o arrayElement:(NSUInteger)i;
- (void)setBuffer:(id)b offset:(NSUInteger)o atIndex:(NSUInteger)i;
- (void)setBuffers:(const id *)b offsets:(const NSUInteger *)o withRange:(NSRange)r;
- (void)setTexture:(id)t atIndex:(NSUInteger)i;
- (void)setTextures:(const id *)t withRange:(NSRange)r;
- (void)setSamplerState:(id)s atIndex:(NSUInteger)i;
- (void *)constantDataAtIndex:(NSUInteger)i;
- (id)newBufferWithIOSurface:(IOSurfaceRef)s;
/* descriptors */
+ (id)texture2DDescriptorWithPixelFormat:(NSUInteger)f width:(NSUInteger)w height:(NSUInteger)h mipmapped:(BOOL)m;
- (void)setTextureType:(NSUInteger)v;
- (void)setPixelFormat:(NSUInteger)v;
- (void)setWidth:(NSUInteger)v;
- (void)setHeight:(NSUInteger)v;
- (void)setDepth:(NSUInteger)v;
- (void)setMipmapLevelCount:(NSUInteger)v;
- (void)setSampleCount:(NSUInteger)v;
- (void)setArrayLength:(NSUInteger)v;
- (void)setUsage:(NSUInteger)v;
- (void)setResourceOptions:(NSUInteger)v;
- (void)setSwizzle:(MTLTextureSwizzleChannels)v;
- (void)setSize:(NSUInteger)v;
- (void)setType:(NSInteger)v;
- (void)setMinFilter:(NSUInteger)v;
- (void)setReductionMode:(NSUInteger)v;
- (void)setLodMinClamp:(float)v;
@end
enum { SHARED = 0, COMBINED = 1, MANAGED = 1 << 4, PRIVATE = 2 << 4, MEMORYLESS = 3 << 4, UNTRACKED = 1 << 8, TRACKED = 2 << 8 };
enum { R8 = 10, A8 = 1, RGBA8 = 70, BGRA8 = 80, SRGB = 71, R32F = 55, DEPTH = 252, DEPTH_STENCIL = 260, X32S8 = 261, ASTC_5x4 = 205, BC1 = 130 };

static NSRange range(NSUInteger from, NSUInteger n) { return (NSRange){from, n}; }
static MTLTextureSwizzleChannels swizzle(uint8_t r, uint8_t g, uint8_t b, uint8_t a) { return (MTLTextureSwizzleChannels){r, g, b, a}; }
static void *pool_begin(void) { return objc_autoreleasePoolPush(); }
static id look(NSUInteger format, NSUInteger w, NSUInteger h, NSUInteger options) {
    id d = [objc_getClass("MTLTextureDescriptor") texture2DDescriptorWithPixelFormat:format width:w height:h mipmapped:NO];
    return [d setResourceOptions:options], d;
}
static MTLRegion region(NSUInteger x, NSUInteger y, NSUInteger z, NSUInteger w, NSUInteger h, NSUInteger d) { return (MTLRegion){{x, y, z}, {w, h, d}}; }
/* What the GPU finds under a handle, by the fake kernel's own table of the device */
static const struct g57m_texture *of(id t) { return astro_texture(t); }

/* ---- buffers ---- */

static void buffers(id dev) {
    static const NSUInteger sizes[] = {1, 100, 128, 4096, 65536, 65537, 1 << 20};
    for (unsigned i = 0; i < 7; i++) for (unsigned k = 0; k < 4; k++) {
        static const NSUInteger options[] = {SHARED, COMBINED, MANAGED, PRIVATE};
        id b = [dev newBufferWithLength:sizes[i] options:options[k]];
        struct g57m_resource *const r = [b astroResource];
        CHECK(b && [b length] == sizes[i] && [b gpuAddress] == r->gpu && !(r->gpu % 128) && [b allocatedSize] >= sizes[i], "%lu bytes", sizes[i]);
        CHECK(!![b contents] == (k != 3) && r->cached == (k % 2 == 0) && r->root == r && r->tracked && r->writable, "options %#lx", options[k]);
        CHECK([b resourceOptions] == (options[k] | TRACKED) && [b storageMode] == options[k] >> 4 && [b device] == dev && ![b heap], "%#lx", [b resourceOptions]);
        if ([b contents]) { bool clear = true; for (NSUInteger n = 0; n < sizes[i]; n++) clear &= !((char *)[b contents])[n]; CHECK(clear, "not clear"); memset([b contents], 0xee, sizes[i]); }
        [b setLabel:@"buffer"];
        CHECK([[b label] length] == 6 && [b setOwnerWithIdentity:1] != 0, "label, owner");
        [b release];
    }
    CHECK(![dev newBufferWithLength:0 options:0] && ![dev newBufferWithLength:~0ul options:0] && ![dev newBufferWithLength:64 options:MEMORYLESS] && ![dev newBufferWithLength:64 options:5], "what there is not");
    id b = [dev newBufferWithBytes:"twelve bytes" length:12 options:SHARED];
    CHECK(!memcmp([b contents], "twelve bytes", 12), "contents");
    CHECK(![dev newBufferWithBytes:"x" length:1 options:PRIVATE], "the CPU can't");
    /* a small one shares its memory, so nothing is lost; a large one asks the kernel */
    CHECK([b setPurgeableState:3] == 2 && [b isPurgeable] && [b setPurgeableState:1] == 3 && [b setPurgeableState:2] == 3 && ![b isPurgeable], "small, volatile");
    id l = [dev newBufferWithLength:1 << 20 options:SHARED];
    CHECK([l setPurgeableState:3] == 2 && [l isPurgeable] && [l setPurgeableState:4] == 3 && [l setPurgeableState:2] == 4 && ![l isPurgeable], "large, volatile and empty");
    id u = [dev newBufferWithLength:64 options:UNTRACKED];
    CHECK([u hazardTrackingMode] == 1 && ![u astroResource]->tracked && ![u doesAliasResource:b] && [u doesAliasResource:u], "untracked");
    [b release], [l release], [u release];
}
static _Atomic unsigned told;
static void no_copy(id dev) {
    void *const mine = aligned_alloc(16384, 65536);
    memset(mine, 7, 65536);
    const unsigned before = told;
    void (^tell)(void *, NSUInteger) = ^(void *p, NSUInteger n) { CHECK(p == mine && n == 65536, "told %p, %lu", p, n); told++; };
    id b = [dev newBufferWithBytesNoCopy:mine length:65536 options:SHARED deallocator:tell];
    CHECK(b && [b contents] == mine && [b length] == 65536 && [b astroResource]->cached, "its own pages");
    void *const kept = g57m_keep([b astroResource]); /* as a command buffer does */
    [b release], fake_idle();
    CHECK(told == before, "told while the GPU may still use it");
    g57m_drop(kept), fake_idle();
    CHECK(told == before + 1, "told %u times", told - before);
    CHECK(![dev newBufferWithBytesNoCopy:(char *)mine + 64 length:16384 options:0 deallocator:tell] && ![dev newBufferWithBytesNoCopy:mine length:100 options:0 deallocator:tell] &&
          ![dev newBufferWithBytesNoCopy:mine length:16384 options:PRIVATE deallocator:tell] && ![dev newBufferWithBytesNoCopy:NULL length:16384 options:0 deallocator:tell], "no whole pages, private");
    b = [dev newBufferWithBytesNoCopy:mine length:16384 options:0 deallocator:NULL];
    CHECK(b, "without a deallocator");
    [b release], fake_idle();
    CHECK(told == before + 1, "told for a refused one");
    free(mine);
}

/* ---- textures ---- */

/* All of a level through the CPU, and back */
static void there_and_back(id t, unsigned bytes, unsigned block_w, unsigned block_h, NSUInteger level, NSUInteger slice, NSUInteger z, unsigned seed) {
    const NSUInteger w = [t width] >> level ? [t width] >> level : 1, h = [t height] >> level ? [t height] >> level : 1;
    const NSUInteger row = (w + block_w - 1) / block_w * bytes + seed % 3 * 4, rows = (h + block_h - 1) / block_h;
    uint8_t *const a = malloc(row * rows), *const b = calloc(row, rows);
    for (NSUInteger i = 0; i < row * rows; i++) a[i] = (uint8_t)(i * 31 + seed * 7 + i / 251);
    [t replaceRegion:region(0, 0, z, w, h, 1) mipmapLevel:level slice:slice withBytes:a bytesPerRow:row bytesPerImage:0];
    [t getBytes:b bytesPerRow:row bytesPerImage:0 fromRegion:region(0, 0, z, w, h, 1) mipmapLevel:level slice:slice];
    bool same = true;
    for (NSUInteger y = 0; y < rows; y++) same &= !memcmp(a + y * row, b + y * row, (w + block_w - 1) / block_w * bytes);
    CHECK(same, "format %lu, level %lu, slice %lu, z %lu", [t pixelFormat], level, slice, z);
    free(a), free(b);
}
static void textures(id dev) {
    static const struct { unsigned format, bytes, bw, bh; } formats[] = {{R8, 1, 1, 1}, {25, 2, 1, 1}, {RGBA8, 4, 1, 1}, {115, 8, 1, 1}, {125, 16, 1, 1}, {ASTC_5x4, 16, 5, 4}, {180, 8, 4, 4}, {DEPTH, 4, 1, 1}};
    for (unsigned i = 0; i < 8; i++) for (unsigned type = 0; type <= MTLTextureType3D; type++) {
        if (type == MTLTextureType2DMultisample) continue;
        const bool flat = type < 2, cube = type == MTLTextureTypeCube || type == MTLTextureTypeCubeArray, solid = type == MTLTextureType3D, array = type == 1 || type == 3 || type == 6;
        id d = look(formats[i].format, 37, flat ? 1 : cube ? 37 : 21, SHARED);
        [d setTextureType:type], [d setMipmapLevelCount:6], [d setArrayLength:array ? 3 : 1], [d setDepth:solid ? 5 : 1];
        id t = [dev newTextureWithDescriptor:d];
        const bool can = !((flat || solid) && formats[i].bw > 1) && !(solid && formats[i].format == DEPTH);
        CHECK(!!t == can, "format %u, type %u", formats[i].format, type);
        if (!t) continue;
        const NSUInteger sides = (cube ? 6 : 1) * (array ? 3 : 1);
        CHECK([t textureType] == type && [t width] == 37 && [t mipmapLevelCount] == 6 && [t arrayLength] == (array ? 3 : 1) && [t depth] == (solid ? 5 : 1) && [t device] == dev, "what it is");
        CHECK([t gpuResourceID]._impl == of(t)->handle && of(t)->handle && of(t)->layout.layers == sides && of(t)->layout.tiled == !flat && !of(t)->writes, "handle %#x", of(t)->handle);
        for (NSUInteger l = 0; l < 6; l++) for (NSUInteger s = 0; s < (solid ? (5 >> l ? 5 >> l : 1) : sides); s++) there_and_back(t, formats[i].bytes, formats[i].bw, formats[i].bh, l, solid ? 0 : s, solid ? s : 0, (unsigned)(l + s));
        const MTLSizeAndAlign need = [dev heapTextureSizeAndAlignWithDescriptor:d];
        CHECK(need.align == 128 && !(need.size % 128) && (need.size + 16383 & ~16383ul) >= of(t)->resource.bytes, "%lu of %lu", need.size, of(t)->resource.bytes);
        [t release];
    }
    /* nothing of a neighbour is touched: all levels and slices at once, then read */
    id d = look(R8, 64, 64, SHARED);
    [d setTextureType:MTLTextureType2DArray], [d setArrayLength:4], [d setMipmapLevelCount:7];
    id t = [dev newTextureWithDescriptor:d];
    uint8_t bytes[4096], back[4096];
    for (unsigned l = 0; l < 7; l++) for (unsigned s = 0; s < 4; s++) memset(bytes, 1 + l * 4 + s, sizeof(bytes)), [t replaceRegion:region(0, 0, 0, 64 >> l, 64 >> l, 1) mipmapLevel:l slice:s withBytes:bytes bytesPerRow:64 bytesPerImage:0];
    bool right = true;
    for (unsigned l = 0; l < 7; l++) for (unsigned s = 0; s < 4; s++) {
        [t getBytes:back bytesPerRow:64 >> l bytesPerImage:0 fromRegion:region(0, 0, 0, 64 >> l, 64 >> l, 1) mipmapLevel:l slice:s];
        for (unsigned i = 0; i < (4096u >> 2 * l); i++) right &= back[i] == 1 + l * 4 + s;
    }
    CHECK(right, "levels and slices lie in each other");
    /* outside: nothing happens */
    memset(back, 0x55, sizeof(back));
    [t getBytes:back bytesPerRow:64 fromRegion:region(1, 0, 0, 64, 1, 1) mipmapLevel:0], [t getBytes:back bytesPerRow:64 fromRegion:region(0, 0, 0, 1, 1, 1) mipmapLevel:7];
    [t getBytes:back bytesPerRow:64 bytesPerImage:0 fromRegion:region(0, 0, 0, 1, 1, 1) mipmapLevel:0 slice:4], [t getBytes:back bytesPerRow:10 fromRegion:region(0, 0, 0, 64, 2, 1) mipmapLevel:0];
    [t getBytes:back bytesPerRow:64 fromRegion:region(~0ul - 1, 0, 0, 4, 1, 1) mipmapLevel:0];
    CHECK(back[0] == 0x55 && back[64] == 0x55, "read outside");
    [t release];

    struct { const char *what; NSUInteger format, w, h, options, usage, type, depth, slices, samples, levels; } no[] = {
        {"BC", BC1, 64, 64, PRIVATE, 1, 2, 1, 1, 1, 1}, {"no format", 9, 64, 64, PRIVATE, 1, 2, 1, 1, 1, 1}, {"large", RGBA8, 16385, 1, PRIVATE, 1, 2, 1, 1, 1, 1}, {"empty", RGBA8, 0, 1, PRIVATE, 1, 2, 1, 1, 1, 1},
        {"deep", RGBA8, 4, 4, PRIVATE, 1, 7, 2049, 1, 1, 1}, {"layers", RGBA8, 4, 4, PRIVATE, 1, 3, 1, 2049, 1, 1}, {"slices", RGBA8, 4, 4, PRIVATE, 1, 2, 1, 2, 1, 1}, {"2 samples", RGBA8, 4, 4, PRIVATE, 4, 4, 1, 1, 2, 1},
        {"8 samples", RGBA8, 4, 4, PRIVATE, 4, 4, 1, 1, 8, 1}, {"samples in 2D", RGBA8, 4, 4, PRIVATE, 4, 2, 1, 1, 4, 1}, {"levels", RGBA8, 4, 4, PRIVATE, 1, 2, 1, 1, 1, 4}, {"cube", RGBA8, 4, 5, PRIVATE, 1, 5, 1, 1, 1, 1},
        {"A8 written", A8, 4, 4, PRIVATE, 2, 2, 1, 1, 1, 1}, {"drawn ASTC", ASTC_5x4, 20, 20, PRIVATE, 4, 2, 1, 1, 1, 1}, {"memoryless to read", RGBA8, 4, 4, MEMORYLESS, 5, 2, 1, 1, 1, 1},
        {"1D with height", RGBA8, 4, 4, PRIVATE, 1, 0, 1, 1, 1, 1}, {"no type", RGBA8, 4, 4, PRIVATE, 1, 10, 1, 1, 1, 1}, {"no storage", RGBA8, 4, 4, 5 << 4, 1, 2, 1, 1, 1, 1}};
    for (unsigned i = 0; i < sizeof(no) / sizeof(*no); i++) {
        id e = look(no[i].format, no[i].w, no[i].h, no[i].options);
        [e setUsage:no[i].usage], [e setTextureType:no[i].type], [e setDepth:no[i].depth], [e setArrayLength:no[i].slices], [e setSampleCount:no[i].samples], [e setMipmapLevelCount:no[i].levels];
        CHECK(![dev newTextureWithDescriptor:e], "%s", no[i].what);
    }
    CHECK(![dev newTextureWithDescriptor:nil], "nil");

    d = look(RGBA8, 100, 50, PRIVATE), [d setTextureType:MTLTextureType2DMultisample], [d setSampleCount:4], [d setUsage:MTLTextureUsageRenderTarget];
    t = [dev newTextureWithDescriptor:d];
    CHECK(t && [t sampleCount] == 4 && of(t)->layout.samples == 4 && of(t)->resource.bytes >= 100 * 50 * 16 && !of(t)->resource.cpu && !of(t)->resource.cached, "samples");
    [t release];
    d = look(RGBA8, 100, 50, MEMORYLESS), [d setUsage:MTLTextureUsageRenderTarget];
    const NSUInteger used = [dev currentAllocatedSize];
    t = [dev newTextureWithDescriptor:d];
    CHECK(t && of(t)->memoryless && !of(t)->handle && ![t allocatedSize] && [dev currentAllocatedSize] == used && ![t newTextureViewWithPixelFormat:RGBA8] && [t storageMode] == 3, "memoryless");
    [t release];
}
static void stencils(id dev) {
    id d = look(DEPTH_STENCIL, 33, 17, PRIVATE);
    [d setUsage:MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead], [d setMipmapLevelCount:3];
    id t = [dev newTextureWithDescriptor:d];
    const struct g57m_texture *const x = of(t);
    CHECK(t && x->stencil.format && x->stencil.width == 33 && x->stencil.levels == 3 && x->stencil_pixels >= x->pixels + 33 * 17 * 4 && !(x->stencil_pixels % 128), "two planes");
    CHECK(x->stencil_pixels + 33 * 17 <= x->resource.gpu + x->resource.bytes, "the stencil is inside");
    id s = [t newTextureViewWithPixelFormat:X32S8 textureType:MTLTextureType2D levels:range(1, 2) slices:range(0, 1)], z = [t newTextureViewWithPixelFormat:DEPTH_STENCIL];
    CHECK(s && of(s)->pixels == x->stencil_pixels && of(s)->layout.format == x->stencil.format && of(s)->handle && of(s)->view.first_level == 1 && [s width] == 16 && [s height] == 8, "a view of the stencil");
    CHECK(z && of(z)->pixels == x->pixels && of(z)->stencil_pixels == x->stencil_pixels && of(z)->stencil.format, "a view of both");
    id c = look(R8, 8, 8, SHARED);
    id r = [dev newTextureWithDescriptor:c];
    CHECK(![r newTextureViewWithPixelFormat:X32S8] && ![r newTextureViewWithPixelFormat:DEPTH_STENCIL], "a stencil that isn't there");
    [r release], [t release], [s release], [z release];
}
static void views(id dev) {
    id d = look(RGBA8, 64, 64, SHARED);
    [d setTextureType:MTLTextureTypeCubeArray], [d setArrayLength:2], [d setMipmapLevelCount:5], [d setSwizzle:swizzle(4, 3, 2, 1)], [d setUsage:3];
    id t = [dev newTextureWithDescriptor:d];
    CHECK(of(t)->writes && of(t)->view.swizzle[0] == 2 && of(t)->view.swizzle[3] == 5 && [t swizzleKey] == 0x01020304, "a swizzle");
    id v = [t newTextureViewWithPixelFormat:53 textureType:MTLTextureType2DArray levels:range(1, 3) slices:range(2, 7)];
    CHECK(v && [v parentTexture] == t && [v rootResource] == t && [v parentRelativeLevel] == 1 && [v parentRelativeSlice] == 2 && [v width] == 32 && [v arrayLength] == 7 && [v mipmapLevelCount] == 3, "a view");
    CHECK([v astroResource]->root == [t astroResource] && of(v)->handle != of(t)->handle && of(v)->view.first_layer == 2 && of(v)->view.swizzle[0] == 2 && of(v)->writes, "what it has of it");
    id w = [v newTextureViewWithPixelFormat:BGRA8 textureType:MTLTextureTypeCube levels:range(2, 1) slices:range(1, 6) swizzle:swizzle(2, 3, 4, 5)];
    CHECK(w && of(w)->view.first_level == 3 && of(w)->view.first_layer == 3 && of(w)->view.layers == 6 && [w arrayLength] == 1 && [w width] == 8 && of(w)->view.swizzle[0] == 0 && [w astroResource]->root == [t astroResource], "a view of a view");
    /* a write through a view is seen in the texture */
    uint32_t in[64], out[64];
    for (unsigned i = 0; i < 64; i++) in[i] = i * 0x01030507;
    [w replaceRegion:region(0, 0, 0, 8, 8, 1) mipmapLevel:0 slice:5 withBytes:in bytesPerRow:32 bytesPerImage:0];
    [t getBytes:out bytesPerRow:32 bytesPerImage:0 fromRegion:region(0, 0, 0, 8, 8, 1) mipmapLevel:3 slice:8];
    CHECK(!memcmp(in, out, sizeof(in)), "the same pixels");
    id s = [t newTextureViewWithPixelFormat:SRGB];
    CHECK(s && of(s)->writes && [s textureType] == MTLTextureTypeCubeArray, "sRGB: to write, too");
    CHECK(![t newTextureViewWithPixelFormat:R8] && ![t newTextureViewWithPixelFormat:RGBA8 textureType:MTLTextureType3D levels:range(0, 1) slices:range(0, 1)] &&
          ![t newTextureViewWithPixelFormat:RGBA8 textureType:MTLTextureType2D levels:range(0, 6) slices:range(0, 1)] &&
          ![t newTextureViewWithPixelFormat:RGBA8 textureType:MTLTextureType2DArray levels:range(0, 1) slices:range(11, 2)] &&
          ![t newTextureViewWithPixelFormat:RGBA8 textureType:MTLTextureType2DArray levels:range(0, 1) slices:range(1, ~0ul)] &&
          ![t newTextureViewWithPixelFormat:RGBA8 textureType:MTLTextureTypeCube levels:range(0, 1) slices:range(0, 5)] &&
          ![t newTextureViewWithPixelFormat:RGBA8 textureType:MTLTextureType2D levels:range(0, 1) slices:range(0, 1) swizzle:swizzle(6, 1, 1, 1)], "views that there are not");
    const uint64_t pixels = of(t)->pixels;
    [t release], [v release];
    CHECK(of(w)->pixels == pixels && [w astroResource]->root->gpu == pixels, "its memory is still there");
    [w getBytes:out bytesPerRow:32 bytesPerImage:0 fromRegion:region(0, 0, 0, 8, 8, 1) mipmapLevel:0 slice:5];
    CHECK(!memcmp(in, out, sizeof(in)), "and its contents");
    void *const kept = g57m_keep([w astroResource]); /* as a command buffer does, which knows no objects */
    [w release], [s release];
    d = look(RGBA8, 64, 64, SHARED), [d setTextureType:MTLTextureTypeCubeArray], [d setArrayLength:2], [d setMipmapLevelCount:5];
    t = [dev newTextureWithDescriptor:d];
    CHECK(((struct g57m_resource *)kept)->root->gpu == pixels && [t astroResource]->gpu != pixels, "a view alone doesn't keep the memory");
    g57m_drop(kept), [t release];
    /* entries come back, or the table would be full one day */
    uint32_t highest = 0;
    d = look(RGBA8, 4, 4, PRIVATE), [d setUsage:3];
    for (unsigned i = 0; i < 3000; i++) {
        t = [dev newTextureWithDescriptor:d];
        if ((of(t)->handle & 0xffffff) > highest) highest = of(t)->handle & 0xffffff;
        [t release];
    }
    CHECK(highest < 1000, "entry %u", highest);
}
static id heap(id dev, NSUInteger size, NSInteger type, NSUInteger options);
static void in_buffers(id dev) {
    id b = [dev newBufferWithLength:65536 options:SHARED], d = look(RGBA8, 50, 20, SHARED);
    id t = [b newTextureWithDescriptor:d offset:256 bytesPerRow:256];
    CHECK(t && [t buffer] == b && [t rootResource] == b && of(t)->pixels == [b gpuAddress] + 256 && !of(t)->layout.tiled && of(t)->layout.row_bytes == 256 && [t astroResource]->root == [b astroResource], "in a buffer");
    ((uint32_t *)[b contents])[64 + 3 * 64 + 7] = 0x12345678;
    uint32_t pixel = 0;
    [t getBytes:&pixel bytesPerRow:4 fromRegion:region(7, 3, 0, 1, 1, 1) mipmapLevel:0];
    CHECK(pixel == 0x12345678, "%#x", pixel);
    CHECK(![b newTextureWithDescriptor:d offset:32 bytesPerRow:256] && ![b newTextureWithDescriptor:d offset:0 bytesPerRow:224] && ![b newTextureWithDescriptor:d offset:0 bytesPerRow:192] &&
          ![b newTextureWithDescriptor:d offset:65536 - 256 * 19 bytesPerRow:256] && ![b newTextureWithDescriptor:d offset:0 bytesPerRow:0] && ![b newTextureWithDescriptor:look(RGBA8, 50, 20, PRIVATE) offset:0 bytesPerRow:256] &&
          ![b newTextureWithDescriptor:look(DEPTH_STENCIL, 50, 20, SHARED) offset:0 bytesPerRow:256], "offsets and rows that the GPU can't have");
    id last = [b newTextureWithDescriptor:d offset:65536 - 256 * 20 bytesPerRow:256];
    CHECK(last, "up to the end");
    id plain = [b newTextureWithDescriptor:look(RGBA8, 50, 20, MANAGED) offset:0 bytesPerRow:256], h = heap(dev, 65536, 0, SHARED), in = [h newTextureWithDescriptor:look(RGBA8, 50, 20, MANAGED)];
    CHECK(plain && [plain storageMode] == 0 && in, "managed, as new descriptors say, is shared");
    [plain release], [in release], [h release];
    [t release], [last release];
    /* a texture buffer: one line for the program, rows of 4096 for the GPU */
    id e = look(R8, 10000, 1, SHARED);
    [e setTextureType:MTLTextureTypeTextureBuffer], [e setUsage:3];
    t = [b newTextureWithDescriptor:e offset:64 bytesPerRow:10048];
    CHECK(t && of(t)->view.texels == 10000 && of(t)->layout.width == 4096 && of(t)->layout.height == 3 && of(t)->layout.row_bytes == 4096 && of(t)->writes, "texels");
    ((uint8_t *)[b contents])[64 + 9999] = 99;
    uint8_t byte = 0;
    [t getBytes:&byte bytesPerRow:1 fromRegion:region(9999, 0, 0, 1, 1, 1) mipmapLevel:0];
    CHECK(byte == 99, "the last texel is %u", byte);
    [t release];
    t = [dev newTextureWithDescriptor:e];
    CHECK(t && of(t)->resource.bytes >= 10000, "a texture buffer with its own memory");
    [t release], [b release];
}

/* ---- surfaces ---- */

static void surfaces(id dev) {
    IOSurfaceRef s = fake_surface_make('BGRA', &(struct fake_plane){50, 30, 4, 0, 0}, 1), odd = fake_surface_make('BGRA', &(struct fake_plane){50, 30, 4, 224, 0}, 1);
    const struct fake_plane two[2] = {{64, 32, 1, 0, 0}, {32, 16, 2, 0, 0}}, none[2] = {{0, 1, 4, 0, 0}, {64, 4096, 4, 0, 0}};
    IOSurfaceRef video = fake_surface_make('420v', two, 2), squeezed = fake_surface_make('&BGA', &(struct fake_plane){50, 30, 4, 0, 0}, 1), bare = fake_surface_make(0, none, 2);
    id d = look(BGRA8, 50, 30, SHARED), t = [dev newTextureWithDescriptor:d iosurface:s plane:0];
    CHECK(t && [t iosurface] == s && of(t)->resource.surface == IOSurfaceGetID(s) && of(t)->resource.cached && of(t)->resource.tracked && !of(t)->resource.writable && ![t isShareable], "over a surface");
    [d setUsage:MTLTextureUsageRenderTarget];
    id w = [dev newTextureWithDescriptor:d iosurface:s plane:0];
    CHECK(w && of(w)->resource.writable && of(w)->resource.handle != of(t)->resource.handle && of(w)->resource.root == of(t)->resource.root, "another right, the same root");
    [d setUsage:1];
    CHECK(![dev newTextureWithDescriptor:d iosurface:odd plane:0] && ![dev newTextureWithDescriptor:d iosurface:squeezed plane:0] && ![dev newTextureWithDescriptor:d iosurface:s plane:1] &&
          ![dev newTextureWithDescriptor:look(BGRA8, 51, 30, SHARED) iosurface:s plane:0] && ![dev newTextureWithDescriptor:look(BGRA8, 50, 31, SHARED) iosurface:s plane:0], "rows of 224 bytes, compressed, too large");
    CFRelease(s); /* the texture has it */
    CHECK(IOSurfaceGetWidth([t iosurface]) == 50, "the surface is still there");
    [t release], [w release];
    id y = [dev newTextureWithDescriptor:look(R8, 64, 32, SHARED) iosurface:video plane:0], uv = [dev newTextureWithDescriptor:look(30, 32, 16, SHARED) iosurface:video plane:1];
    CHECK(y && uv && [uv iosurfacePlane] == 1 && of(uv)->pixels == of(y)->pixels + 16384 && of(uv)->resource.handle == of(y)->resource.handle, "planes");
    [y release], [uv release];
    t = [dev newTextureWithDescriptor:look(RGBA8, 200, 200, PRIVATE) iosurface:bare plane:0];
    CHECK(t && of(t)->layout.tiled && [t isShareable], "a surface without rows has our own layout");
    CHECK(![dev newTextureWithDescriptor:look(RGBA8, 2000, 2000, PRIVATE) iosurface:bare plane:0], "larger than its surface");
    id b = [dev newBufferWithIOSurface:bare];
    CHECK(b && [b length] == IOSurfaceGetAllocSize(bare) && [b iosurface] == bare && [b astroResource]->root, "a buffer over a surface");
    [t release], [b release], CFRelease(odd), CFRelease(video), CFRelease(squeezed), CFRelease(bare);
}

/* ---- heaps ---- */

static id heap(id dev, NSUInteger size, NSInteger type, NSUInteger options) {
    id d = [[objc_getClass("MTLHeapDescriptor") new] autorelease];
    [d setSize:size], [d setResourceOptions:options], [d setType:type];
    return [dev newHeapWithDescriptor:d];
}
static void heaps(id dev) {
    id h = heap(dev, 100000, 0, SHARED);
    CHECK(h && [h size] >= 100000 && ![h usedSize] && [h maxAvailableSizeWithAlignment:256] == [h size] && [h hazardTrackingMode] == 1 && [h storageMode] == 0, "a heap");
    id a = [h newBufferWithLength:1000 options:0], b = [h newBufferWithLength:1000 options:0], t = [h newTextureWithDescriptor:look(RGBA8, 60, 60, SHARED)];
    CHECK(a && b && t && [a heap] == h && [h usedSize] >= 2000 + 60 * 60 * 4 && ![a doesAliasResource:b] && [a doesAliasResource:h], "in it");
    CHECK(![a astroResource]->tracked && [a astroResource]->root == [a astroResource] && [a astroResource]->handle == [h astroResource]->handle, "untracked");
    CHECK(![h newBufferWithLength:200000 options:0] && ![h newBufferWithLength:10 options:PRIVATE] && ![h newBufferWithLength:10 options:0 offset:0], "what doesn't fit");
    const uint64_t place = [a gpuAddress];
    ((char *)[a contents])[5] = 77;
    [a makeAliasable], [a makeAliasable];
    CHECK([a isAliasable] && ![b isAliasable], "aliasable");
    id c = [h newBufferWithLength:900 options:0];
    CHECK([c gpuAddress] == place && [c doesAliasResource:a] && ((char *)[c contents])[5] == 77, "the same bytes");
    [a release];
    id e = [h newBufferWithLength:900 options:0];
    CHECK(![e doesAliasResource:c], "a place given twice");
    void *const kept = g57m_keep([b astroResource]);
    const uint64_t of_b = [b gpuAddress];
    [b release];
    id f = [h newBufferWithLength:1000 options:0];
    CHECK([f gpuAddress] != of_b, "the GPU still has it");
    g57m_drop(kept), [f release];
    [c release], [e release], [t release];
    CHECK(![h usedSize] && [h maxAvailableSizeWithAlignment:1] == [h size], "%lu are left in use", [h usedSize]);
    a = [h newBufferWithLength:64 options:0];
    CHECK([h setPurgeableState:3] == 2 && [h setPurgeableState:2] == 3 && [a setPurgeableState:3] == 2 && [a setPurgeableState:1] == 2, "purgeable");
    [h release];
    CHECK([a contents] != NULL && [[a heap] size] >= 100000, "its heap stays");
    [a release];

    h = heap(dev, 65536, 1, PRIVATE | TRACKED);
    a = [h newBufferWithLength:1000 options:PRIVATE offset:1280], b = [h newBufferWithLength:1000 options:PRIVATE offset:2048], c = [h newBufferWithLength:1000 options:PRIVATE offset:8192];
    CHECK(a && b && c && [a heapOffset] == 1280 && [a gpuAddress] == [h gpuAddress] + 1280 && [a doesAliasResource:b] && ![a doesAliasResource:c], "placed");
    CHECK([a astroResource]->root == [h astroResource] && [a astroResource]->tracked, "what may overlap has one order");
    CHECK(![h newBufferWithLength:100 options:PRIVATE offset:65] && ![h newBufferWithLength:1000 options:PRIVATE offset:65536 - 512] && ![h newBufferWithLength:100 options:PRIVATE] && ![h newBufferWithLength:100 options:PRIVATE offset:~0ul - 127], "offsets");
    id z = look(DEPTH_STENCIL, 30, 30, PRIVATE);
    [z setUsage:5];
    t = [h newTextureWithDescriptor:z offset:16384];
    CHECK(t && of(t)->stencil_pixels > of(t)->pixels && of(t)->pixels == [h gpuAddress] + 16384, "a texture in its place");
    [a release], [b release], [c release], [t release], [h release];
    CHECK(!heap(dev, 0, 0, 0) && !heap(dev, 65536, 2, 0) && !heap(dev, 65536, 0, MEMORYLESS), "heaps that there are not");

    /* at random, against a plain map */
    h = heap(dev, 64 * 128, 0, SHARED);
    id have[20] = {nil};
    unsigned seed = 9;
    const uint64_t all = [h size], base = [h gpuAddress];
    uint8_t *const map = calloc(1, all / 128);
    for (unsigned i = 0; i < 20000; i++) {
        seed = seed * 1664525 + 1013904223;
        id *const x = &have[(seed >> 8) % 20];
        if (*x) { memset(map + ([*x gpuAddress] - base) / 128, 0, ([*x length] + 127) / 128), [*x release], *x = nil; continue; }
        const NSUInteger n = 1 + (seed >> 14) % 3000;
        NSUInteger most = 0;
        for (NSUInteger u = 0, run = 0; u < all / 128; u++) run = map[u] ? 0 : run + 1, most = run > most ? run : most;
        CHECK([h maxAvailableSizeWithAlignment:128] == most * 128, "%lu, not %lu", [h maxAvailableSizeWithAlignment:128], most * 128);
        *x = [h newBufferWithLength:n options:0];
        CHECK(!!*x == ((n + 127) / 128 <= most), "%lu bytes of %lu", n, most * 128);
        for (NSUInteger u = 0; *x && u < (n + 127) / 128; u++) CHECK(!map[([*x gpuAddress] - base) / 128 + u]++, "taken twice");
    }
    for (unsigned i = 0; i < 20; i++) [have[i] release];
    CHECK(![h usedSize] && [h maxAvailableSizeWithAlignment:0] == all, "all of it is free");
    [h release], free(map);
}

/* ---- residency sets ---- */

/* Something that commits its set once more while that asks how large it is, as another thread could */
@interface Meddler : NSObject { @public id set, more; }
@end
@implementation Meddler
- (NSUInteger)allocatedSize {
    const id s = set;
    set = nil;
    if (s) [s addAllocation:more], [s commit];
    return 0;
}
@end

static void residency(id dev) {
    id s = [dev newResidencySetWithDescriptor:[[objc_getClass("MTLResidencySetDescriptor") new] autorelease] error:NULL];
    CHECK(s && [s device] == dev && ![s allocationCount], "a set");
    enum { MANY = 300 };
    id b[MANY];
    for (unsigned i = 0; i < MANY; i++) b[i] = [dev newBufferWithLength:64 options:0];
    [s addAllocations:b count:MANY], [s addAllocation:b[3]];
    struct g57m_list *const before = [s astroList];
    CHECK([s allocationCount] == MANY && before->count == 0 && ![s allocatedSize], "not before a commit");
    [s commit];
    struct g57m_list *const first = [s astroList];
    CHECK(first->count == MANY && [s allocatedSize] == MANY * 128 && before->count == 0, "%u in the list, %lu bytes", first->count, [s allocatedSize]);
    for (unsigned i = 0; i < MANY; i += 2) [s removeAllocation:b[i]];
    bool right = true;
    for (unsigned i = 0; i < MANY; i++) right &= [s containsAllocation:b[i]] == (i % 2 == 1);
    CHECK(right && [s allocationCount] == MANY / 2 && [[s allAllocations] count] == MANY / 2 && first->count == MANY, "half of them");
    [s commit];
    struct g57m_list *const second = [s astroList];
    unsigned found = 0;
    for (unsigned i = 0; i < second->count; i++) for (unsigned k = 1; k < MANY; k += 2) found += second->resource[i] == [b[k] astroResource];
    CHECK(found == MANY / 2, "%u of the other half", found);
    for (unsigned i = 0; i < MANY; i++) [b[i] release];
    CHECK([s containsAllocation:b[1]] && first->resource[0]->gpu, "the set keeps them, and the list what it has");
    [s removeAllAllocations], [s requestResidency];
    CHECK(![s allocationCount] && ![s containsAllocation:b[1]], "empty");
    Meddler *const m = [[Meddler new] autorelease];
    m->set = s, m->more = [[dev newBufferWithLength:64 options:0] autorelease];
    [s addAllocation:m], [s commit];
    struct g57m_list *const last = [s astroList];
    CHECK(last->count == 1 && [s allocatedSize] == 128, "a commit that began earlier took the place of a later one");
    [s removeAllAllocations], g57m_drop(last);
    g57m_drop(before), g57m_drop(first), g57m_drop(second), [s release];
}

/* ---- samplers and argument buffers ---- */

/* A struct as Metal describes it */
@interface TestType : NSObject {
@public
    NSArray *members;
    NSUInteger offset, dataType, argumentIndex, arrayLength, elementType, stride, argumentIndexStride;
    TestType *structType, *arrayType, *pointerType, *elementStructType, *elementArrayType;
}
@end
@implementation TestType
#define GET(type, name) - (type)name { return name; }
GET(NSArray *, members) GET(NSUInteger, offset) GET(NSUInteger, dataType) GET(NSUInteger, argumentIndex) GET(NSUInteger, arrayLength) GET(NSUInteger, elementType) GET(NSUInteger, stride)
GET(NSUInteger, argumentIndexStride) GET(id, structType) GET(id, arrayType) GET(id, pointerType) GET(id, elementStructType) GET(id, elementArrayType)
- (BOOL)elementIsArgumentBuffer { return elementStructType != nil; }
@end
static TestType *member(NSUInteger type, NSUInteger offset, NSUInteger index) {
    TestType *const t = [[TestType new] autorelease];
    return t->dataType = type, t->offset = offset, t->argumentIndex = index, t;
}
static TestType *structure(const id *m, NSUInteger n) {
    TestType *const t = [[TestType new] autorelease];
    return t->dataType = 1, t->members = [NSArray arrayWithObjects:m count:n], t;
}
static void arguments(id dev) {
    id d = [[objc_getClass("MTLSamplerDescriptor") new] autorelease];
    id s = [dev newSamplerStateWithDescriptor:d], same = [dev newSamplerStateWithDescriptor:d];
    CHECK(s && [s gpuResourceID]._impl == [same gpuResourceID]._impl && [s gpuResourceID]._impl == [s astroSampler]->handle && [s device] == dev, "a sampler");
    [d setMinFilter:1];
    id other = [dev newSamplerStateWithDescriptor:d];
    CHECK([other gpuResourceID]._impl != [s gpuResourceID]._impl, "another one");
    [d setReductionMode:1];
    CHECK(![dev newSamplerStateWithDescriptor:d], "a minimum");
    [d setReductionMode:0], [d setMinFilter:2];
    CHECK(![dev newSamplerStateWithDescriptor:d] && ![dev newSamplerStateWithDescriptor:nil], "no such filter");

    /* struct inner { float3 colour; texture }, struct { buffer; float2; texture t[3]; inner i[2]; argument buffer -> { sampler }; char } */
    TestType *const inner = structure((id[]){member(5, 0, 0), member(58, 16, 1)}, 2), *const behind = structure((id[]){member(59, 0, 0)}, 1);
    TestType *const textures = [[TestType new] autorelease], *const inners = [[TestType new] autorelease], *const to = [[TestType new] autorelease];
    textures->elementType = 58, textures->arrayLength = 3, textures->stride = 8, textures->argumentIndexStride = 1;
    inners->elementType = 1, inners->elementStructType = inner, inners->arrayLength = 2, inners->stride = 32, inners->argumentIndexStride = 2;
    to->elementStructType = behind;
    TestType *const m[] = {member(60, 0, 0), member(4, 8, 1), member(2, 16, 2), member(2, 48, 5), member(60, 112, 9), member(45, 120, 10)};
    m[2]->arrayType = textures, m[3]->arrayType = inners, m[4]->pointerType = to;
    TestType *const type = structure((const id *)m, 6);
    id layout = [dev newIndirectArgumentBufferLayoutWithStructType:type];
    [layout setStructType:type withDevice:dev];
    CHECK([layout encodedLength] == 128 && [layout alignment] == 16, "%lu bytes, aligned to %lu", [layout encodedLength], [layout alignment]);
    static const NSUInteger offsets[] = {0, 8, 16, 24, 32, 48, 64, 80, 96, 112, 120};
    for (unsigned i = 0; i < 11; i++) CHECK([layout constantOffsetAtIndex:i] == offsets[i], "index %u at %lu", i, [layout constantOffsetAtIndex:i]);
    id e = [dev newArgumentEncoderWithLayout:layout];
    id b = [dev newBufferWithLength:1024 options:SHARED], t = [dev newTextureWithDescriptor:look(RGBA8, 4, 4, PRIVATE)], hidden = [dev newBufferWithLength:1024 options:PRIVATE];
    const uint64_t *const at = [b contents];
    [e setBuffer:b offset:0 atIndex:0], [e setArgumentBuffer:hidden offset:0], [e setBuffer:b offset:0 atIndex:0], [e setArgumentBuffer:b offset:1000], [e setBuffer:b offset:0 atIndex:0];
    bool clear = true;
    for (unsigned i = 0; i < 128; i++) clear &= !at[i];
    CHECK(clear && ![e constantDataAtIndex:1], "written without an argument buffer");
    [e setArgumentBuffer:b startOffset:0 arrayElement:1];
    CHECK([e encodedLength] == 128, "length");
    [e setBuffer:b offset:12 atIndex:0], [e setTextures:(const id[]){t, nil, t} withRange:range(2, 3)], [e setTexture:t atIndex:8], [e setBuffer:nil offset:5 atIndex:9];
    *(float *)[e constantDataAtIndex:7] = 2.5f;
    const uint64_t handle = of(t)->handle;
    CHECK(at[16] == [b gpuAddress] + 12 && at[18] == handle && at[19] == 0 && at[20] == handle && at[28] == handle && at[30] == MALI_NULL_ADDRESS && *(const float *)&at[26] == 2.5f && !at[0], "what shaders will read");
    [e setSamplerState:s atIndex:2], [e setTexture:t atIndex:0], [e setTexture:t atIndex:11];
    CHECK(at[18] == handle && at[16] == [b gpuAddress] + 12 && !at[32], "another kind, or behind the end");
    id n = [e newArgumentEncoderForBufferAtIndex:9];
    CHECK(n && [n encodedLength] == 8 && ![e newArgumentEncoderForBufferAtIndex:0], "an argument buffer behind a pointer");
    [n setArgumentBuffer:b offset:512], [n setSamplerState:s atIndex:0];
    CHECK(at[64] == [s astroSampler]->handle, "its sampler");
    TestType *const wide = [[TestType new] autorelease];
    wide->elementType = 33, wide->arrayLength = 3, wide->stride = 24, wide->argumentIndexStride = 2;
    TestType *const w = member(2, 8, 1);
    w->arrayType = wide;
    TestType *const sparse = structure((const id *)&w, 1);
    id other_layout = [dev newIndirectArgumentBufferLayoutWithStructType:sparse];
    [other_layout setStructType:sparse withDevice:dev];
    CHECK([other_layout constantOffsetAtIndex:1] == 8 && [other_layout constantOffsetAtIndex:3] == 32 && [other_layout constantOffsetAtIndex:5] == 56 && [other_layout constantOffsetAtIndex:2] == ~0ul &&
          [other_layout constantOffsetAtIndex:7] == ~0ul && [other_layout constantOffsetAtIndex:0] == ~0ul && [other_layout encodedLength] == 60, "an array with a step of 2");
    [other_layout release];
    [n release], [e release], [layout release], [b release], [hidden release], [t release], [s release], [same release], [other release];
}

/* ---- threads ---- */

struct shared { id dev, texture, heap, set; IOSurfaceRef surface; unsigned seed; };
static void *work(void *of_all) {
    struct shared x = *(struct shared *)of_all;
    for (unsigned i = 0; i < 400; i++) {
        void *const pool = objc_autoreleasePoolPush();
        const unsigned n = (x.seed = x.seed * 1664525 + 1013904223) >> 8;
        id b = [x.dev newBufferWithLength:1 + n % 5000 options:n % 3 == 2 ? PRIVATE : n % 3], v = [x.texture newTextureViewWithPixelFormat:n % 2 ? SRGB : BGRA8];
        id h = [x.heap newBufferWithLength:1 + n % 900 options:0], t = [x.dev newTextureWithDescriptor:look(BGRA8, 50, 30, SHARED) iosurface:x.surface plane:0];
        CHECK(b && v && t && [t astroResource]->surface, "from thread to thread");
        if (h) memset([h contents], (int)x.seed, [h length]);
        [x.set addAllocation:b], [x.set addAllocation:v], [x.set commit];
        struct g57m_list *const l = [x.set astroList];
        bool right = true;
        for (unsigned k = 0; k < l->count; k++) right &= l->resource[k]->gpu != 0;
        CHECK(right, "the list");
        g57m_drop(l), [x.set removeAllocation:b], [x.set removeAllocation:v];
        [b release], [v release], [h release], [t release];
        objc_autoreleasePoolPop(pool);
    }
    return NULL;
}
static void threads(id dev) {
    struct shared x = {dev, [dev newTextureWithDescriptor:look(RGBA8, 64, 64, PRIVATE)], heap(dev, 4096, 0, SHARED),
                       [dev newResidencySetWithDescriptor:[[objc_getClass("MTLResidencySetDescriptor") new] autorelease] error:NULL], fake_surface_make('BGRA', &(struct fake_plane){50, 30, 4, 0, 0}, 1), 0};
    pthread_t t[6];
    struct shared each[6];
    for (unsigned i = 0; i < 6; i++) each[i] = x, each[i].seed = i * 77 + 1, pthread_create(&t[i], NULL, work, &each[i]);
    for (unsigned i = 0; i < 6; i++) pthread_join(t[i], NULL);
    CHECK(![x.set allocationCount] && ![x.heap usedSize], "left over");
    [x.texture release], [x.heap release], [x.set release], CFRelease(x.surface);
}

int main(void) {
    static void (*const parts[])(id) = {buffers, no_copy, textures, stencils, views, in_buffers, surfaces, heaps, residency, arguments, threads};
    void *const all = pool_begin();
    AstroG57Device *const dev = [[AstroG57Device alloc] initWithAcceleratorPort:0];
    CHECK(dev != nil, "no device");
    for (unsigned i = 0; i < sizeof(parts) / sizeof(*parts) && dev; i++) {
        void *const pool = pool_begin();
        parts[i](dev);
        objc_autoreleasePoolPop(pool), fake_idle();
        CHECK(fake_living("AstroG57") <= 2, "part %u leaves %u objects", i, fake_living("AstroG57") - 2); /* the device and its architecture */
    }
    objc_autoreleasePoolPop(all), fake_idle(), [dev release], fake_idle();
    CHECK(!fake_living("AstroG57") && !fake_living("FakeSurface"), "%u objects are left", fake_living("AstroG57"));
    fake_print_living("AstroG57");
    return check_end("buffers, textures, heaps, sets and arguments");
}
