/* SPDX-License-Identifier: MIT */
/* Passes: what goes in and comes out of the tiles, very many draws, edges, what is not bound, two colours for one target, own places for samples. */
#include "test.h"

#define FULL "struct full { float4 p [[position]]; };\nvertex full all(uint i [[vertex_id]], constant float &z [[buffer(0)]]) { return {float4(i == 1 ? 3.0 : -1.0, i == 2 ? 3.0 : -1.0, z, 1)}; }\n"
static id draws; /* the library of all that is here */
static id shaders(void) {
    if (!draws) draws = library(HEAD FULL
        "fragment float4 paint(constant float4 &c [[buffer(0)]]) { return c; }\n"
        "fragment float4 invert(float4 c [[color(0)]]) { return float4(1 - c.rgb, 1); }\n"
        "fragment void count(float4 p [[position]], device atomic_uint *n [[buffer(1)]]) { atomic_fetch_add_explicit(n + uint(p.y) * 64 + uint(p.x), 1, memory_order_relaxed); }\n"
        "fragment float4 by_sample(uint s [[sample_id]], constant float4 *c [[buffer(0)]]) { return c[s]; }\n"
        "struct deep { float d [[depth(any)]]; };\nfragment deep depths(uint s [[sample_id]], constant float *c [[buffer(0)]]) { return {c[s]}; }\n"
        "struct eight { float4 c0 [[color(0)]]; float4 c1 [[color(1)]]; float4 c2 [[color(2)]]; float4 c3 [[color(3)]]; float4 c4 [[color(4)]]; float4 c5 [[color(5)]]; float4 c6 [[color(6)]]; float4 c7 [[color(7)]]; };\n"
        "fragment eight targets(float4 p [[position]]) { float4 v = float4(p.x, p.y, 1000.5, -1); return {v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7}; }\n"
        "struct spot { float4 p [[position]]; float size [[point_size]]; uint n [[flat]]; };\n"
        "vertex spot dots(uint i [[vertex_id]], constant uint2 &size [[buffer(0)]]) { spot o; o.p = float4((float(i % size.x) + .5) / size.x * 2 - 1, 1 - (float(i / size.x) + .5) / size.y * 2, .5, 1); o.size = 1; o.n = i; return o; }\n"
        "fragment uint number(spot d [[stage_in]]) { return d.n + 1; }\n"
        "struct dual { float4 a [[color(0), index(0)]]; float4 b [[color(0), index(1)]]; };\nfragment dual both(constant float4 *c [[buffer(0)]]) { return {c[0], c[1]}; }\n");
    return draws;
}
static id pass_over(id t, NSUInteger load, NSUInteger store, double r, double g, double b, double a) {
    id p = object("MTLRenderPassDescriptor");
    if (t) target(p, 0, t, load, store, r, g, b, a);
    return p;
}
static void cover(id e, id pipeline, float z) {
    [e setRenderPipelineState:pipeline];
    [e setVertexBytes:&z length:4 atIndex:0];
    [e drawPrimitives:3 vertexStart:0 vertexCount:3];
}
static id piped(const char *fs, NSUInteger format, NSUInteger samples, NSUInteger depth, NSUInteger stencil) {
    id s = sketch(shaders(), "all", fs);
    [attachment(s, 0) setPixelFormat:format];
    [s setRasterSampleCount:samples];
    [s setDepthAttachmentPixelFormat:depth];
    [s setStencilAttachmentPixelFormat:stencil];
    return pipeline_of(s);
}
static int not_all(id t, NSUInteger w, NSUInteger h, const void *want, unsigned bytes) { /* pixels that are not exactly that */
    uint8_t *const p = malloc(w * h * bytes);
    int off = 0;
    [t getBytes:p bytesPerRow:w * bytes fromRegion:region(w, h) mipmapLevel:0];
    for (NSUInteger i = 0; i < w * h; i++) off += memcmp(p + i * bytes, want, bytes) != 0;
    free(p);
    return off;
}

/* ---- load, store, resolve: each part one of them ---- */

static void stored(void) {
    id t = texture(70, 40, 24), e;
    const float red[4] = {1, 0, 0, 1};
    const uint8_t blue[4] = {0, 0, 255, 255}, cyan[4] = {0, 255, 255, 255}, was[4] = {255, 0, 0, 255};
    [[begin() renderCommandEncoderWithDescriptor:pass_over(t, 2, 1, 0, 0, 1, 1)] endEncoding];
    if (finish("only cleared")) CHECK(!not_all(t, 40, 24, blue, 4), "a pass that only clears: %d pixels wrong", not_all(t, 40, 24, blue, 4));
    [[begin() renderCommandEncoderWithDescriptor:pass_over(t, 1, 1, 0, 1, 0, 1)] endEncoding];
    if (finish("loaded and stored")) CHECK(!not_all(t, 40, 24, blue, 4), "a pass that loads and draws nothing: %d pixels wrong", not_all(t, 40, 24, blue, 4));
    id pass = pass_over(t, 2, 4, 1, 0, 0, 1); /* what to store is not known yet */
    e = [begin() renderCommandEncoderWithDescriptor:pass];
    [e setColorStoreAction:1 atIndex:0], [e endEncoding];
    if (finish("store said at the end")) CLAIM("what_to_store,_said_at_the_end_of_a_pass", !not_all(t, 40, 24, was, 4), "store, said at the end of the pass: %d pixels wrong", not_all(t, 40, 24, was, 4));
    e = [begin() renderCommandEncoderWithDescriptor:pass_over(t, 1, 1, 0, 0, 0, 0)];
    cover(e, piped("invert", 70, 1, 0, 0), .5f), [e endEncoding];
    if (finish("the colour that is there")) CLAIM("supportsProgrammableBlending isFramebufferReadSupported blending_in_the_shader", !not_all(t, 40, 24, cyan, 4), "a fragment reads the colour in its tile: %d pixels wrong", not_all(t, 40, 24, cyan, 4));
    id s = piped("paint", 70, 1, 0, 0); /* render to rows of a buffer */
    id b = buffer(256 * 24), linear = [b newTextureWithDescriptor:texture_sketch(2, 70, 40, 24, 1, 1, 1, 1) offset:0 bytesPerRow:256];
    need(linear, "a texture in a buffer", nil);
    memset([b contents], 0x77, 256 * 24);
    e = [begin() renderCommandEncoderWithDescriptor:pass_over(linear, 2, 1, 0, 0, 1, 1)];
    [e setScissorRect:(MTLScissorRect){3, 5, 30, 10}];
    [e setFragmentBytes:red length:16 atIndex:0], cover(e, s, .5f), [e endEncoding];
    if (!finish("a target in a buffer")) return;
    int off = 0;
    for (int y = 0; y < 24; y++) for (int x = 0; x < 64; x++) off += memcmp((char *)[b contents] + 256 * y + 4 * x, x >= 40 ? (const uint8_t[4]){0x77, 0x77, 0x77, 0x77} : x >= 3 && x < 33 && y >= 5 && y < 15 ? was : blue, 4) != 0;
    CLAIM("supportsRenderToLinearTextures textures_in_buffers", !off, "drawn into rows of a buffer: %d pixels wrong, also beside the picture", off);
}
static void memoryless(void) {
    id d = texture_sketch(4, 70, 32, 32, 1, 1, 1, 4), z = texture_sketch(4, 252, 32, 32, 1, 1, 1, 4), out = texture(70, 32, 32);
    [d setStorageMode:3], [d setUsage:4], [z setStorageMode:3], [z setUsage:4];
    id colour = [device newTextureWithDescriptor:d], depth = [device newTextureWithDescriptor:z];
#define NO_MEMORY "supportsMemorylessRenderTargets targets_without_memory"
    if (!colour || !depth) { CLAIM(NO_MEMORY, 0, "targets that stay in the tile: none"); return; }
    id pass = pass_over(colour, 2, 2, 0, 0, 0, 1), za = [pass depthAttachment];
    [attachment(pass, 0) setResolveTexture:out];
    [za setTexture:depth], [za setLoadAction:2], [za setClearDepth:.5], [za setStoreAction:0];
    id e = [begin() renderCommandEncoderWithDescriptor:pass], p = piped("paint", 70, 4, 252, 0);
    [e setDepthStencilState:depth_state(1, 1, 7, 0)];
    [e setFragmentBytes:(const float[4]){1, 0, 0, 1} length:16 atIndex:0], cover(e, p, .25f);
    [e setFragmentBytes:(const float[4]){0, 1, 0, 1} length:16 atIndex:0], cover(e, p, .375f); /* behind it */
    [e endEncoding];
    if (finish("memoryless")) CLAIM(NO_MEMORY, !not_all(out, 32, 32, (const uint8_t[4]){255, 0, 0, 255}, 4), "colour and depth with 4 samples that stay in the tile, resolved: %d pixels wrong", not_all(out, 32, 32, (const uint8_t[4]){255, 0, 0, 255}, 4));
    d = texture_sketch(2, 70, 32, 32, 1, 1, 1, 1), [d setStorageMode:3];
    id bad = [device newTextureWithDescriptor:d]; /* read and write make no sense there */
    CHECK(!bad || [bad storageMode] == 3, "a memoryless texture is one: %d", bad ? (int)[bad storageMode] : -1);
}
static void eight_targets(void) {
    id s = sketch(shaders(), "all", "targets"), pass = object("MTLRenderPassDescriptor"), t[8];
    for (unsigned i = 0; i < 8; i++) [attachment(s, i) setPixelFormat:125], target(pass, i, t[i] = texture(125, 70, 50), 2, 1, 0, 0, 0, 0);
    id e = [begin() renderCommandEncoderWithDescriptor:pass];
    cover(e, pipeline_of(s), .5f), [e endEncoding];
    if (!finish("eight targets")) return;
    int off = 0;
    static float px[70 * 50][4];
    for (int i = 0; i < 8; i++) {
        [t[i] getBytes:px bytesPerRow:70 * 16 fromRegion:region(70, 50) mipmapLevel:0];
        for (int q = 0; q < 3500; q++) off += px[q][0] != q % 70 + .5f + i || px[q][1] != q / 70 + .5f + i || px[q][2] != 1000.5f + i || px[q][3] != i - 1;
    }
    CLAIM("supportsLargeFramebufferConfigs isLargeMRTSupported", !off, "eight targets of 128 bits: %d pixels wrong", off);
}
static void no_target(void) {
    id s = sketch(shaders(), "all", "count"), pass = object("MTLRenderPassDescriptor"), n = buffer(64 * 64 * 4);
    [attachment(s, 0) setPixelFormat:0];
    [pass setRenderTargetWidth:50], [pass setRenderTargetHeight:30], [pass setDefaultRasterSampleCount:1];
    id e = [begin() renderCommandEncoderWithDescriptor:pass], p = pipeline_of(s);
    need(e, "a pass without a target", nil);
    [e setFragmentBuffer:n offset:0 atIndex:1];
    cover(e, p, .5f), cover(e, p, .5f), [e endEncoding];
    if (!finish("no target")) return;
    int off = 0;
    for (int i = 0; i < 4096; i++) off += ((uint32_t *)[n contents])[i] != (i % 64 < 50 && i / 64 < 30 ? 2u : 0u);
    CLAIM("supportsRenderPassWithoutRenderTarget supportsFragmentBufferWrites", !off, "50 x 30 pixels without a target, drawn twice: %d counted wrongly", off);
}
static const float four[4][4] = {{1, 0, 0, 1}, {1, 1, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}}; /* of four samples. Together .5 .5 .25 1 */
static void kept_and_resolved(void) {
    id many = texture_with(4, 70, 20, 20, 1, 1, 1, 4, nil), out = texture(70, 20, 20), again = texture(70, 20, 20), copy = texture_with(4, 70, 20, 20, 1, 1, 1, 4, nil);
    id pass = pass_over(many, 2, 3, 0, 0, 0, 1), c = begin();
    [attachment(pass, 0) setResolveTexture:out];
    id e = [c renderCommandEncoderWithDescriptor:pass];
    [e setFragmentBytes:four length:64 atIndex:0], cover(e, piped("by_sample", 70, 4, 0, 0), .5f), [e endEncoding];
    e = [c blitCommandEncoder]; /* all samples of it */
    [e copyFromTexture:many sourceSlice:0 sourceLevel:0 sourceOrigin:(MTLOrigin){0, 0, 0} sourceSize:size3(20, 20, 1) toTexture:copy destinationSlice:0 destinationLevel:0 destinationOrigin:(MTLOrigin){0, 0, 0}];
    [e endEncoding];
    pass = pass_over(copy, 1, 2, 0, 0, 0, 1), [attachment(pass, 0) setResolveTexture:again];
    [[c renderCommandEncoderWithDescriptor:pass] endEncoding];
    if (!finish("kept and resolved")) return;
    uint8_t a[4], b[4];
    [out getBytes:a bytesPerRow:4 fromRegion:(MTLRegion){{7, 9, 0}, {1, 1, 1}} mipmapLevel:0], [again getBytes:b bytesPerRow:4 fromRegion:(MTLRegion){{7, 9, 0}, {1, 1, 1}} mipmapLevel:0];
    CLAIM("supportsCombinedMSAAStoreAndResolveAction", near(a[0], 127.5, 1) && near(a[1], 127.5, 1) && near(a[2], 63.75, 1), "four samples resolved while they are kept: %d %d %d (128 128 64)", a[0], a[1], a[2]);
    CLAIM("copies_of_textures_with_4_samples", near(b[0], 127.5, 1) && near(b[1], 127.5, 1) && near(b[2], 63.75, 1), "kept, copied and resolved later: %d %d %d (128 128 64)", b[0], b[1], b[2]);
}
static void depth_resolved(void) { /* sample 0, the smallest, the largest */
    static const float deep[4] = {.5f, .25f, .75f, .375f}, want[3] = {.5f, .25f, .75f};
    id p = piped("depths", 0, 4, 252, 0);
    for (NSUInteger filter = 0; filter < 3; filter++) {
        id many = texture_with(4, 252, 20, 20, 1, 1, 1, 4, nil), out = texture(252, 20, 20), pass = object("MTLRenderPassDescriptor"), z = [pass depthAttachment];
        [z setTexture:many], [z setResolveTexture:out], [z setLoadAction:2], [z setClearDepth:1], [z setStoreAction:2], [z setDepthResolveFilter:filter];
        id e = [begin() renderCommandEncoderWithDescriptor:pass];
        [e setDepthStencilState:depth_state(7, 1, 7, 0)];
        [e setFragmentBytes:deep length:16 atIndex:0], cover(e, p, .5f), [e endEncoding];
        if (finish("depth resolved")) CLAIM(filter ? "supportsMSAADepthResolveFilter" : "supportsMSAADepthResolve", !not_all(out, 20, 20, &want[filter], 4), "depth resolved, %s: %d pixels wrong", filter == 0 ? "sample 0" : filter == 1 ? "the smallest" : "the largest", not_all(out, 20, 20, &want[filter], 4));
    }
}
static void stencil_resolved(void) {
    id many = texture_with(4, 253, 20, 20, 1, 1, 1, 4, nil), out = texture(253, 20, 20), pass = object("MTLRenderPassDescriptor"), s = [pass stencilAttachment];
    [s setTexture:many], [s setResolveTexture:out], [s setLoadAction:2], [s setClearStencil:7], [s setStoreAction:2];
    id e = [begin() renderCommandEncoderWithDescriptor:pass], sk = sketch(shaders(), "all", NULL);
    [attachment(sk, 0) setPixelFormat:0], [sk setStencilAttachmentPixelFormat:253], [sk setRasterSampleCount:4];
    [e setDepthStencilState:depth_state(7, 0, 7, 2)], [e setStencilReferenceValue:99];
    [e setScissorRect:(MTLScissorRect){0, 0, 20, 20}], cover(e, pipeline_of(sk), .5f), [e endEncoding];
    if (finish("stencil resolved")) CLAIM("supportsMSAAStencilResolve", !not_all(out, 20, 20, (const uint8_t[1]){99}, 1), "stencil resolved: %d pixels wrong", not_all(out, 20, 20, (const uint8_t[1]){99}, 1));
}
static void wide_samples(void) { /* 32 bits for each channel and sample */
    id many = [device newTextureWithDescriptor:texture_sketch(4, 125, 20, 20, 1, 1, 1, 4)];
    if (!many) { CLAIM("supports32BitMSAA supports32bpcMSAATextures isMsaa32bSupported", 0, "four samples of 128 bits: none"); return; }
    id out = texture(125, 20, 20), pass = pass_over(many, 2, 2, 0, 0, 0, 1);
    [attachment(pass, 0) setResolveTexture:out];
    id e = [begin() renderCommandEncoderWithDescriptor:pass];
    [e setFragmentBytes:four length:64 atIndex:0], cover(e, piped("by_sample", 125, 4, 0, 0), .5f), [e endEncoding];
    if (finish("wide samples")) CLAIM("supports32BitMSAA supports32bpcMSAATextures isMsaa32bSupported", !not_all(out, 20, 20, (const float[4]){.5f, .5f, .25f, 1}, 16), "four samples of 128 bits, resolved: %d pixels wrong", not_all(out, 20, 20, (const float[4]){.5f, .5f, .25f, 1}, 16));
}
static void depth_and_stencil_apart(void) {
    id c = texture(70, 20, 20), z = texture(252, 20, 20), s = texture(253, 20, 20), pass = pass_over(c, 2, 1, 0, 0, 0, 1), za = [pass depthAttachment], sa = [pass stencilAttachment];
    [za setTexture:z], [za setLoadAction:2], [za setClearDepth:1], [za setStoreAction:1];
    [sa setTexture:s], [sa setLoadAction:2], [sa setClearStencil:5], [sa setStoreAction:1];
    id e = [begin() renderCommandEncoderWithDescriptor:pass];
    [e setDepthStencilState:depth_state(1, 1, 2, 2)]; /* less, and the stencil is the same; then it gets the reference */
    [e setStencilReferenceValue:5];
    [e setFragmentBytes:(const float[4]){1, 1, 1, 1} length:16 atIndex:0], cover(e, piped("paint", 70, 1, 252, 253), .125f), [e endEncoding];
    if (!finish("two textures for depth and stencil")) return;
    const int a = not_all(c, 20, 20, (const uint8_t[4]){255, 255, 255, 255}, 4), b = not_all(z, 20, 20, (const float[1]){.125f}, 4), d = not_all(s, 20, 20, (const uint8_t[1]){5}, 1);
    CLAIM("supportsSeparateDepthStencil depth_and_stencil_in_two_textures", !a && !b && !d, "depth and stencil in two textures: wrong %d, %d, %d", a, b, d);
    CLAIM("supportsNonPrivateDepthStencilTextures depth_and_stencil_that_the_CPU_can_read", !b && !d, "and both read by the CPU");
}
static void sample_places(void) { /* all four to the left of the middle: an edge through the middle covers the whole pixel, or nothing */
    id lib = library(DRAWING), s = sketch(lib, "vs", "fs"), many = texture_with(4, 70, 16, 16, 1, 1, 1, 4, nil), out = texture(70, 16, 16);
    [s setRasterSampleCount:4];
    for (int own = 0; own < 2; own++) {
        if (own && ![device areProgrammableSamplePositionsSupported]) { CLAIM("supportsProgrammableSamplePositions areProgrammableSamplePositionsSupported own_places_for_the_samples", 0, "own places for the samples: none"); return; }
        id pass = pass_over(many, 2, 2, 0, 0, 0, 1);
        [attachment(pass, 0) setResolveTexture:out];
        const MTLSamplePosition left[4] = {{.125f, .125f}, {.25f, .375f}, {.125f, .625f}, {.3125f, .875f}};
        if (own) [pass setSamplePositions:left count:4];
        float v[32];
        square(v, -1, -1, .0625f, 1, .5f, 1, 1, 1, 1);
        id e = [begin() renderCommandEncoderWithDescriptor:pass];
        [e setRenderPipelineState:pipeline_of(s)], [e setVertexBytes:v length:128 atIndex:0], [e drawPrimitives:4 vertexStart:0 vertexCount:4], [e endEncoding];
        if (!finish("places of samples")) continue;
        uint8_t p[4];
        [out getBytes:p bytesPerRow:4 fromRegion:(MTLRegion){{8, 5, 0}, {1, 1, 1}} mipmapLevel:0];
        if (own) CLAIM("supportsProgrammableSamplePositions areProgrammableSamplePositionsSupported own_places_for_the_samples", p[0] == 255, "all samples left of an edge: %d (255)", p[0]);
        else CHECK(near(p[0], 127.5, 1), "the usual places, half of them left of it: %d (128)", p[0]);
    }
}
static void shared_samples(void) { /* all memory is the same memory */
    id d = texture_sketch(4, 70, 20, 20, 1, 1, 1, 4), out = texture(70, 20, 20);
    [d setStorageMode:0];
    id many = [device newTextureWithDescriptor:d];
    if (!many) { CLAIM("supportsNonPrivateMSAATextures", 0, "a shared texture with 4 samples: none"); return; }
    id pass = pass_over(many, 2, 2, 0, 1, 0, 1);
    [attachment(pass, 0) setResolveTexture:out];
    [[begin() renderCommandEncoderWithDescriptor:pass] endEncoding];
    if (finish("shared samples")) CLAIM("supportsNonPrivateMSAATextures", !not_all(out, 20, 20, (const uint8_t[4]){0, 255, 0, 255}, 4), "a shared texture with 4 samples, resolved: %d pixels wrong", not_all(out, 20, 20, (const uint8_t[4]){0, 255, 0, 255}, 4));
}
static void test_passes(void) {
    void (*const all[])(void) = {stored, memoryless, eight_targets, no_target, kept_and_resolved, depth_resolved, stencil_resolved, wide_samples, depth_and_stencil_apart, sample_places, shared_samples};
    _Static_assert(COUNT(all) == 11, "the number in drawing_tests");
    all[part]();
}

/* ---- very many draws and dispatches ---- */

static void test_big(void) {
    enum { W = 640, H = 400 };
    static const unsigned counts[] = {1000, 65536, 200000};
    if (part < 3) {
        const unsigned n = counts[part], size[2] = {W, H};
        id t = texture(53, W, H), z = texture(252, W, H), s = sketch(shaders(), "dots", "number");
        [attachment(s, 0) setPixelFormat:53], [s setDepthAttachmentPixelFormat:252];
        id p = pipeline_of(s), pass = pass_over(t, 2, 1, 7, 0, 0, 0), za = [pass depthAttachment];
        [za setTexture:z], [za setLoadAction:2], [za setClearDepth:.75], [za setStoreAction:0];
        id e = [begin() renderCommandEncoderWithDescriptor:pass];
        [e setRenderPipelineState:p], [e setVertexBytes:size length:8 atIndex:0], [e setDepthStencilState:depth_state(1, 0, 7, 0)];
        for (unsigned i = 0; i < n; i++) [e drawPrimitives:0 vertexStart:i vertexCount:1];
        [e endEncoding];
        if (!finish("very many draws")) return;
        static uint32_t px[W * H];
        [t getBytes:px bytesPerRow:W * 4 fromRegion:region(W, H) mipmapLevel:0];
        unsigned off = 0, first = 0;
        for (unsigned i = 0; i < W * H; i++) if (px[i] != (i < n ? i + 1 : 7) && !off++) first = i;
        CHECK(!off, "%u draws in one pass, a pixel each: %u pixels wrong, the first %u is %u", n, off, first, px[first]);
        return;
    }
    id p = kernel_of(library(HEAD "kernel void one(device uint *b [[buffer(0)]], constant uint &i [[buffer(1)]]) { b[i] = b[i ? i - 1 : 0] + 1; }\n"), "one"), b = buffer(70000 * 4), e = [begin() computeCommandEncoder];
    [e setComputePipelineState:p], [e setBuffer:b offset:0 atIndex:0];
    for (uint32_t i = 0; i < 70000; i++) [e setBytes:&i length:4 atIndex:1], [e dispatchThreadgroups:size3(1, 1, 1) threadsPerThreadgroup:size3(1, 1, 1)];
    [e endEncoding];
    if (!finish("70,000 dispatches")) return;
    int off = 0;
    for (uint32_t i = 0; i < 70000; i++) off += ((uint32_t *)[b contents])[i] != i + 1;
    CHECK(!off, "70,000 dispatches in one encoder, each after the one before: %d words wrong", off);
}

/* ---- edges of pixels and tiles ---- */

static void test_tiles(void) {
    static const unsigned sizes[][2] = {{15, 15}, {16, 16}, {17, 17}, {31, 33}, {33, 31}, {250, 130}, {1, 1}, {4096, 17}, {17, 4096}, {2048, 1536}};
    id lib = library(DRAWING), p = pipeline_of(sketch(lib, "vs", "fs"));
    uint32_t seed = 11;
    for (unsigned s = 0; s < COUNT(sizes); s++) {
        void *pool = objc_autoreleasePoolPush();
        const int w = (int)sizes[s][0], h = (int)sizes[s][1];
        id t = texture(70, (NSUInteger)w, (NSUInteger)h), e = [begin() renderCommandEncoderWithDescriptor:pass_over(t, 2, 1, 0, 0, 1, 1)];
        uint8_t *const model = calloc((size_t)(w * h), 1), *const px = malloc((size_t)(w * h * 4));
        [e setRenderPipelineState:p];
        for (int i = 1; i < 60; i++) {
            int r[4];
            for (int k = 0; k < 2; k++) { /* at the edges of tiles and one beside them, more often than elsewhere */
                const int n = k ? h : w, a = (int)(chance(&seed) % (uint32_t)n), b = (int)(chance(&seed) % (uint32_t)n) + 1, near_a = a / 16 * 16 + (int)(chance(&seed) % 3) - 1;
                r[k] = near_a >= 0 && near_a < n && a & 1 ? near_a : a, r[k + 2] = b > r[k] ? b - r[k] : 1;
            }
            float v[32];
            const int how = i % 3;
            const MTLViewport full = {0, 0, w, h, 0, 1}, view = {r[0], r[1], r[2], r[3], 0, 1};
            [e setViewport:how == 1 ? view : full];
            [e setScissorRect:how == 2 ? (MTLScissorRect){(NSUInteger)r[0], (NSUInteger)r[1], (NSUInteger)r[2], (NSUInteger)r[3]} : (MTLScissorRect){0, 0, (NSUInteger)w, (NSUInteger)h}];
            if (how) square(v, -1, -1, 1, 1, .5f, (float)i / 255, 0, 0, 1);
            else square(v, (float)r[0] / w * 2 - 1, 1 - (float)(r[1] + r[3]) / h * 2, (float)(r[0] + r[2]) / w * 2 - 1, 1 - (float)r[1] / h * 2, .5f, (float)i / 255, 0, 0, 1);
            [e setVertexBytes:v length:128 atIndex:0], [e drawPrimitives:4 vertexStart:0 vertexCount:4];
            for (int y = r[1]; y < r[1] + r[3]; y++) memset(model + y * w + r[0], i, (size_t)r[2]);
        }
        [e endEncoding];
        if (finish("edges")) {
            int off = 0, first = -1;
            [t getBytes:px bytesPerRow:(NSUInteger)w * 4 fromRegion:region((NSUInteger)w, (NSUInteger)h) mipmapLevel:0];
            for (int i = 0; i < w * h; i++) if ((px[4 * i] != model[i] || px[4 * i + 2] != (model[i] ? 0 : 255)) && !off++) first = i;
            CHECK(!off, "59 squares, viewports and scissors in %d x %d: %d pixels wrong, the first at %d %d is %d (%d)", w, h, off, first % w, first / w, first < 0 ? 0 : px[4 * first], first < 0 ? 0 : model[first]);
        }
        free(model), free(px), [t release], objc_autoreleasePoolPop(pool);
    }
}

/* ---- what is not bound ---- */

static void test_nothing_bound(void) {
    id lib = library(HEAD FULL "kernel void k(texture2d<float> t [[texture(3)]], texture2d<uint, access::write> w [[texture(4)]], sampler s [[sampler(2)]], device float4 *b [[buffer(5)]], constant uint &use [[buffer(6)]], device float4 *o [[buffer(0)]]) {\n"
        "  o[0] = t.read(uint2(3, 4)) + float4(t.get_width(), 0, 0, 0); if (use == 7) { o[1] = b[0] + t.sample(s, float2(.5)); w.write(uint4(1), uint2(0)); } else o[1] = 9; }\n"
        "fragment float4 f(texture2d<float> t [[texture(1)]], constant uint &use [[buffer(3)]], constant float4 *c [[buffer(4)]]) { float4 v = t.read(uint2(1)); return use == 7 ? c[0] : float4(v.r, 1, v.b, 1); }\n");
    id out = buffer(64), e = [begin() computeCommandEncoder];
    memset([out contents], 0x42, 64);
    const uint32_t no = 0;
    [e setBuffer:out offset:0 atIndex:0], [e setBytes:&no length:4 atIndex:6];
    [e setTexture:nil atIndex:3], [e setSamplerState:nil atIndex:2], [e setBuffer:nil offset:0 atIndex:5];
    if (run_kernel(kernel_of(lib, "k"), e, size3(1, 1, 1), size3(1, 1, 1), "nothing bound")) {
        const float *o = [out contents];
        CHECK(!o[0] && !o[1] && !o[2] && o[4] == 9, "a texture that isn't there reads as %g %g %g (0 0 0) and has no size; the rest is right: %g (9)", o[0], o[1], o[2], o[4]);
    }
    id t = texture(70, 16, 16), p = pipeline_of(sketch(lib, "all", "f"));
    e = [begin() renderCommandEncoderWithDescriptor:pass_over(t, 2, 1, 1, 1, 1, 1)];
    [e setFragmentBytes:&no length:4 atIndex:3], cover(e, p, .5f), [e endEncoding];
    if (finish("nothing bound in a pass")) CHECK(!not_all(t, 16, 16, (const uint8_t[4]){0, 255, 0, 255}, 4), "the same in a fragment: %d pixels wrong", not_all(t, 16, 16, (const uint8_t[4]){0, 255, 0, 255}, 4));
    /* nothing to do: counts of 0 that only the GPU reads */
    id zero = buffer(64), k = kernel_of(library(HEAD "kernel void k(device uint *o [[buffer(0)]]) { o[0] = 1; }\n"), "k"), c = begin();
    memset([out contents], 0, 64);
    e = [c computeCommandEncoder];
    [e setComputePipelineState:k], [e setBuffer:out offset:0 atIndex:0];
    [e dispatchThreadgroupsWithIndirectBuffer:zero indirectBufferOffset:0 threadsPerThreadgroup:size3(1, 1, 1)], [e endEncoding];
    e = [c renderCommandEncoderWithDescriptor:pass_over(t, 2, 1, 0, 0, 1, 1)];
    const float z = .5f;
    [e setRenderPipelineState:p], [e setVertexBytes:&z length:4 atIndex:0], [e setFragmentBytes:&no length:4 atIndex:3];
    [e drawPrimitives:3 indirectBuffer:zero indirectBufferOffset:0];
    [e drawIndexedPrimitives:3 indexType:0 indexBuffer:zero indexBufferOffset:0 indirectBuffer:zero indirectBufferOffset:0], [e endEncoding];
    [[c computeCommandEncoder] endEncoding], [[c blitCommandEncoder] endEncoding];
    if (finish("nothing to do")) CHECK(!*(uint32_t *)[out contents] && !not_all(t, 16, 16, (const uint8_t[4]){0, 0, 255, 255}, 4), "indirect calls with a count of 0 do nothing: %u, %d pixels", *(uint32_t *)[out contents], not_all(t, 16, 16, (const uint8_t[4]){0, 0, 255, 255}, 4));
}

/* ---- two colours for one target ---- */

static void test_dual_source(void) {
    static const float two[2][4] = {{.5f, .25f, 1, .5f}, {.25f, .5f, .75f, .125f}};
    static const double dst[4] = {.4, .8, .2, .6};
    int off = 0;
    for (NSUInteger f = 15; f <= 18; f++) { /* the second colour, 1 less it, its alpha, 1 less that */
        id s = sketch(shaders(), "all", "both"), a = attachment(s, 0), t = texture(70, 16, 16);
        [a setBlendingEnabled:1], [a setSourceRGBBlendFactor:1], [a setSourceAlphaBlendFactor:1], [a setDestinationRGBBlendFactor:f], [a setDestinationAlphaBlendFactor:f];
        id e = [begin() renderCommandEncoderWithDescriptor:pass_over(t, 2, 1, dst[0], dst[1], dst[2], dst[3])];
        [e setFragmentBytes:two length:32 atIndex:0], cover(e, pipeline_of(s), .5f), [e endEncoding];
        if (!finish("two colours")) return;
        uint8_t p[4];
        [t getBytes:p bytesPerRow:4 fromRegion:(MTLRegion){{5, 5, 0}, {1, 1, 1}} mipmapLevel:0];
        for (int c = 0; c < 4; c++) {
            const double by = f == 15 ? two[1][c] : f == 16 ? 1 - two[1][c] : f == 17 ? two[1][3] : 1 - two[1][3], r = two[0][c] + dst[c] * by;
            off += !near(p[c], (r > 1 ? 1 : r) * 255, 1.5);
        }
    }
    CLAIM("two_colours_of_one_fragment_in_a_blend", !off, "blended with the fragment's second colour in four ways: %d of 16 values wrong", off);
}

const struct test drawing_tests[] = {
    {"passes", test_passes, 11}, {"big", test_big, 4}, {"tiles", test_tiles}, {"nothing_bound", test_nothing_bound}, {"dual_source", test_dual_source}, {NULL},
};
