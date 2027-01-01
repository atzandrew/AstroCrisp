/* SPDX-License-Identifier: MIT */
/* encoders/blit.m between Metal's calls and mali_blit.c: that levels, slices, views, planes and sizes get there as they are meant, and that what Metal does not
 * allow fails. Nothing executes jobs here. So whatever mali_blit.c has taken and recorded is also done at once by the CPU, with the model of copies_cases.h
 * (copies_cpu.c compares the real kernels with that one), and the textures are then read by getBytes. */
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wshift-count-overflow"
#define mali_blit_fill real_fill
#define mali_blit_bytes real_bytes
#define mali_blit_texels real_texels
#define mali_blit_mipmaps real_mipmaps
#include "../../native/mali_blit.c"
#undef mali_blit_fill
#undef mali_blit_bytes
#undef mali_blit_texels
#undef mali_blit_mipmaps
enum mali_blit_result mali_blit_fill(struct mali_blit *b, const struct mali_blit_memory *to, uint8_t value);
enum mali_blit_result mali_blit_bytes(struct mali_blit *b, const struct mali_blit_memory *to, const struct mali_blit_memory *from);
enum mali_blit_result mali_blit_texels(struct mali_blit *b, const struct mali_blit_side *to, const struct mali_blit_side *from, const uint32_t size[3]);
enum mali_blit_result mali_blit_mipmaps(struct mali_blit *b, const struct mali_blit_memory *m, const struct mali_texture *t, const struct mali_view *v);
#define less model_less
#include "copies_cases.h"
#undef less
static void finish(void) {}

#include "check.h"
#include "fake.h"
#include "g57m_objc.h"
#include "program.h"

@interface NSObject (Copies)
- (void)fillBuffer:(id)b range:(NSRange)range value:(uint8_t)value;
- (void)copyFromBuffer:(id)a sourceOffset:(NSUInteger)ao toBuffer:(id)b destinationOffset:(NSUInteger)bo size:(NSUInteger)size;
- (void)copyFromBuffer:(id)b sourceOffset:(NSUInteger)o sourceBytesPerRow:(NSUInteger)r sourceBytesPerImage:(NSUInteger)i sourceSize:(MTLSize)s toTexture:(id)t
      destinationSlice:(NSUInteger)l destinationLevel:(NSUInteger)v destinationOrigin:(MTLOrigin)g;
- (void)copyFromBuffer:(id)b sourceOffset:(NSUInteger)o sourceBytesPerRow:(NSUInteger)r sourceBytesPerImage:(NSUInteger)i sourceSize:(MTLSize)s toTexture:(id)t
      destinationSlice:(NSUInteger)l destinationLevel:(NSUInteger)v destinationOrigin:(MTLOrigin)g options:(NSUInteger)p;
- (void)copyFromTexture:(id)t sourceSlice:(NSUInteger)l sourceLevel:(NSUInteger)v sourceOrigin:(MTLOrigin)g sourceSize:(MTLSize)s toBuffer:(id)b
      destinationOffset:(NSUInteger)o destinationBytesPerRow:(NSUInteger)r destinationBytesPerImage:(NSUInteger)i;
- (void)copyFromTexture:(id)t sourceSlice:(NSUInteger)l sourceLevel:(NSUInteger)v sourceOrigin:(MTLOrigin)g sourceSize:(MTLSize)s toBuffer:(id)b
      destinationOffset:(NSUInteger)o destinationBytesPerRow:(NSUInteger)r destinationBytesPerImage:(NSUInteger)i options:(NSUInteger)p;
- (void)copyFromTexture:(id)t sourceSlice:(NSUInteger)l sourceLevel:(NSUInteger)v sourceOrigin:(MTLOrigin)g sourceSize:(MTLSize)s toTexture:(id)b
       destinationSlice:(NSUInteger)m destinationLevel:(NSUInteger)w destinationOrigin:(MTLOrigin)h;
- (void)copyFromTexture:(id)t sourceSlice:(NSUInteger)l sourceLevel:(NSUInteger)v toTexture:(id)b destinationSlice:(NSUInteger)m destinationLevel:(NSUInteger)w
             sliceCount:(NSUInteger)n levelCount:(NSUInteger)k;
- (void)copyFromTexture:(id)t toTexture:(id)b;
- (void)generateMipmapsForTexture:(id)t;
- (void)synchronizeResource:(id)r;
- (void)synchronizeTexture:(id)t slice:(NSUInteger)s level:(NSUInteger)l;
- (void)optimizeContentsForGPUAccess:(id)t;
- (void)optimizeContentsForGPUAccess:(id)t slice:(NSUInteger)s level:(NSUInteger)l;
- (void)optimizeContentsForCPUAccess:(id)t;
- (void)optimizeContentsForCPUAccess:(id)t slice:(NSUInteger)s level:(NSUInteger)l;
- (id)blitCommandEncoderWithDescriptor:(id)d;
- (id)newTextureViewWithPixelFormat:(NSUInteger)f textureType:(NSUInteger)t levels:(NSRange)l slices:(NSRange)s;
- (void)replaceRegion:(MTLRegion)r mipmapLevel:(NSUInteger)l slice:(NSUInteger)s withBytes:(const void *)b bytesPerRow:(NSUInteger)w bytesPerImage:(NSUInteger)i;
- (void)getBytes:(void *)b bytesPerRow:(NSUInteger)w bytesPerImage:(NSUInteger)i fromRegion:(MTLRegion)r mipmapLevel:(NSUInteger)l slice:(NSUInteger)s;
- (void)setTextureType:(NSUInteger)v;
- (void)setPixelFormat:(NSUInteger)v;
- (void)setWidth:(NSUInteger)v;
- (void)setHeight:(NSUInteger)v;
- (void)setDepth:(NSUInteger)v;
- (void)setArrayLength:(NSUInteger)v;
- (void)setSampleCount:(NSUInteger)v;
- (void)setMipmapLevelCount:(NSUInteger)v;
- (void)setUsage:(NSUInteger)v;
- (void)setStorageMode:(NSUInteger)v;
@end

/* ---- the CPU in place of the GPU ---- */

static const struct g57m_resource *known[64];
static unsigned knowns, taken;
static uint8_t *cpu(uint64_t gpu, uint64_t bytes) {
    for (unsigned i = 0; i < knowns; i++)
        if (known[i]->cpu && gpu >= known[i]->gpu && gpu + bytes <= known[i]->gpu + known[i]->bytes) return (uint8_t *)known[i]->cpu + (gpu - known[i]->gpu);
    CHECK(false, "a copy at %#llx + %#llx is in no resource of the test", (unsigned long long)gpu, (unsigned long long)bytes);
    return NULL;
}
static id know(id r) { /* gives it back */
    CHECK(r, "there is no resource");
    if (r) known[knowns++] = [r astroResource];
    return r;
}
enum mali_blit_result mali_blit_fill(struct mali_blit *b, const struct mali_blit_memory *to, uint8_t value) {
    const enum mali_blit_result r = real_fill(b, to, value);
    uint8_t *const p = r ? NULL : cpu(to->gpu, to->bytes);
    if (p) memset(p, value, to->bytes), taken++;
    return r;
}
enum mali_blit_result mali_blit_bytes(struct mali_blit *b, const struct mali_blit_memory *to, const struct mali_blit_memory *from) {
    const enum mali_blit_result r = real_bytes(b, to, from);
    uint8_t *const p = r ? NULL : cpu(to->gpu, to->bytes), *const q = r ? NULL : cpu(from->gpu, to->bytes);
    if (p && q) memmove(p, q, to->bytes), taken++;
    return r;
}
enum mali_blit_result mali_blit_texels(struct mali_blit *b, const struct mali_blit_side *to, const struct mali_blit_side *from, const uint32_t size[3]) {
    const enum mali_blit_result r = real_texels(b, to, from, size);
    if (r) return r;
    taken++;
    const enum pipe_format f = (to->texture ? to->texture : from->texture)->format;
    const uint32_t row = DIV_ROUND_UP(size[0], util_format_get_blockwidth(f)) * util_format_get_blocksize(f), down = DIV_ROUND_UP(size[1], util_format_get_blockheight(f));
    uint8_t *const rows = malloc((uint64_t)row * down);
    for (uint32_t z = 0; z < size[2]; z++)
        for (int store = 0; store < 2; store++) {
            const struct mali_blit_side *const s = store ? to : from;
            if (s->texture) {
                struct mali_place place[16];
                uint8_t *const p = cpu(s->memory.gpu, mali_texture_layout(s->texture, place));
                if (p) move_rows(s->texture, p, s->level, s->origin[2] + z, 0, s->origin[0], s->origin[1], size[0], size[1], rows, row, store);
            } else for (uint32_t y = 0; y < down; y++) {
                uint8_t *const p = cpu(s->memory.gpu + z * s->image_bytes + y * s->row_bytes, row);
                if (p) store ? memcpy(p, rows + y * row, row) : memcpy(rows + y * row, p, row);
            }
        }
    return free(rows), r;
}
static struct mali_view seen; /* of the last mipmaps */
enum mali_blit_result mali_blit_mipmaps(struct mali_blit *b, const struct mali_blit_memory *m, const struct mali_texture *t, const struct mali_view *v) {
    const enum mali_blit_result r = real_mipmaps(b, m, t, v);
    if (!r) seen = *v, taken++;
    return r;
}

/* ---- the test ---- */

static id device, queue;
typedef struct { NSUInteger type, format, w, h, d, layers, levels; } kind;
static id texture(kind k, NSUInteger samples, NSUInteger storage) {
    id d = [[objc_getClass("MTLTextureDescriptor") new] autorelease];
    [d setTextureType:k.type], [d setPixelFormat:k.format], [d setWidth:k.w], [d setHeight:k.h], [d setDepth:k.d], [d setArrayLength:k.layers], [d setMipmapLevelCount:k.levels];
    [d setSampleCount:samples], [d setUsage:MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView], [d setStorageMode:storage];
    return know([[device newTextureWithDescriptor:d] autorelease]);
}
static id buffer(NSUInteger n) { return know([[device newBufferWithLength:n options:0] autorelease]); }
static id commands, encoder;
static void begin(void) { commands = [queue commandBuffer], encoder = [commands blitCommandEncoder], taken = 0, CHECK(encoder, "no encoder"); }
/* 'works': whether it has to */
static void end(const char *name, bool works) {
    [encoder endEncoding], [commands commit], [commands waitUntilCompleted];
    CHECK(([commands status] == 4) == works, "%s: status %lu, %s", name, [commands status], [[[commands error] localizedDescription] UTF8String]);
    CHECK(([commands error] == nil) == works, "%s: the error", name);
}
static MTLOrigin from(NSUInteger x, NSUInteger y, NSUInteger z) { return (MTLOrigin){x, y, z}; }
static MTLSize size3(NSUInteger w, NSUInteger h, NSUInteger d) { return (MTLSize){w, h, d}; }
static uint32_t min_level(uint32_t n, unsigned level) { return n >> level ? n >> level : 1; }
static void random_bytes(void *to, size_t n) { for (size_t i = 0; i < n; i++) ((uint8_t *)to)[i] = (uint8_t)rnd(256); }

static void buffers(void) {
    id a = buffer(4000), b = buffer(4000);
    static uint8_t want[4000];
    random_bytes([a contents], 4000), random_bytes([b contents], 4000), memcpy(want, [b contents], 4000);
    begin();
    [encoder fillBuffer:b range:(NSRange){3, 70} value:0xab], memset(want + 3, 0xab, 70);
    [encoder copyFromBuffer:a sourceOffset:101 toBuffer:b destinationOffset:1002 size:2998], memcpy(want + 1002, (uint8_t *)[a contents] + 101, 2998);
    [encoder fillBuffer:b range:(NSRange){4000, 0} value:1];
    [encoder synchronizeResource:b];
    end("buffers", true);
    CHECK(!memcmp([b contents], want, 4000) && taken == 2, "buffers are not what they should be");
    const struct { const char *name; id a, b; NSUInteger from, to, size; } BAD[] = {
        {"beyond the source", a, b, 3000, 0, 1001}, {"beyond the target", a, b, 0, 3999, 2}, {"from nil", nil, b, 0, 0, 4}, {"to nil", a, nil, 0, 0, 4}, {"a huge offset", a, b, ~0ul - 3, 0, 8}, {"a huge size", a, b, 8, 0, ~0ul - 3},
    };
    for (unsigned i = 0; i < ARRAY_SIZE(BAD); i++) {
        begin(), [encoder copyFromBuffer:BAD[i].a sourceOffset:BAD[i].from toBuffer:BAD[i].b destinationOffset:BAD[i].to size:BAD[i].size];
        [encoder fillBuffer:b range:(NSRange){0, 4} value:9]; /* swallowed */
        end(BAD[i].name, false), CHECK(!taken, "%s: something was recorded", BAD[i].name);
    }
    begin(), [encoder fillBuffer:b range:(NSRange){1, 4000} value:1], end("a fill beyond the end", false);
    CHECK(!memcmp([b contents], want, 4000), "a copy that failed has written");
}

/* Up with the encoder, down with getBytes, and the other way round; every format that there is, every type */
static void rows(NSUInteger format, const struct mali_format_info *f, NSUInteger type) {
    kind k = {type, format, 37, 29, 1, 1, 1};
    if (type == MTLTextureType1D || type == MTLTextureType1DArray) k.h = 1;
    if (type == MTLTextureTypeCube || type == MTLTextureTypeCubeArray) k.w = k.h = 40;
    if (type == MTLTextureType1DArray || type == MTLTextureType2DArray) k.layers = 3;
    if (type == MTLTextureTypeCubeArray) k.layers = 2;
    if (type == MTLTextureType3D) k.d = 9;
    if (k.h > 1) k.levels = 3;
    const NSUInteger slices = k.layers * (type == MTLTextureTypeCube || type == MTLTextureTypeCubeArray ? 6 : 1), level = k.levels - 1, slice = slices - 1;
    const uint32_t w = min_level(k.w, level), h = min_level(k.h, level), d = min_level(k.d, level), row = DIV_ROUND_UP(w, f->block_width) * f->block_bytes, down = DIV_ROUND_UP(h, f->block_height);
    id t = texture(k, 1, MTLStorageModeShared);
    if (!t) return;
    id b = buffer(256 + (row + 16) * (down + 1) * d);
    uint8_t *const p = [b contents];
    static uint8_t got[40 * 40 * 16 * 9], other[sizeof(got)];
    random_bytes(p, 256 + (row + 16) * (down + 1) * d), random_bytes(other, sizeof(other));
    const MTLRegion all = {{0, 0, 0}, {w, h, d}};
    if (slice) [t replaceRegion:all mipmapLevel:level slice:0 withBytes:other bytesPerRow:row bytesPerImage:row * down];
    begin(), [encoder copyFromBuffer:b sourceOffset:16 sourceBytesPerRow:row + 16 sourceBytesPerImage:(row + 16) * (down + 1) sourceSize:size3(w, h, d) toTexture:t destinationSlice:slice destinationLevel:level destinationOrigin:from(0, 0, 0)];
    end("rows to a texture", true);
    memset(got, 0, sizeof(got)), [t getBytes:got bytesPerRow:row bytesPerImage:row * down fromRegion:all mipmapLevel:level slice:slice];
    unsigned wrong = 0;
    for (uint32_t z = 0; z < d; z++) for (uint32_t y = 0; y < down; y++) wrong += memcmp(got + row * (z * down + y), p + 16 + (row + 16) * (z * (down + 1) + y), row) != 0;
    CHECK(!wrong, "format %lu, type %lu: %u rows wrong on the way up", format, type, wrong);
    if (slice) [t getBytes:got bytesPerRow:row bytesPerImage:row * down fromRegion:all mipmapLevel:level slice:0], CHECK(!memcmp(got, other, row * down * d), "format %lu, type %lu: another slice was written", format, type);
    memset(p, 0, 256);
    begin(), [encoder copyFromTexture:t sourceSlice:slice sourceLevel:level sourceOrigin:from(0, 0, d - 1) sourceSize:size3(w, h, 1) toBuffer:b destinationOffset:0 destinationBytesPerRow:row destinationBytesPerImage:0];
    end("rows from a texture", true);
    [t getBytes:got bytesPerRow:row bytesPerImage:row * down fromRegion:(MTLRegion){{0, 0, d - 1}, {w, h, 1}} mipmapLevel:level slice:slice];
    CHECK(!memcmp(got, p, row * down), "format %lu, type %lu: wrong on the way down", format, type);
}

static void views(void) {
    id t = texture((kind){MTLTextureType2DArray, 71, 32, 32, 1, 6, 4}, 1, MTLStorageModeShared);
    id v = know([[t newTextureViewWithPixelFormat:73 textureType:MTLTextureType2DArray levels:(NSRange){1, 2} slices:(NSRange){2, 3}] autorelease]), b = buffer(1024);
    static uint32_t got[256];
    random_bytes([b contents], 1024);
    begin(), [encoder copyFromBuffer:b sourceOffset:0 sourceBytesPerRow:32 sourceBytesPerImage:0 sourceSize:size3(8, 8, 1) toTexture:v destinationSlice:1 destinationLevel:1 destinationOrigin:from(0, 0, 0)];
    end("to a view", true);
    [t getBytes:got bytesPerRow:32 bytesPerImage:256 fromRegion:(MTLRegion){{0, 0, 0}, {8, 8, 1}} mipmapLevel:2 slice:3];
    CHECK(!memcmp(got, [b contents], 256), "level 1 and slice 1 of the view are level 2 and slice 3 of the texture");
    begin(), [encoder copyFromBuffer:b sourceOffset:0 sourceBytesPerRow:32 sourceBytesPerImage:0 sourceSize:size3(1, 1, 1) toTexture:v destinationSlice:3 destinationLevel:0 destinationOrigin:from(0, 0, 0)];
    end("a slice that the view doesn't have", false);
    begin(), [encoder copyFromBuffer:b sourceOffset:0 sourceBytesPerRow:32 sourceBytesPerImage:0 sourceSize:size3(1, 1, 1) toTexture:v destinationSlice:0 destinationLevel:2 destinationOrigin:from(0, 0, 0)];
    end("a level that the view doesn't have", false);
}

static void planes(void) {
    const kind k = {MTLTextureType2D, 260, 20, 20, 1, 1, 1};
    id a = texture(k, 1, MTLStorageModeShared), c = texture(k, 1, MTLStorageModeShared), b = buffer(8192);
    uint8_t *const p = [b contents];
    for (unsigned i = 0; i < 400; i++) ((float *)p)[i] = (float)i, p[2000 + i] = (uint8_t)(i * 7);
#define UP(options_) [encoder copyFromBuffer:b sourceOffset:(options_) == 2 ? 2000 : 0 sourceBytesPerRow:(options_) == 2 ? 20 : 80 sourceBytesPerImage:0 sourceSize:size3(20, 20, 1) \
                                   toTexture:a destinationSlice:0 destinationLevel:0 destinationOrigin:from(0, 0, 0) options:options_]
#define DOWN(offset, options_) [encoder copyFromTexture:c sourceSlice:0 sourceLevel:0 sourceOrigin:from(0, 0, 0) sourceSize:size3(20, 20, 1) toBuffer:b destinationOffset:offset \
                                 destinationBytesPerRow:(options_) == 2 ? 20 : 80 destinationBytesPerImage:0 options:options_]
    begin();
    UP(1), UP(2);
    [encoder copyFromTexture:a sourceSlice:0 sourceLevel:0 sourceOrigin:from(0, 0, 0) sourceSize:size3(20, 20, 1) toTexture:c destinationSlice:0 destinationLevel:0 destinationOrigin:from(0, 0, 0)];
    DOWN(4096, 1), DOWN(6000, 2);
    end("depth and stencil", true);
    CHECK(!memcmp(p, p + 4096, 1600), "the depth"), CHECK(!memcmp(p + 2000, p + 6000, 400), "the stencil");
    begin(), UP(0), end("both planes at once", false);
    begin(), UP(3), end("two planes named", false);
    id z = texture((kind){MTLTextureType2D, 252, 20, 20, 1, 1, 1}, 1, MTLStorageModeShared);
    begin(), [encoder copyFromTexture:a toTexture:z], end("with a stencil to without one", false);
}

static void whole(void) {
    id a = texture((kind){MTLTextureType2DArray, 70, 32, 16, 1, 3, 5}, 1, MTLStorageModeShared), b = texture((kind){MTLTextureType2DArray, 70, 8, 4, 1, 2, 2}, 1, MTLStorageModeShared);
    static uint32_t data[128], got[128];
    for (unsigned s = 0; s < 2; s++)
        for (unsigned l = 0; l < 2; l++) random_bytes(data, sizeof(data)), data[0] = s * 2 + l, [a replaceRegion:(MTLRegion){{0, 0, 0}, {8 >> l, 4 >> l, 1}} mipmapLevel:2 + l slice:s withBytes:data bytesPerRow:32 bytesPerImage:128];
    begin(), [encoder copyFromTexture:a toTexture:b], end("whole textures", true);
    for (unsigned s = 0; s < 2; s++)
        for (unsigned l = 0; l < 2; l++) {
            const MTLRegion r = {{0, 0, 0}, {8 >> l, 4 >> l, 1}};
            memset(data, 0, sizeof(data)), memset(got, 0, sizeof(got));
            [a getBytes:data bytesPerRow:32 bytesPerImage:128 fromRegion:r mipmapLevel:2 + l slice:s], [b getBytes:got bytesPerRow:32 bytesPerImage:128 fromRegion:r mipmapLevel:l slice:s];
            CHECK(!memcmp(data, got, sizeof(got)) && got[0] == s * 2 + l, "level %u of slice %u", l, s);
        }
    begin(), [encoder copyFromTexture:b sourceSlice:1 sourceLevel:0 toTexture:a destinationSlice:2 destinationLevel:2 sliceCount:1 levelCount:2], end("slices and levels", true);
    [a getBytes:got bytesPerRow:32 bytesPerImage:128 fromRegion:(MTLRegion){{0, 0, 0}, {8, 4, 1}} mipmapLevel:2 slice:2], CHECK(got[0] == 2, "slice 1 went to slice 2: %u", got[0]);
    begin(), [encoder copyFromTexture:b sourceSlice:1 sourceLevel:0 toTexture:a destinationSlice:1 destinationLevel:2 sliceCount:2 levelCount:1], end("a slice too many", false);
    begin(), [encoder copyFromTexture:b sourceSlice:0 sourceLevel:0 toTexture:a destinationSlice:0 destinationLevel:1 sliceCount:1 levelCount:1], end("levels of different sizes", false);
    id c = texture((kind){MTLTextureType2D, 70, 9, 9, 1, 1, 1}, 1, MTLStorageModeShared), d = texture((kind){MTLTextureType2D, 115, 8, 4, 1, 1, 1}, 1, MTLStorageModeShared);
    begin(), [encoder copyFromTexture:a toTexture:c], end("no level fits", false);
    begin(), [encoder copyFromTexture:b toTexture:d], end("texels of another size", false);
    begin(), [encoder copyFromTexture:nil toTexture:d], end("from nil", false);
    begin(), [encoder copyFromTexture:b toTexture:nil], end("to nil", false);
    /* slices of a 3D texture to one slice of an array: one at a time */
    id v = texture((kind){MTLTextureType3D, 70, 8, 4, 4, 1, 1}, 1, MTLStorageModeShared);
    begin(), [encoder copyFromTexture:v sourceSlice:0 sourceLevel:0 sourceOrigin:from(0, 0, 3) sourceSize:size3(8, 4, 1) toTexture:b destinationSlice:1 destinationLevel:0 destinationOrigin:from(0, 0, 0)], end("a slice of a 3D texture", true);
    begin(), [encoder copyFromTexture:v sourceSlice:0 sourceLevel:0 sourceOrigin:from(0, 0, 0) sourceSize:size3(8, 4, 2) toTexture:b destinationSlice:0 destinationLevel:0 destinationOrigin:from(0, 0, 0)], end("two slices to one", false);
}

static void mipmaps(void) {
    id t = texture((kind){MTLTextureTypeCube, 71, 32, 32, 1, 1, 6}, 1, MTLStorageModeShared);
    begin();
    for (int i = 0; i < 3; i++) [encoder generateMipmapsForTexture:t]; /* each in a chain of its own, as they read again what was written */
    end("mipmaps", true), CHECK(taken == 3 && seen.levels == 6 && seen.layers == 6 && seen.format == PIPE_FORMAT_R8G8B8A8_SRGB, "%u times %u levels, %u layers", taken, seen.levels, seen.layers);
    id v = know([[t newTextureViewWithPixelFormat:70 textureType:MTLTextureType2D levels:(NSRange){2, 3} slices:(NSRange){4, 1}] autorelease]);
    begin(), [encoder generateMipmapsForTexture:v], end("mipmaps of a view", true);
    CHECK(seen.first_level == 2 && seen.levels == 3 && seen.first_layer == 4 && seen.layers == 1 && seen.format == PIPE_FORMAT_R8G8B8A8_UNORM, "the view's levels");
    static const NSUInteger NO_FILTER[] = {73 /* RGBA8Uint */, 252 /* Depth32Float */, 204 /* ASTC */, 253 /* Stencil8 */};
    for (unsigned i = 0; i < ARRAY_SIZE(NO_FILTER); i++) {
        id x = texture((kind){MTLTextureType2D, NO_FILTER[i], 32, 32, 1, 1, 6}, 1, MTLStorageModeShared);
        begin(), [encoder generateMipmapsForTexture:x], end("mipmaps of what can't be filtered", false);
        const char *const why = [[[commands error] localizedDescription] UTF8String];
        CHECK(why && strstr(why, "can't be filtered"), "format %lu: it says %s", NO_FILTER[i], why);
    }
    begin(), [encoder generateMipmapsForTexture:nil], end("mipmaps of nil", false);
}

static void rest(void) {
    id t = texture((kind){MTLTextureType2D, 70, 8, 8, 1, 1, 1}, 1, MTLStorageModeShared), b = buffer(64), f = [[device newFence] autorelease];
    begin(), end("nothing", true);
    begin();
    [encoder synchronizeTexture:t slice:0 level:0], [encoder optimizeContentsForGPUAccess:t], [encoder optimizeContentsForGPUAccess:t slice:0 level:0];
    [encoder optimizeContentsForCPUAccess:t], [encoder optimizeContentsForCPUAccess:t slice:0 level:0];
    [encoder updateFence:f];
    end("calls with nothing to do", true), CHECK(!taken, "%u jobs for nothing", taken);
    commands = [queue commandBuffer], encoder = [commands blitCommandEncoderWithDescriptor:nil];
    [encoder fillBuffer:b range:(NSRange){0, 64} value:1], [encoder updateFence:f], [encoder endEncoding];
    encoder = [commands blitCommandEncoder], [encoder waitForFence:f], [encoder fillBuffer:b range:(NSRange){0, 64} value:2];
    end("two encoders and a fence", true), CHECK(((uint8_t *)[b contents])[63] == 2, "the second fill");
    /* more than there are numbers for jobs in one chain, each on top of the last one */
    begin();
    for (unsigned i = 0; i < 70000; i++) [encoder fillBuffer:b range:(NSRange){i % 3, 32} value:(uint8_t)i];
    end("70,000 fills", true), CHECK(taken == 70000, "%u", taken);
    /* beyond a texture: from Metal's numbers, which are wider than ours */
    begin(), [encoder copyFromBuffer:b sourceOffset:0 sourceBytesPerRow:4 sourceBytesPerImage:0 sourceSize:size3(1, 1, 1) toTexture:t destinationSlice:0 destinationLevel:0 destinationOrigin:from(1ul << 32, 0, 0)];
    end("2^32 to the right", false);
    begin(), [encoder copyFromBuffer:b sourceOffset:0 sourceBytesPerRow:4 sourceBytesPerImage:0 sourceSize:size3(1, 1, 1) toTexture:t destinationSlice:1ul << 32 destinationLevel:0 destinationOrigin:from(0, 0, 0)];
    end("slice 2^32", false);
    begin(), [encoder copyFromBuffer:b sourceOffset:0 sourceBytesPerRow:4 sourceBytesPerImage:0 sourceSize:size3(1, 1, 1) toTexture:t destinationSlice:0 destinationLevel:1ul << 32 destinationOrigin:from(0, 0, 0)];
    end("level 2^32", false);
}

int main(void) {
    void *pool = objc_autoreleasePoolPush();
    device = [[objc_getClass("AstroG57Device") alloc] initWithAcceleratorPort:0], queue = [device newCommandQueue];
    CHECK(device && queue, "no device");
    void (*const PARTS[])(void) = {buffers, views, planes, whole, mipmaps, rest};
    for (unsigned i = 0; i < ARRAY_SIZE(PARTS); i++) {
        void *const inner = objc_autoreleasePoolPush();
        PARTS[i](), knowns = 0;
        objc_autoreleasePoolPop(inner);
    }
    unsigned formats = 0;
    for (NSUInteger f = 0; f < 1024; f++) {
        const struct mali_format_info *const info = mali_format_of((uint32_t)f);
        if (!info || info->stencil || f == 261) continue; /* with two planes: above */
        formats++;
        static const NSUInteger TYPES[] = {MTLTextureType2D, MTLTextureType2DArray, MTLTextureTypeCube, MTLTextureTypeCubeArray, MTLTextureType3D, MTLTextureType1D, MTLTextureType1DArray};
        for (unsigned i = 0; i < ARRAY_SIZE(TYPES); i++) {
            if ((info->depth || f == 253 || info->compressed) && i > 3) continue;
            void *const inner = objc_autoreleasePoolPush();
            rows(f, info, TYPES[i]), knowns = 0;
            objc_autoreleasePoolPop(inner);
        }
    }
    printf("%u formats\n", formats);
    [queue release], [device release];
    objc_autoreleasePoolPop(pool);
    fake_idle();
    CHECK(!fake_living("AstroG57"), "%u objects are left", fake_living("AstroG57"));
    return check_end("copies through Metal's calls");
}
