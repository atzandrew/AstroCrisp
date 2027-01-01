/* SPDX-License-Identifier: MIT */
/* Textures: with memory of their own, in a buffer, over a surface, and views of them */
#include <string.h>

#include "classes.h"

static uint32_t small(NSUInteger n) { return n > UINT32_MAX ? UINT32_MAX : (uint32_t)n; } /* too much stays too much */

static void look_at(struct g57m_look *l, id d) {
    const MTLTextureSwizzleChannels s = [d swizzle];
    *l = (struct g57m_look){.format = small([d pixelFormat]), .type = small([d textureType]), .levels = small([d mipmapLevelCount]), .samples = small([d sampleCount]),
        .slices = small([d arrayLength]), .usage = small([d usage]), .width = [d width], .height = [d height], .depth = [d depth],
        .swizzle = {s.red, s.green, s.blue, s.alpha}, .memoryless = ASTRO_STORAGE_MODE([d resourceOptions]) == MTLStorageModeMemoryless};
}
AstroG57Texture *astro_texture_make(id device, id heap, id d, const struct g57m_want *w, uint64_t row_bytes) {
    struct g57m_look l;
    struct g57m_plan p;
    look_at(&l, d);
    l.row_bytes = row_bytes;
    const char *const why = g57m_plan(astro_device(device), &l, &p);
    if (why) return astro_refuse("a texture", why), nil;
    struct g57m_image *const c = g57m_image_make(astro_device(device), w, &p, l.format);
    if (!c) return astro_refuse("a texture", w->heap || w->under ? "it doesn't fit there" : "no memory"), nil;
    AstroG57Texture *const t = [[AstroG57Texture alloc] initWithDevice:device heap:heap options:[d resourceOptions] resource:&c->texture.resource from:&c->from];
    if (t) t->look = l, t->optimized = [d allowGPUOptimizedContents];
    return t;
}

@implementation AstroG57Texture
static struct g57m_texture *image(AstroG57Texture *t) { return (struct g57m_texture *)t->resource; }
- (void)dealloc {
    if (surface) CFRelease(surface);
    [parent release], [buffer release];
    [super dealloc];
}
/* ---- what it is ---- */
- (NSUInteger)textureType { return look.type; }
- (NSUInteger)pixelFormat { return look.format; }
- (NSUInteger)width { return look.width; }
- (NSUInteger)height { return look.height; }
- (NSUInteger)depth { return look.depth; }
- (NSUInteger)mipmapLevelCount { return look.levels; }
- (NSUInteger)sampleCount { return look.samples; }
- (NSUInteger)arrayLength { return look.slices; }
- (NSUInteger)numFaces { return look.type == MTLTextureTypeCube || look.type == MTLTextureTypeCubeArray ? 6 : 1; }
- (NSUInteger)usage { return look.usage; }
- (MTLTextureSwizzleChannels)swizzle { return (MTLTextureSwizzleChannels){look.swizzle[0], look.swizzle[1], look.swizzle[2], look.swizzle[3]}; }
- (uint32_t)swizzleKey { return look.swizzle[0] | (uint32_t)look.swizzle[1] << 8 | (uint32_t)look.swizzle[2] << 16 | (uint32_t)look.swizzle[3] << 24; }
- (float)minLOD { return image(self)->view.min_lod; }
- (BOOL)allowGPUOptimizedContents { return optimized; }
- (BOOL)isFramebufferOnly { return NO; }
- (BOOL)isDrawable { return NO; }
- (BOOL)isCompressed { return NO; } /* Apple's lossless compression, which this GPU doesn't know */
- (NSUInteger)rotation { return 0; }
- (MTLResourceID)gpuResourceID { return (MTLResourceID){image(self)->handle}; }
- (uint64_t)gpuHandle { return image(self)->handle; }
- (void)didModifyData {}
/* ---- where it is ---- */
- (id)parentTexture { return parent; }
- (NSUInteger)parentRelativeLevel { return first_level; }
- (NSUInteger)parentRelativeSlice { return first_slice; }
- (id)rootResource { return parent ? (id)parent : buffer; }
- (id)buffer { return buffer; }
- (NSUInteger)bufferOffset { return buffer_offset; }
- (NSUInteger)bufferBytesPerRow { return buffer_row; }
- (IOSurfaceRef)iosurface { return surface; }
- (NSUInteger)iosurfacePlane { return plane; }
- (BOOL)isShareable { return shared; }
- (id)newSharedTextureHandle { return shared && !parent ? [[objc_getClass("MTLSharedTextureHandle") alloc] initWithIOSurface:surface label:[self label]] : nil; }
/* ---- views ---- */
static id view(AstroG57Texture *t, NSUInteger format, NSUInteger type, NSRange levels, NSRange slices, MTLTextureSwizzleChannels s, float min_lod) {
    const uint8_t swizzle[4] = {s.red, s.green, s.blue, s.alpha};
    struct g57m_image *const of = (struct g57m_image *)t->resource;
    struct g57m_plan p;
    const char *const why = g57m_plan_view(of, &t->look, small(format), small(type), (struct g57m_range){levels.location, levels.length},
                                           (struct g57m_range){slices.location, slices.length}, swizzle, min_lod, &p);
    if (why) return astro_refuse("a view of a texture", why), nil;
    struct g57m_image *const c = g57m_image_view(of, &p, small(format));
    AstroG57Texture *const v = c ? [[AstroG57Texture alloc] initWithDevice:t->device heap:t->heap options:t->options resource:&c->texture.resource from:&c->from] : nil;
    if (!v) return nil;
    v->look = t->look, v->look.format = small(format), v->look.type = small(type), v->look.levels = small(levels.length);
    v->look.slices = type == MTLTextureTypeCube ? 1 : small(type == MTLTextureTypeCubeArray ? slices.length / 6 : slices.length);
    memcpy(v->look.swizzle, swizzle, 4);
#define LEVEL(n) ((n) >> levels.location ? (n) >> levels.location : 1)
    v->look.width = LEVEL(t->look.width), v->look.height = LEVEL(t->look.height), v->look.depth = LEVEL(t->look.depth);
#undef LEVEL
    v->parent = [t retain], v->first_level = levels.location, v->first_slice = slices.location, v->optimized = t->optimized;
    v->buffer = [t->buffer retain], v->buffer_offset = t->buffer_offset, v->buffer_row = t->buffer_row;
    if (t->surface) v->surface = (IOSurfaceRef)CFRetain(t->surface), v->plane = t->plane, v->shared = t->shared;
    return v;
}
/* Without a swizzle a view has the texture's; a new one takes its place */
- (id)newTextureViewWithPixelFormat:(NSUInteger)f {
    return view(self, f, look.type, (NSRange){0, look.levels}, (NSRange){0, image(self)->view.layers}, [self swizzle], [self minLOD]);
}
- (id)newTextureViewWithPixelFormat:(NSUInteger)f textureType:(NSUInteger)type levels:(NSRange)l slices:(NSRange)s { return view(self, f, type, l, s, [self swizzle], 0); }
- (id)newTextureViewWithPixelFormat:(NSUInteger)f textureType:(NSUInteger)type levels:(NSRange)l slices:(NSRange)s swizzle:(MTLTextureSwizzleChannels)w { return view(self, f, type, l, s, w, 0); }
- (id)newTextureViewWithDescriptor:(id)d {
    return d ? view(self, [d pixelFormat], [d textureType], [d levelRange], [d sliceRange], [d swizzle], [d minLOD]) : nil;
}
/* ---- the CPU ---- */
static void copy(AstroG57Texture *t, bool store, MTLRegion r, NSUInteger level, NSUInteger slice, void *bytes, NSUInteger row, NSUInteger image_bytes) {
    const struct g57m_box b = {r.origin.x, r.origin.y, r.origin.z, r.size.width, r.size.height, r.size.depth};
    const char *const why = g57m_image_copy((struct g57m_image *)t->resource, store, &b, level, slice, bytes, row, image_bytes);
    if (why) astro_refuse(store ? "replaceRegion" : "getBytes", why);
}
- (void)getBytes:(void *)b bytesPerRow:(NSUInteger)row bytesPerImage:(NSUInteger)i fromRegion:(MTLRegion)r mipmapLevel:(NSUInteger)l slice:(NSUInteger)s { copy(self, false, r, l, s, b, row, i); }
- (void)getBytes:(void *)b bytesPerRow:(NSUInteger)row fromRegion:(MTLRegion)r mipmapLevel:(NSUInteger)l { copy(self, false, r, l, 0, b, row, 0); }
- (void)replaceRegion:(MTLRegion)r mipmapLevel:(NSUInteger)l slice:(NSUInteger)s withBytes:(const void *)b bytesPerRow:(NSUInteger)row bytesPerImage:(NSUInteger)i {
    copy(self, true, r, l, s, (void *)(uintptr_t)b, row, i);
}
- (void)replaceRegion:(MTLRegion)r mipmapLevel:(NSUInteger)l withBytes:(const void *)b bytesPerRow:(NSUInteger)row { copy(self, true, r, l, 0, (void *)(uintptr_t)b, row, 0); }
@end

@implementation AstroG57Device (AstroTextures)
- (id)newTextureWithDescriptor:(id)d {
    struct g57m_want w = {0};
    if (!d) return nil;
    const NSUInteger o = [d resourceOptions];
    if (ASTRO_STORAGE_MODE(o) != MTLStorageModeMemoryless && !astro_want(&w, o)) return astro_refuse("a texture", "there is no such memory"), nil;
    return astro_texture_make(self, nil, d, &w, 0);
}
- (id)newTextureWithDescriptor:(id)d iosurface:(IOSurfaceRef)s plane:(NSUInteger)p {
    static const char what[] = "a texture over a surface";
    if (!d || !s) return nil;
    const size_t planes = IOSurfaceGetPlaneCount(s), all = IOSurfaceGetAllocSize(s);
    if (p >= (planes ? planes : 1)) return astro_refuse(what, "the surface has no such plane"), nil;
    const uint32_t kind = IOSurfaceGetPixelFormat(s) >> 24;
    if (kind == '&' || kind == '-' || kind == '|' || kind == '/') return astro_refuse(what, "its pixels are compressed in Apple's way, which this GPU doesn't know"), nil;
    if (ASTRO_STORAGE_MODE([d resourceOptions]) == MTLStorageModeMemoryless) return astro_refuse(what, "it can't be memoryless"), nil;
    /* One without rows was made by Metal for a shared texture, and only has a size: then the layout is ours, the same in every program */
    const size_t row = planes ? IOSurfaceGetBytesPerRowOfPlane(s, p) : IOSurfaceGetBytesPerRow(s);
    uint64_t offset = 0;
    if (row) {
        const size_t width = planes ? IOSurfaceGetWidthOfPlane(s, p) : IOSurfaceGetWidth(s), height = planes ? IOSurfaceGetHeightOfPlane(s, p) : IOSurfaceGetHeight(s);
        if ([d width] > width || [d height] > height) return astro_refuse(what, "it is larger than the surface"), nil;
        if (planes) offset = (uint64_t)((uint8_t *)IOSurfaceGetBaseAddressOfPlane(s, p) - (uint8_t *)IOSurfaceGetBaseAddress(s));
        if (offset % G57M_ROW_ALIGN || offset >= all) return astro_refuse(what, "the plane has to begin at a multiple of 64 bytes"), nil;
        if (row % G57M_ROW_ALIGN) return astro_refuse(what, "the GPU needs rows that are a multiple of 64 bytes, and this surface has others"), nil;
    }
    const NSUInteger usage = [d usage];
    const bool any = !(usage & (MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget));
    struct g57m_resource *m = g57m_take_surface(&g57, IOSurfaceGetID(s), all, any || usage & (MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget));
    if (!m && any) m = g57m_take_surface(&g57, IOSurfaceGetID(s), all, false);
    if (!m) return astro_refuse(what, "the program may not use the surface in this way, or there is no memory"), nil;
    const struct g57m_want w = {.offset = offset, .under = m};
    AstroG57Texture *const t = astro_texture_make(self, nil, d, &w, row);
    g57m_drop(m); /* the texture keeps it */
    if (t) t->surface = (IOSurfaceRef)CFRetain(s), t->plane = p, t->shared = !row;
    return t;
}
- (id)newTextureWithDescriptor:(id)d iosurface:(IOSurfaceRef)s plane:(NSUInteger)p slice:(NSUInteger)slice {
    return slice ? (astro_refuse("a texture over a surface", "a surface has no slices here"), nil) : [self newTextureWithDescriptor:d iosurface:s plane:p];
}
/* It comes without a length of rows */
- (id)newTextureWithBytesNoCopy:(void *)b length:(NSUInteger)n descriptor:(id)d deallocator:(void (^)(void *, NSUInteger))e {
    return astro_refuse("a texture over a program's memory", "make a buffer there, and a texture in it"), nil;
}
- (MTLSizeAndAlign)heapTextureSizeAndAlignWithDescriptor:(id)d {
    struct g57m_look l;
    struct g57m_plan p;
    if (!d) return (MTLSizeAndAlign){0, 0};
    look_at(&l, d);
    const char *const why = g57m_plan(&g57, &l, &p);
    if (why) return astro_refuse("the size of a texture", why), (MTLSizeAndAlign){0, 0};
    return (MTLSizeAndAlign){l.memoryless ? 0 : (p.bytes + G57M_HEAP_ALIGN - 1) & -(NSUInteger)G57M_HEAP_ALIGN, G57M_HEAP_ALIGN};
}
- (NSUInteger)minimumLinearTextureAlignmentForPixelFormat:(NSUInteger)f { return G57M_ROW_ALIGN; }
@end
