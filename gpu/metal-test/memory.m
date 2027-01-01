/* SPDX-License-Identifier: MIT */
/* Memory in all its forms: heaps, residency sets, copies of every kind, surfaces that two programs share, a program's own pages, files. */
#include "test.h"

#include <mach/mach.h>
#include <sys/mman.h>

#define KERNELS HEAD "kernel void add(device uint *b [[buffer(0)]], constant uint &k [[buffer(1)]], uint i [[thread_position_in_grid]]) { b[i] += k; }\n"
static void add(id c, id p, id b, NSUInteger offset, uint32_t k, uint32_t words, id after, id then) { /* after one fence, before another */
    id e = [c computeCommandEncoder];
    if (after) [e waitForFence:after];
    [e setComputePipelineState:p];
    [e setBuffer:b offset:offset atIndex:0];
    [e setBytes:&k length:4 atIndex:1];
    [e dispatchThreads:size3(words, 1, 1) threadsPerThreadgroup:size3(64, 1, 1)];
    if (then) [e updateFence:then];
    [e endEncoding];
}
static void fill(id c, id b, NSRange r, uint8_t v) {
    id e = [c blitCommandEncoder];
    [e fillBuffer:b range:r value:v];
    [e endEncoding];
}
static int words_off(const void *at, unsigned n, uint32_t want) {
    int off = 0;
    for (unsigned i = 0; i < n; i++) off += ((const uint32_t *)at)[i] != want;
    return off;
}

/* ---- heaps ---- */

static id heap_of(NSUInteger size, NSInteger type, NSUInteger storage) {
    id d = object("MTLHeapDescriptor");
    [d setSize:size];
    [d setType:type];
    [d setStorageMode:storage];
    id h = [device newHeapWithDescriptor:d];
    need(h, type ? "a placement heap" : "a heap", nil);
    return h;
}
static void test_heaps(void) {
    id p = kernel_of(library(KERNELS), "add");
    /* what the device says of sizes has to be enough */
    static const NSUInteger lengths[] = {1, 255, 4096, 70001, 16384, 300, 1 << 20};
    NSUInteger all = 0;
    for (unsigned i = 0; i < COUNT(lengths); i++) {
        const MTLSizeAndAlign s = [device heapBufferSizeAndAlignWithLength:lengths[i] options:0];
        CHECK(s.size >= lengths[i] && s.align && !(s.align & (s.align - 1)), "a buffer of %lu in a heap: %lu, aligned to %lu", lengths[i], s.size, s.align);
        all = (all + s.align - 1) / s.align * s.align + s.size;
    }
    id d = texture_sketch(2, 70, 200, 100, 1, 1, 8, 1);
    const MTLSizeAndAlign ts = [device heapTextureSizeAndAlignWithDescriptor:d];
    all = (all + ts.align - 1) / ts.align * ts.align + ts.size;
    id h = heap_of(all, 0, 0), b[COUNT(lengths)];
    int made = 0, off = 0;
    for (unsigned i = 0; i < COUNT(lengths); i++) made += (b[i] = [h newBufferWithLength:lengths[i] options:0]) != nil;
    id t = [h newTextureWithDescriptor:d];
    CHECK(made == COUNT(lengths) && t, "what fits by the device's own numbers does: %d of %lu buffers, texture %d, %lu of %lu used", made, COUNT(lengths), t != nil, [h usedSize], [h size]);
    if (made < (int)COUNT(lengths) || !t) return;
    for (unsigned i = 0; i < COUNT(lengths); i++) memset([b[i] contents], (int)i + 1, lengths[i]);
    for (unsigned i = 0; i < COUNT(lengths); i++) for (NSUInteger x = 0; x < lengths[i]; x++) off += ((uint8_t *)[b[i] contents])[x] != i + 1;
    CHECK(!off && [b[2] heap] == h, "none lies in another: %d bytes wrong", off);

    /* given back and used again */
    id small = heap_of(256 << 10, 0, 0), first = [small newBufferWithLength:200 << 10 options:0], second = [small newBufferWithLength:200 << 10 options:0];
    CHECK(first && !second, "a full heap gives nil: %d %d (1 0)", first != nil, second != nil);
    [first makeAliasable];
    second = [small newBufferWithLength:200 << 10 options:0];
    CHECK([first isAliasable] && second, "after makeAliasable there is room again: %d", second != nil);
    [first release], [second release];
    second = [small newBufferWithLength:200 << 10 options:0];
    CHECK(second != nil, "and after release, too");
    const NSUInteger was = [small setPurgeableState:1], emptied = ([small setPurgeableState:4], [small setPurgeableState:2]);
    CHECK(was == 2 && emptied == 4, "purged: it was %lu (2, not volatile), then %lu (4, empty)", was, emptied);

    /* the program chooses the places: two buffers on one another, in turn by a fence */
    id placed = heap_of(1 << 20, 1, 0), x = [placed newBufferWithLength:65536 options:0 offset:65536], y = [placed newBufferWithLength:65536 options:0 offset:65536], z = [placed newBufferWithLength:65536 options:0 offset:131072];
    need(x && y && z ? x : nil, "buffers at chosen places", nil);
    CHECK([x heapOffset] == 65536 && [z heapOffset] == 131072, "places %lu %lu (65536 131072)", [x heapOffset], [z heapOffset]);
    id one = [device newFence], two = [device newFence], three = [device newFence], back = buffer(65536), c = begin();
    add(c, p, x, 0, 1, 16384, nil, one);
    add(c, p, y, 0, 2, 16384, one, two);
    add(c, p, x, 0, 4, 16384, two, three);
    memset([x contents], 0, 65536), memset([z contents], 0x55, 65536);
    id e = [c blitCommandEncoder];
    [e waitForFence:three];
    [e copyFromBuffer:y sourceOffset:0 toBuffer:back destinationOffset:0 size:65536];
    [e endEncoding];
    if (finish("aliases")) CLAIM("supportsPlacementHeaps isPlacementHeapSupported heaps_with_places_that_the_program_chooses", !words_off([back contents], 16384, 7) && !words_off([z contents], 16384, 0x55555555), "two buffers in the same place, in turn: %d words wrong, %d in the neighbour",
        words_off([back contents], 16384, 7), words_off([z contents], 16384, 0x55555555));

    /* textures in a private heap, filled and read by copies */
    id hidden = heap_of(4 << 20, 0, 2), images[6], up = buffer(64 * 64 * 4), down = buffer(6 * 64 * 64 * 4);
    d = texture_sketch(2, 53, 64, 64, 1, 1, 1, 1);
    [d setStorageMode:2];
    for (int i = 0; i < 64 * 64; i++) ((uint32_t *)[up contents])[i] = (uint32_t)i * 2654435761u;
    c = begin(), e = [c blitCommandEncoder];
    for (int i = 0; i < 6; i++) {
        need(images[i] = [hidden newTextureWithDescriptor:d], "a texture in a private heap", nil);
        [e copyFromBuffer:up sourceOffset:0 sourceBytesPerRow:256 sourceBytesPerImage:16384 sourceSize:size3(64, 64, 1) toTexture:images[i] destinationSlice:0 destinationLevel:0 destinationOrigin:(MTLOrigin){0, 0, 0}];
    }
    [e endEncoding];
    e = [c blitCommandEncoder];
    for (int i = 0; i < 6; i++) [e copyFromTexture:images[i] sourceSlice:0 sourceLevel:0 sourceOrigin:(MTLOrigin){0, 0, 0} sourceSize:size3(64, 64, 1) toBuffer:down destinationOffset:(NSUInteger)i * 16384 destinationBytesPerRow:256 destinationBytesPerImage:16384];
    [e endEncoding];
    if (finish("textures in a heap")) {
        for (int i = 0; i < 6; i++) off += memcmp((char *)[down contents] + i * 16384, [up contents], 16384) != 0;
        CLAIM("heaps supportsResourceHeaps", !off, "six textures in a private heap: %d wrong", off);
    }
}

/* ---- residency sets ---- */

static void test_residency(void) {
    id lib = library(HEAD "struct two { device uint *from; device uint *to; };\nkernel void k(constant two &a [[buffer(0)]], uint i [[thread_position_in_grid]]) { a.to[i] = a.from[i] + 1; }\n"), p = kernel_of(lib, "k");
    id d = object("MTLResidencySetDescriptor"), error = nil, set = [device newResidencySetWithDescriptor:d error:&error];
    need(set, "a residency set", error);
    int off = 0, failed = 0;
    for (int way = 0; way < 2; way++) { /* of a command buffer, of the queue */
        id a = buffer(4096), b = private_buffer(4096), out = buffer(4096);
        for (int i = 0; i < 1024; i++) ((uint32_t *)[a contents])[i] = (uint32_t)i;
        [set addAllocation:a], [set addAllocation:b], [set commit], [set requestResidency];
        if (way) [queue addResidencySet:set];
        id c = begin();
        if (!way) [c useResidencySet:set];
        const uint64_t at[2] = {[a gpuAddress], [b gpuAddress]};
        id e = [c computeCommandEncoder];
        [e setComputePipelineState:p];
        [e setBytes:at length:16 atIndex:0];
        [e dispatchThreads:size3(1024, 1, 1) threadsPerThreadgroup:size3(64, 1, 1)];
        [e endEncoding];
        if (!finish("a residency set")) { failed++; continue; }
        c = begin(), e = [c blitCommandEncoder]; /* only after it has ended: a set gives no order */
        [e copyFromBuffer:b sourceOffset:0 toBuffer:out destinationOffset:0 size:4096];
        [e endEncoding];
        failed += !finish("read back");
        for (int i = 0; i < 1024; i++) off += ((uint32_t *)[out contents])[i] != (uint32_t)i + 1;
        if (way) [queue removeResidencySet:set];
        [set removeAllocation:a], [set removeAllocation:b], [set commit];
    }
    CHECK(!off && !failed, "buffers that only a residency set names: %d words wrong, %d failed", off, failed);
}

/* ---- copies ---- */

struct kind { NSUInteger format; const char *name; int w, h, bytes; }; /* of a block */
static const struct kind kinds[] = {{13, "1 byte", 1, 1, 1}, {23, "2 bytes", 1, 1, 2}, {53, "4 bytes", 1, 1, 4}, {70, "RGBA8", 1, 1, 4}, {113, "8 bytes", 1, 1, 8}, {123, "16 bytes", 1, 1, 16}, {180, "ETC2", 4, 4, 8}, {204, "ASTC 4x4", 4, 4, 16}, {212, "ASTC 8x8", 8, 8, 16}};
static int up_to(uint32_t *seed, int n) { return n > 0 ? (int)(chance(seed) % (uint32_t)(n + 1)) : 0; }

static void test_blits(void) { /* part 0: buffers. 1: textures of one and more slices. 2: in depth. 3: mipmaps */
    uint32_t seed = 77 + (uint32_t)part;
    if (!part) {
        enum { N = 5000 };
        id a = buffer(N), b = buffer(N);
        uint8_t model[2][N];
        int off = 0, first = -1;
        for (int i = 0; i < N; i++) ((uint8_t *)[a contents])[i] = model[0][i] = (uint8_t)chance(&seed), ((uint8_t *)[b contents])[i] = model[1][i] = (uint8_t)chance(&seed);
        for (int round = 0; round < 60 && !off; round++) {
            void *pool = objc_autoreleasePoolPush();
            id e = [begin() blitCommandEncoder];
            for (int i = 0; i < 20; i++) {
                const int fills = chance(&seed) % 2, n = fills && i < 10 ? 1 + up_to(&seed, 64) : 1 + up_to(&seed, 2000), to = up_to(&seed, N - n), from = up_to(&seed, N - n), way = chance(&seed) & 1, v = chance(&seed) & 255;
                if (fills) { [e fillBuffer:way ? b : a range:(NSRange){(NSUInteger)to, (NSUInteger)n} value:(uint8_t)v]; memset(model[way] + to, v, (size_t)n); }
                else { [e copyFromBuffer:way ? a : b sourceOffset:(NSUInteger)from toBuffer:way ? b : a destinationOffset:(NSUInteger)to size:(NSUInteger)n]; memcpy(model[way] + to, model[!way] + from, (size_t)n); }
            }
            [e endEncoding];
            if (!finish("fills and copies")) return;
            for (int i = 0; i < N; i++) if ((((uint8_t *)[a contents])[i] != model[0][i] || ((uint8_t *)[b contents])[i] != model[1][i]) && !off++) first = i + round * 10000;
            objc_autoreleasePoolPop(pool);
        }
        CHECK(!off, "1,200 fills and copies of any length at any place, one after the other: %d bytes wrong (first %d)", off, first);
        return;
    }
    if (part == 3) {
        static const struct { NSUInteger w, h, levels; } sizes[] = {{64, 64, 7}, {17, 5, 5}, {128, 1, 8}, {33, 70, 7}};
        for (unsigned i = 0; i < COUNT(sizes); i++) for (int s = 0; s < 2; s++) { /* a picture of two halves stays one; linear and sRGB */
            id t = texture_with(3, s ? 71 : 70, sizes[i].w, sizes[i].h, 1, 2, sizes[i].levels, 1, nil), e;
            static uint8_t px[128 * 128 * 4];
            for (int slice = 0; slice < 2; slice++) {
                for (NSUInteger q = 0; q < sizes[i].w * sizes[i].h; q++) px[4 * q] = slice ? 200 : 40, px[4 * q + 1] = q % 2 ? 255 : 0, px[4 * q + 2] = 77, px[4 * q + 3] = 255;
                [t replaceRegion:region(sizes[i].w, sizes[i].h) mipmapLevel:0 slice:(NSUInteger)slice withBytes:px bytesPerRow:sizes[i].w * 4 bytesPerImage:sizes[i].w * sizes[i].h * 4];
            }
            e = [begin() blitCommandEncoder];
            [e generateMipmapsForTexture:t], [e endEncoding];
            if (!finish("mipmaps")) continue;
            int off = 0;
            for (NSUInteger l = 1; l < sizes[i].levels; l++) for (int slice = 0; slice < 2; slice++) {
                const NSUInteger w = sizes[i].w >> l ? sizes[i].w >> l : 1, h = sizes[i].h >> l ? sizes[i].h >> l : 1;
                [t getBytes:px bytesPerRow:w * 4 bytesPerImage:w * h * 4 fromRegion:region(w, h) mipmapLevel:l slice:(NSUInteger)slice];
                for (NSUInteger q = 0; q < w * h; q++) off += !near(px[4 * q], slice ? 200 : 40, 1) || !near(px[4 * q + 2], 77, 1) || px[4 * q + 3] != 255 || (!(sizes[i].w & (sizes[i].w - 1)) && !near(px[4 * q + 1], s ? 188 : 127.5, 1.5));
            }
            CHECK(!off, "mipmaps of %lu x %lu, two slices%s: %d pixels wrong", sizes[i].w, sizes[i].h, s ? ", sRGB" : "", off);
        }
        return;
    }
    const int deep = part == 2;
    for (unsigned k = 0; k < COUNT(kinds); k++) {
        const struct kind *const f = &kinds[k];
        if (deep && f->w > 1) continue;
        enum { ROOM = 400000 };
        const int W = 61, H = 43, D = deep ? 9 : 3, levels = 3;
        id from = buffer(ROOM), to = buffer(ROOM), t[2];
        for (int i = 0; i < 2; i++) t[i] = deep ? texture_with(7, f->format, (NSUInteger)W, (NSUInteger)H, (NSUInteger)D, 1, (NSUInteger)levels, 1, nil) : texture_with(3, f->format, (NSUInteger)W, (NSUInteger)H, 1, (NSUInteger)D, (NSUInteger)levels, 1, nil);
        for (int i = 0; i < ROOM; i++) ((uint8_t *)[from contents])[i] = (uint8_t)chance(&seed);
        int off = 0, cases = 0;
        char first[160] = "";
        for (int round = 0; round < 40; round++, cases++) { /* a piece of the buffer to one texture, to the other one, and back to a buffer */
            void *pool = objc_autoreleasePoolPush();
            const int l[2] = {up_to(&seed, levels - 1), 0}, lw = W >> l[0], lh = H >> l[0], ld = deep ? D >> l[0] : 1;
            /* in blocks; a piece may end with a block that is cut off only at the edge of the level */
            const int bw = (lw + f->w - 1) / f->w, bh = (lh + f->h - 1) / f->h, w = 1 + up_to(&seed, bw - 1), h = 1 + up_to(&seed, bh - 1), x = up_to(&seed, bw - w), y = up_to(&seed, bh - h), d = 1 + up_to(&seed, ld - 1), z = up_to(&seed, ld - d);
            const int s0 = deep ? 0 : up_to(&seed, D - 1), s1 = deep ? 0 : up_to(&seed, D - 1);
            const int pw = (x + w) * f->w > lw ? lw - x * f->w : w * f->w, ph = (y + h) * f->h > lh ? lh - y * f->h : h * f->h;
            /* in the other texture on level 0, where it always fits, and whole blocks do not reach over the edge */
            const int x1 = pw % f->w || ph % f->h ? -1 : up_to(&seed, W / f->w - w), y1 = x1 < 0 ? -1 : up_to(&seed, H / f->h - h);
            const int row = (w + up_to(&seed, 5)) * f->bytes, image = row * (h + up_to(&seed, 3)), start = f->bytes * up_to(&seed, 20), row2 = (w + up_to(&seed, 5)) * f->bytes, image2 = row2 * (h + up_to(&seed, 3));
            const MTLSize size = size3((NSUInteger)pw, (NSUInteger)ph, (NSUInteger)d);
            const MTLOrigin o0 = {(NSUInteger)(x * f->w), (NSUInteger)(y * f->h), (NSUInteger)z}, o1 = {(NSUInteger)(x1 * f->w), (NSUInteger)(y1 * f->h), 0};
            memset([to contents], 0x5a, ROOM);
            id e = [begin() blitCommandEncoder];
            [e copyFromBuffer:from sourceOffset:(NSUInteger)start sourceBytesPerRow:(NSUInteger)row sourceBytesPerImage:(NSUInteger)image sourceSize:size toTexture:t[0] destinationSlice:(NSUInteger)s0 destinationLevel:(NSUInteger)l[0] destinationOrigin:o0];
            if (x1 >= 0) [e copyFromTexture:t[0] sourceSlice:(NSUInteger)s0 sourceLevel:(NSUInteger)l[0] sourceOrigin:o0 sourceSize:size toTexture:t[1] destinationSlice:(NSUInteger)s1 destinationLevel:0 destinationOrigin:o1];
            [e copyFromTexture:t[x1 >= 0] sourceSlice:(NSUInteger)(x1 >= 0 ? s1 : s0) sourceLevel:(NSUInteger)(x1 >= 0 ? 0 : l[0]) sourceOrigin:x1 >= 0 ? o1 : o0 sourceSize:size toBuffer:to destinationOffset:(NSUInteger)start destinationBytesPerRow:(NSUInteger)row2 destinationBytesPerImage:(NSUInteger)image2];
            [e endEncoding];
            if (!finish(f->name)) return;
            static uint8_t want[ROOM];
            memset(want, 0x5a, ROOM);
            for (int q = 0; q < d; q++) for (int r = 0; r < h; r++) memcpy(want + start + q * image2 + r * row2, (uint8_t *)[from contents] + start + q * image + r * row, (size_t)(w * f->bytes));
            const uint8_t *const got = [to contents];
            for (int i = 0; i < ROOM; i++) if (got[i] != want[i]) {
                if (!off++) snprintf(first, sizeof(first), "; the first: %d x %d x %d at %d %d %d, level %d, slice %d, byte %d is %02x (%02x)", pw, ph, d, (int)o0.x, (int)o0.y, z, l[0], s0, i - start, got[i], want[i]);
                break;
            }
            objc_autoreleasePoolPop(pool);
        }
        CLAIM(f->w > 1 ? "supportsMipLevelsSmallerThanBlockSize" : "supportsSharedStorageTextures", !off, "%s%s: %d pieces to a texture, another one and back, %d wrong%s", f->name, deep ? ", in depth" : "", cases, off, first);
    }
}

/* ---- surfaces ---- */

static void *surface_of(unsigned w, unsigned h) {
    id n[] = {[(id)objc_getClass("NSNumber") numberWithUnsignedLongLong:w], [(id)objc_getClass("NSNumber") numberWithUnsignedLongLong:h], [(id)objc_getClass("NSNumber") numberWithUnsignedLongLong:4], [(id)objc_getClass("NSNumber") numberWithUnsignedLongLong:'BGRA']};
    id k[] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat};
    void *s = IOSurfaceCreate((const void *)[(id)objc_getClass("NSDictionary") dictionaryWithObjects:n forKeys:k count:4]);
    need((id)s, "a surface", nil);
    return s;
}
static id texture_on(void *surface, NSUInteger w, NSUInteger h) {
    id d = texture_sketch(2, 80, w, h, 1, 1, 1, 1), t = [device newTextureWithDescriptor:d iosurface:surface plane:0];
    need(t, "a texture on a surface", nil);
    return t;
}
static id paint(id t, int v) { /* the whole of it, in a colour that counts */
    id pass = object("MTLRenderPassDescriptor"), c = [queue commandBuffer];
    target(pass, 0, t, 2, 1, (v & 255) / 255., (v >> 8 & 255) / 255., .2, 1);
    [[c renderCommandEncoderWithDescriptor:pass] endEncoding];
    [pass release];
    return c;
}
static int painted_wrong(void *s, unsigned w, unsigned h, int v) { /* read by the CPU */
    int off = 0;
    IOSurfaceLock(s, 1, NULL);
    const uint8_t *const at = IOSurfaceGetBaseAddress(s);
    const size_t row = IOSurfaceGetBytesPerRow(s);
    for (unsigned y = 0; y < h; y++) for (unsigned x = 0; x < w; x++) { const uint8_t *const p = at + y * row + 4 * x; off += p[2] != (v & 255) || p[1] != (v >> 8 & 255) || p[0] != 51 || p[3] != 255; }
    IOSurfaceUnlock(s, 1, NULL);
    return off;
}
void other_surface(void);
void other_surface(void) { /* paints what it was given in turn with the one who started it */
    mach_port_array_t all = NULL;
    mach_msg_type_number_t n = 0;
    mach_ports_lookup(mach_task_self(), &all, &n);
    need(n >= 2 ? device : nil, "two ports", nil);
    void *const s = IOSurfaceLookupFromMachPort(all[0]);
    id event = [device newSharedEventWithMachPort:all[1]];
    need(s ? event : nil, "the surface and the event of the other program", nil);
    id t = texture_on(s, 200, 120);
    int off = 0;
    for (int i = 0; i < 50; i++) { /* we have the even turns: painted by them on the GPU, seen by our CPU; then the other way around */
        void *pool = objc_autoreleasePoolPush();
        if (![event waitUntilSignaledValue:(uint64_t)(2 * i + 1) timeoutMS:10000]) exit(3);
        off += painted_wrong(s, 200, 120, 1000 + i) != 0;
        id c = paint(t, 5000 + i);
        [c encodeSignalEvent:event value:(uint64_t)(2 * i + 2)];
        [c commit];
        objc_autoreleasePoolPop(pool);
    }
    exit(off ? 1 : 0);
}
static void test_surfaces(void) {
    static const unsigned sizes[][2] = {{256, 128}, {37, 21}, {1079, 333}, {1, 1}};
    for (unsigned i = 0; i < COUNT(sizes); i++) {
        const unsigned w = sizes[i][0], h = sizes[i][1];
        void *const s = surface_of(w, h);
        const size_t row = IOSurfaceGetBytesPerRow(s);
        id t = texture_on(s, w, h), back = buffer(w * h * 4);
        int off = 0, same_seed = 0;
        for (int round = 0; round < 25; round++) {
            void *pool = objc_autoreleasePoolPush();
            const unsigned seed = IOSurfaceGetSeed(s);
            id c = paint(t, round * 257 + 3);
            [c commit], [c waitUntilCompleted];
            same_seed += IOSurfaceGetSeed(s) == seed;
            off += [c status] != 4 || painted_wrong(s, w, h, round * 257 + 3);
            IOSurfaceLock(s, 0, NULL); /* the CPU writes, the GPU reads */
            uint8_t *const at = IOSurfaceGetBaseAddress(s);
            for (unsigned y = 0; y < h; y++) for (unsigned x = 0; x < w; x++) { const uint32_t v = (x * 31 + y * 1009 + (unsigned)round) * 2654435761u; memcpy(at + y * row + 4 * x, &v, 4); }
            IOSurfaceUnlock(s, 0, NULL);
            id e = [begin() blitCommandEncoder];
            [e copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:(MTLOrigin){0, 0, 0} sourceSize:size3(w, h, 1) toBuffer:back destinationOffset:0 destinationBytesPerRow:w * 4 destinationBytesPerImage:w * h * 4];
            [e endEncoding];
            if (!finish("read a surface")) return;
            for (unsigned y = 0; y < h; y++) for (unsigned x = 0; x < w; x++) if (((uint32_t *)[back contents])[y * w + x] != (x * 31 + y * 1009 + (unsigned)round) * 2654435761u) { off++; y = h; break; }
            objc_autoreleasePoolPop(pool);
        }
        CHECK(!off && !same_seed && !(row % 64), "a surface of %u x %u, rows of %zu bytes: drawn by the GPU and read by the CPU, and back, %d of 50 wrong; the seed stood still %d times", w, h, row, off, same_seed);
        [t release], CFRelease(s);
    }
    void *const s = surface_of(200, 120);
    id t = texture_on(s, 200, 120), event = [device newSharedEvent];
    const unsigned ports[2] = {IOSurfaceCreateMachPort(s), [event eventPort]};
    int out, off = 0, pid = spawn("surface", ports, 2, &out);
    for (int i = 0; i < 50 && pid > 0; i++) {
        void *pool = objc_autoreleasePoolPush();
        id c = paint(t, 1000 + i);
        [c encodeSignalEvent:event value:(uint64_t)(2 * i + 1)], [c commit];
        if (![event waitUntilSignaledValue:(uint64_t)(2 * i + 2) timeoutMS:10000]) { off = 1000; break; }
        off += painted_wrong(s, 200, 120, 5000 + i) != 0;
        objc_autoreleasePoolPop(pool);
    }
    const int status = pid > 0 ? ended(pid, 15) : -1;
    CHECK(!off && !status, "a surface that two programs paint in turn, 50 times: %d wrong here, the other ended with %d", off, status);
}

/* ---- a program's own pages ---- */

static void test_no_copy(void) {
    const size_t page = (size_t)getpagesize(), n = 3 * page;
    id p = kernel_of(library(KERNELS), "add");
    static int gone, wrong_gone;
    for (int round = 0; round < 20; round++) {
        void *pool = objc_autoreleasePoolPush();
        uint8_t *const own = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        for (size_t i = 0; i < n / 4; i++) ((uint32_t *)own)[i] = (uint32_t)round;
        id b = [device newBufferWithBytesNoCopy:own length:n options:0 deallocator:^(void *at, NSUInteger size) { wrong_gone += at != own || size != n, __atomic_fetch_add(&gone, 1, __ATOMIC_RELEASE), munmap(at, size); }];
        need(b, "a buffer of the program's own pages", nil);
        if ([b contents] != own) CHECK(0, "its contents are elsewhere");
        id c = [queue commandBuffer];
        add(c, p, b, 0, 5, (uint32_t)(n / 4), nil, nil);
        [c commit];
        id two = [queue commandBuffer];
        fill(two, b, (NSRange){page, page}, 9);
        [two commit], [two waitUntilCompleted];
        const int off = words_off(own, (unsigned)(page / 4), (uint32_t)round + 5) + words_off(own + page, (unsigned)(page / 4), 0x09090909) + words_off(own + 2 * page, (unsigned)(page / 4), (uint32_t)round + 5);
        if (off || [two status] != 4) { CHECK(0, "round %d: %d words wrong, status %lu", round, off, [two status]); return; }
        [b release];
        objc_autoreleasePoolPop(pool);
    }
    for (int i = 0; i < 1000 && __atomic_load_n(&gone, __ATOMIC_ACQUIRE) < 20; i++) sleep_ms(2);
    CHECK(gone == 20 && !wrong_gone, "20 buffers of own pages, written by the GPU: %d let go, %d of them with a wrong place", gone, wrong_gone);
    id b = [device newBufferWithBytesNoCopy:(void *)(uintptr_t)0x10001 length:page options:0 deallocator:nil];
    CHECK(!b, "pages that are none give nil");

    /* pages that may only be read: the GPU reads them, and can't write */
    uint32_t *const only = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    for (size_t i = 0; i < page / 4; i++) only[i] = 4711;
    mprotect(only, page, PROT_READ);
    b = [device newBufferWithBytesNoCopy:only length:page options:0 deallocator:nil];
    if (!b) { CHECK(0, "pages that may only be read give no buffer"); return; }
    id back = buffer(page), e = [begin() blitCommandEncoder];
    [e copyFromBuffer:b sourceOffset:0 toBuffer:back destinationOffset:0 size:page];
    [e endEncoding];
    if (finish("read-only pages")) CHECK(!words_off([back contents], (unsigned)(page / 4), 4711), "pages that may only be read: %d words wrong", words_off([back contents], (unsigned)(page / 4), 4711));
    id c = [queue commandBuffer];
    add(c, p, b, 0, 1, 64, nil, nil);
    [c commit], [c waitUntilCompleted];
    CHECK([c status] == 5 && only[0] == 4711, "writing there is an error: status %lu (5), the word is %u (4711)", [c status], only[0]);
}

/* ---- files ---- */

static void test_files(void) {
    enum { N = 300000 };
    char path[1100] = "";
    const char *const tmp = getenv("TMPDIR");
    snprintf(path, sizeof(path), "%s/metal_test.%d", tmp && *tmp ? tmp : "/tmp", getpid());
    FILE *const f = fopen(path, "wb");
    need(f ? device : nil, "a file to read", nil);
    static uint8_t data[N];
    uint32_t seed = 3;
    for (int i = 0; i < N; i++) data[i] = (uint8_t)chance(&seed);
    fwrite(data, 1, N, f), fclose(f);
    id d = object("MTLIOCommandQueueDescriptor"), error = nil, q = [device newIOCommandQueueWithDescriptor:d error:&error];
#define FILES "files_read_by_the_GPU's_own_queue"
    if (!q) { unlink(path); CLAIM(FILES, 0, "a queue for files: %s", why(error)); return; }
    id h = [device newIOFileHandleWithURL:[(id)objc_getClass("NSURL") fileURLWithPath:string(path)] error:&error];
    unlink(path);
    if (!h) { CLAIM(FILES, 0, "a file: %s", why(error)); return; }
    id b = buffer(N), p = private_buffer(65536), back = buffer(65536), t = texture(70, 64, 64), event = [device newSharedEvent], c = [q commandBuffer];
    static uint8_t bytes[5000], px[64 * 64 * 4];
    [c loadBuffer:b offset:0 size:N sourceHandle:h sourceHandleOffset:0];
    [c loadBuffer:p offset:0 size:65536 sourceHandle:h sourceHandleOffset:4097];
    [c loadBytes:bytes size:5000 sourceHandle:h sourceHandleOffset:777];
    [c loadTexture:t slice:0 level:0 size:size3(64, 64, 1) sourceBytesPerRow:256 sourceBytesPerImage:16384 destinationOrigin:(MTLOrigin){0, 0, 0} sourceHandle:h sourceHandleOffset:10000];
    [c signalEvent:event value:1];
    [c commit];
    id g = begin(), e;
    [g encodeWaitForEvent:event value:1];
    e = [g blitCommandEncoder];
    [e copyFromBuffer:p sourceOffset:0 toBuffer:back destinationOffset:0 size:65536];
    [e endEncoding];
    if (!finish("after the file")) return;
    [c waitUntilCompleted];
    [t getBytes:px bytesPerRow:256 fromRegion:region(64, 64) mipmapLevel:0];
    const int off[4] = {memcmp([b contents], data, N) != 0, memcmp([back contents], data + 4097, 65536) != 0, memcmp(bytes, data + 777, 5000) != 0, memcmp(px, data + 10000, 16384) != 0};
    CLAIM(FILES, [c status] == 3 && !off[0] && !off[1] && !off[2] && !off[3], "a file to a buffer, a private one, plain memory and a texture, with an event for the GPU: status %lu (3, complete), wrong %d %d %d %d", [c status], off[0], off[1], off[2], off[3]);
}

const struct test memory_tests[] = {
    {"heaps", test_heaps}, {"residency", test_residency}, {"blits", test_blits, 4}, {"surfaces", test_surfaces}, {"no_copy", test_no_copy}, {"files", test_files}, {NULL},
};
