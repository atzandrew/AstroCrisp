/* What an application does with Metal, checked against what Metal must give. Every test compiles its own shaders at run time.
 *   metal_test            names the tests
 *   metal_test NAME ...   runs them; a line for each result: "ok" or "OFF" and what is wrong
 * run.sh starts each test as a program of its own, as Metal ends a program that uses it in a way it does not know. */
#include "metal.h"

static id device, queue;
static void *command; /* the command buffer that is being made */
static int bad;
static const char *running;

static void result(int ok, const char *what) { printf("%s %s: %s\n", ok ? "ok " : "OFF", running, what), fflush(0), bad += !ok; }
#define CHECK(ok, ...) do { char text_[400]; snprintf(text_, sizeof(text_), __VA_ARGS__); result(ok, text_); } while (0)
int snprintf(char *s, size_t n, const char *f, ...);
void exit(int code) __attribute__((noreturn));
static id object(const char *name) { return [[(id)objc_getClass(name) alloc] init]; }
static id string(const char *s) { return [(id)objc_getClass("NSString") stringWithUTF8String:s]; }
static const char *why(id error) { return error ? [[error localizedDescription] UTF8String] : "no error given"; }
static void need(id o, const char *what, id error) {
    if (o) return;
    CHECK(0, "%s: %s", what, why(error));
    exit(1);
}
static MTLSize size3(NSUInteger w, NSUInteger h, NSUInteger d) { return (MTLSize){w, h, d}; }

#define HEAD "#include <metal_stdlib>\nusing namespace metal;\n"
static id library(const char *source) {
    id error = nil, l = [device newLibraryWithSource:string(source) options:nil error:&error];
    need(l, "compile", error);
    return l;
}
static id kernel_of(id lib, const char *name) {
    id error = nil, f = [lib newFunctionWithName:string(name)], p = f ? [device newComputePipelineStateWithFunction:f error:&error] : nil;
    need(p, name, error);
    return p;
}
static id buffer(NSUInteger bytes) { return [device newBufferWithLength:bytes options:0]; }
static id texture_with(NSUInteger type, NSUInteger format, NSUInteger w, NSUInteger h, NSUInteger depth, NSUInteger layers, NSUInteger levels, NSUInteger samples, id heap) {
    id d = object("MTLTextureDescriptor");
    [d setTextureType:type];
    [d setPixelFormat:format];
    [d setWidth:w];
    [d setHeight:h];
    [d setDepth:depth];
    [d setArrayLength:layers];
    [d setMipmapLevelCount:levels];
    [d setSampleCount:samples];
    [d setUsage:7]; /* read, write, render */
    if (samples > 1) [d setStorageMode:2];
    id t = [heap ? heap : device newTextureWithDescriptor:d];
    need(t, "texture", nil);
    return t;
}
static id texture(NSUInteger format, NSUInteger w, NSUInteger h) { return texture_with(2, format, w, h, 1, 1, 1, 1, nil); }
static MTLRegion region(NSUInteger w, NSUInteger h) { return (MTLRegion){{0, 0, 0}, {w, h, 1}}; }

static id begin(void) { return (id)(command = (void *)[queue commandBuffer]); }
static int finish(const char *what) {
    id c = (id)command;
    [c commit];
    [c waitUntilCompleted];
    if ([c status] == 4) return 1;
    CHECK(0, "%s: the GPU's work failed: %s", what, why([c error]));
    return 0;
}
static int run_kernel(id pipeline, id encoder, MTLSize groups, MTLSize threads, const char *what) {
    [encoder setComputePipelineState:pipeline];
    [encoder dispatchThreadgroups:groups threadsPerThreadgroup:threads];
    [encoder endEncoding];
    return finish(what);
}
static int near(double a, double b, double limit) { return fabs(a - b) <= limit; }

/* ---- what Metal says of the GPU ---- */

static void test_claims(void) {
    static const struct { const char *name; NSInteger family; } families[] = {{"Apple1", 1001}, {"Apple2", 1002}, {"Apple3", 1003}, {"Apple4", 1004}, {"Apple5", 1005}, {"Apple6", 1006},
        {"Apple7", 1007}, {"Apple8", 1008}, {"Mac1", 2001}, {"Mac2", 2002}, {"Common1", 3001}, {"Common2", 3002}, {"Common3", 3003}, {"Metal3", 5001}, {"Metal4", 5002}};
    printf("    %s, families:", [[device name] UTF8String]);
    for (unsigned i = 0; i < sizeof(families) / sizeof(*families); i++) if ([device supportsFamily:families[i].family]) printf(" %s", families[i].name);
    const MTLSize t = [device maxThreadsPerThreadgroup];
    printf("\n    argument buffers tier %lu, read-write textures tier %lu, buffer %lu MB, threadgroup memory %lu, working set %lu MB, threads %lu %lu %lu\n", [device argumentBuffersSupport] + 1, [device readWriteTextureSupport],
           [device maxBufferLength] >> 20, [device maxThreadgroupMemoryLength], [device recommendedMaxWorkingSetSize] >> 20, t.width, t.height, t.depth);
    printf("    samples:");
    for (NSUInteger n = 1; n <= 16; n *= 2) if ([device supportsTextureSampleCount:n]) printf(" %lu", n);
#define SAY(what) printf(", " #what " %d", [device what])
    SAY(supportsBCTextureCompression); SAY(supports32BitFloatFiltering); SAY(supports32BitMSAA); SAY(supportsQueryTextureLOD); SAY(supportsShaderBarycentricCoordinates); SAY(supportsFunctionPointers);
    SAY(supportsRaytracing); SAY(supportsDynamicLibraries); SAY(areProgrammableSamplePositionsSupported); SAY(areRasterOrderGroupsSupported); SAY(isDepth24Stencil8PixelFormatSupported);
    printf("\n    what QuartzCore asks");
#define ASKED(what) do { if ([device respondsToSelector:@selector(what)]) SAY(what); } while (0)
    ASKED(supportsTileShaders); ASKED(supportsSIMDShuffleAndFill); ASKED(supportsSIMDGroup); ASKED(supportsSIMDReduction); ASKED(supportsNativeHardwareFP16); ASKED(supportsRasterOrderGroups); ASKED(supportsMemorylessRenderTargets); ASKED(supportsLossyCompression); ASKED(supportsYCBCRFormats12); ASKED(supportsYCBCRPackedFormats12);
    printf("\n");
}

/* ---- compute ---- */

static void test_compute(void) {
    id lib = library(HEAD "struct u { float scale; uint add; };\n"
        "kernel void one(device float *out [[buffer(0)]], constant u &c [[buffer(1)]], uint i [[thread_position_in_grid]]) { out[i] = i * c.scale + c.add; }\n"
        "kernel void sum(device uint *out [[buffer(0)]], device atomic_uint *all [[buffer(1)]], threadgroup uint *t [[threadgroup(0)]], uint3 g [[threadgroup_position_in_grid]],\n"
        "  uint l [[thread_index_in_threadgroup]], uint3 n [[threads_per_threadgroup]]) {\n"
        "  uint size = n.x * n.y * n.z; t[l] = l + g.x; threadgroup_barrier(mem_flags::mem_threadgroup); uint s = 0; for (uint i = 0; i < size; i++) s += t[i];\n"
        "  atomic_fetch_add_explicit(all, 1, memory_order_relaxed); if (l == 0) out[g.x] = s; }\n"
        "kernel void grid(device atomic_uint *count [[buffer(0)]], device uint2 *last [[buffer(1)]], uint2 p [[thread_position_in_grid]], uint2 n [[threads_per_threadgroup]], uint2 size [[threads_per_grid]]) {\n"
        "  atomic_fetch_add_explicit(count, 1, memory_order_relaxed); if (all(p == size - 1)) last[0] = n; }\n");
    id p = kernel_of(lib, "one"), b = buffer(4096), all = buffer(256);
    const struct { float scale; uint32_t add; } u = {.5f, 7};
    id e = [begin() computeCommandEncoder];
    [e setBuffer:b offset:0 atIndex:0];
    [e setBytes:&u length:sizeof(u) atIndex:1];
    if (run_kernel(p, e, size3(16, 1, 1), size3(64, 1, 1), "one")) {
        const float *f = [b contents];
        int off = 0;
        for (int i = 0; i < 1024; i++) off += f[i] != i * .5f + 7;
        CHECK(!off, "a buffer written by 1024 threads, %d wrong; SIMD width %lu, at most %lu threads", off, [p threadExecutionWidth], [p maxTotalThreadsPerThreadgroup]);
    }
    p = kernel_of(lib, "sum");
    for (NSUInteger w = 64; w <= [p maxTotalThreadsPerThreadgroup]; w *= 2) {
        memset([all contents], 0, 256);
        e = [begin() computeCommandEncoder];
        [e setBuffer:b offset:0 atIndex:0];
        [e setBuffer:all offset:0 atIndex:1];
        [e setThreadgroupMemoryLength:(4 * w + 15) & ~15ul atIndex:0];
        if (!run_kernel(p, e, size3(8, 1, 1), size3(w / 8, 8, 1), "sum")) continue;
        const uint32_t *s = [b contents];
        int off = 0;
        for (uint32_t g = 0; g < 8; g++) off += s[g] != w * (w - 1) / 2 + g * w;
        const uint32_t ran = *(const uint32_t *)[all contents];
        CHECK(!off && ran == 8 * w, "groups of %lu threads with a barrier and threadgroup memory: %d of 8 sums wrong, %u threads ran", w, off, ran);
    }
    p = kernel_of(lib, "grid");
    memset([all contents], 0, 256);
    e = [begin() computeCommandEncoder];
    [e setComputePipelineState:p];
    [e setBuffer:all offset:0 atIndex:0];
    [e setBuffer:b offset:0 atIndex:1];
    [e dispatchThreads:size3(37, 19, 1) threadsPerThreadgroup:size3(8, 8, 1)];
    [e endEncoding];
    if (finish("dispatchThreads")) {
        const uint32_t *c = [all contents], *l = [b contents];
        CHECK(c[0] == 37 * 19 && l[0] == 5 && l[1] == 3, "a grid of 37 x 19 threads in groups of 8 x 8: %u threads ran (703), last group %u x %u (5 x 3)", c[0], l[0], l[1]);
    }
    uint32_t *indirect = [b contents];
    indirect[4] = 3, indirect[5] = 2, indirect[6] = 1;
    memset([all contents], 0, 256);
    id c = begin();
    e = [c computeCommandEncoder];
    [e setComputePipelineState:p];
    [e setBuffer:all offset:0 atIndex:0];
    [e setBuffer:b offset:1024 atIndex:1];
    [e dispatchThreadgroupsWithIndirectBuffer:b indirectBufferOffset:16 threadsPerThreadgroup:size3(8, 8, 1)];
    [e endEncoding];
    if (finish("indirect dispatch")) CHECK(*(uint32_t *)[all contents] == 384, "an indirect dispatch: %u threads ran (384)", *(uint32_t *)[all contents]);
}

static void test_constants(void) {
    id lib = library(HEAD "constant int a [[function_constant(3)]]; constant float b [[function_constant(1000)]]; constant bool c [[function_constant(65535)]]; constant int d = is_function_constant_defined(a) ? a : -1;\n"
        "kernel void k(device float *out [[buffer(0)]]) { out[0] = d; out[1] = b; out[2] = c ? 5 : 6; }\n");
    id v = object("MTLFunctionConstantValues"), error = nil, b = buffer(64);
    const int a = 42;
    const float f = 2.5f;
    const _Bool yes = 1;
    [v setConstantValue:&a type:29 atIndex:3];
    [v setConstantValue:&f type:3 atIndex:1000];
    [v setConstantValue:&yes type:53 atIndex:65535];
    id fn = [lib newFunctionWithName:string("k") constantValues:v error:&error];
    need(fn, "function with constants", error);
    id p = [device newComputePipelineStateWithFunction:fn error:&error];
    need(p, "pipeline with constants", error);
    id e = [begin() computeCommandEncoder];
    [e setBuffer:b offset:0 atIndex:0];
    if (!run_kernel(p, e, size3(1, 1, 1), size3(1, 1, 1), "constants")) return;
    const float *o = [b contents];
    CHECK(o[0] == 42 && o[1] == 2.5f && o[2] == 5, "function constants 3, 1000 and 65535 are %g %g %g (42 2.5 5)", o[0], o[1], o[2]);
}

/* two encoders and two command buffers that depend on each other, a fill, a copy and a shared event */
static void test_order(void) {
    id lib = library(HEAD "kernel void twice(device uint *b [[buffer(0)]], uint i [[thread_position_in_grid]]) { b[i] = b[i] * 2 + 1; }\n");
    id p = kernel_of(lib, "twice"), b = buffer(4096), event = [device newSharedEvent];
    id first = begin(), e = [first blitCommandEncoder];
    [e fillBuffer:b range:(NSRange){0, 4096} value:1];
    [e endEncoding];
    for (int i = 0; i < 2; i++) {
        e = [first computeCommandEncoder];
        [e setBuffer:b offset:0 atIndex:0];
        [e setComputePipelineState:p];
        [e dispatchThreadgroups:size3(16, 1, 1) threadsPerThreadgroup:size3(64, 1, 1)];
        [e dispatchThreadgroups:size3(16, 1, 1) threadsPerThreadgroup:size3(64, 1, 1)];
        [e endEncoding];
    }
    [first encodeSignalEvent:event value:5];
    [first commit];
    id second = begin();
    [second encodeWaitForEvent:event value:5];
    e = [second computeCommandEncoder];
    [e setBuffer:b offset:0 atIndex:0];
    if (!run_kernel(p, e, size3(16, 1, 1), size3(64, 1, 1), "order")) return;
    const uint32_t *o = [b contents], want = ((((0x01010101u * 2 + 1) * 2 + 1) * 2 + 1) * 2 + 1) * 2 + 1;
    int off = 0;
    for (int i = 0; i < 1024; i++) off += o[i] != want;
    CHECK(!off && [event signaledValue] == 5, "a fill and five dispatches one after the other: %d wrong; event %lu (5)", off, (NSUInteger)[event signaledValue]);
}

/* ---- argument buffers and heaps ---- */

#define ARGUMENTS HEAD "struct args { float scale [[id(0)]]; float3 add [[id(1)]]; device float4 *out [[id(2)]]; constant float *in [[id(3)]]; texture2d<float> t [[id(4)]]; sampler s [[id(5)]];\n" \
    "  array<texture2d<float>, 2> more [[id(6)]]; float4x4 m [[id(8)]]; texture2d<float, access::write> w [[id(9)]]; };\n"
static id colour(float r, float g, float b, float a, id heap) {
    const float c[4] = {r, g, b, a};
    float texels[4 * 4 * 4];
    for (int i = 0; i < 64; i++) texels[i] = c[i % 4];
    id t = texture_with(2, 125, 4, 4, 1, 1, 1, 1, heap);
    if (!heap) [t replaceRegion:region(4, 4) mipmapLevel:0 slice:0 withBytes:texels bytesPerRow:64 bytesPerImage:256];
    else { /* through a buffer */
        id b = buffer(256), e = [begin() blitCommandEncoder];
        memcpy([b contents], texels, 256);
        [e copyFromBuffer:b sourceOffset:0 sourceBytesPerRow:64 sourceBytesPerImage:256 sourceSize:size3(4, 4, 1) toTexture:t destinationSlice:0 destinationLevel:0 destinationOrigin:(MTLOrigin){0, 0, 0}];
        [e endEncoding];
        finish("copy into a heap's texture");
    }
    return t;
}
static id sampler(NSUInteger filter) {
    id d = object("MTLSamplerDescriptor");
    [d setMinFilter:filter];
    [d setMagFilter:filter];
    [d setSupportArgumentBuffers:1];
    id s = [device newSamplerStateWithDescriptor:d];
    need(s, "sampler", nil);
    return s;
}
static void test_arguments(void) {
    id lib = library(ARGUMENTS "kernel void k(constant args &a [[buffer(0)]], uint2 p [[thread_position_in_grid]]) { float4 c = a.t.sample(a.s, float2(.5)) + a.more[0].read(p) + a.more[1].read(p) * 2;\n"
        "  a.out[p.y * 4 + p.x] = a.m * (c * a.scale + float4(a.add, a.in[p.x])); a.w.write(c, p); }\n");
    id p = kernel_of(lib, "k"), encoder = [[lib newFunctionWithName:string("k")] newArgumentEncoderWithBufferIndex:0];
    need(encoder, "argument encoder", nil);
    for (int in_heap = 0; in_heap < 2; in_heap++) {
        id heap = nil;
        if (in_heap) {
            id d = object("MTLHeapDescriptor");
            [d setSize:1 << 20];
            [d setStorageMode:0];
            heap = [device newHeapWithDescriptor:d];
            need(heap, "heap", nil);
        }
        /* neighbours, so that a wrong buffer would show */
        id bytes = buffer([encoder encodedLength] + 256), spare = buffer(256), out = heap ? [heap newBufferWithLength:4096 options:0] : buffer(4096), in = buffer(256), t = colour(1, 2, 3, 4, heap), m0 = colour(.5, .5, .5, .5, nil), m1 = colour(.25, 0, 0, 1, nil), w = texture(125, 4, 4);
        need(out, "the heap's buffer", nil);
        for (int i = 0; i < 16; i++) ((float *)[in contents])[i] = i, ((float *)[spare contents])[i] = 99;
        [encoder setArgumentBuffer:bytes offset:256];
        *(float *)[encoder constantDataAtIndex:0] = 2;
        memcpy([encoder constantDataAtIndex:1], (const float[3]){10, 20, 30}, 12);
        [encoder setBuffer:out offset:256 atIndex:2];
        [encoder setBuffer:in offset:16 atIndex:3];
        [encoder setTexture:t atIndex:4];
        [encoder setSamplerState:sampler(1) atIndex:5];
        [encoder setTexture:m0 atIndex:6];
        [encoder setTexture:m1 atIndex:7];
        memcpy([encoder constantDataAtIndex:8], (const float[16]){1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1000, 0, 0, 1}, 64);
        [encoder setTexture:w atIndex:9];
        id e = [begin() computeCommandEncoder];
        [e setBuffer:bytes offset:256 atIndex:0];
        id used[] = {in, t, m0, m1, w, spare};
        for (int i = 0; i < 6; i++) [e useResource:used[i] usage:3];
        if (heap) [e useHeap:heap]; else [e useResource:out usage:2];
        if (!run_kernel(p, e, size3(1, 1, 1), size3(4, 4, 1), "argument buffer")) continue;
        const float *o = (const float *)((const char *)[out contents] + 256);
        float texel[64];
        [w getBytes:texel bytesPerRow:64 bytesPerImage:256 fromRegion:region(4, 4) mipmapLevel:0 slice:0];
        int off = 0;
        for (int i = 0; i < 16; i++) {
            const float c[4] = {1 + .5f + .5f, 2 + .5f, 3 + .5f, 4 + .5f + 2}, v[4] = {c[0] * 2 + 10, c[1] * 2 + 20, c[2] * 2 + 30, c[3] * 2 + i % 4 + 4};
            off += !near(o[4 * i], v[0] + 1000 * v[3], .1) || !near(o[4 * i + 1], v[1], .01) || !near(o[4 * i + 2], v[2], .01) || !near(o[4 * i + 3], v[3], .01) || !near(texel[4 * i], c[0], .01) || !near(texel[4 * i + 3], c[3], .01);
        }
        CHECK(!off, "constants, buffers, textures and a sampler in one%s (%lu bytes): %d of 16 wrong, first %g %g %g %g", heap ? ", its output in a heap" : "", [encoder encodedLength], off, o[0], o[1], o[2], o[3]);
    }
    /* an encoder from descriptors, for the same kind of struct */
    id simple = library(HEAD "struct args { constant float4 *in [[id(0)]]; float2 add [[id(1)]]; device float4 *out [[id(2)]]; };\nkernel void k(constant args &a [[buffer(3)]]) { a.out[0] = a.in[0] + a.add.xyxy; }\n"), list[3];
    static const NSUInteger types[3] = {60, 4, 60};
    for (int i = 0; i < 3; i++) list[i] = object("MTLArgumentDescriptor"), [list[i] setDataType:types[i]], [list[i] setIndex:i], [list[i] setAccess:i == 2 ? 2 : 0];
    encoder = [device newArgumentEncoderWithArguments:[(id)objc_getClass("NSArray") arrayWithObjects:list count:3]];
    need(encoder, "argument encoder from descriptors", nil);
    id bytes = buffer([encoder encodedLength]), in = buffer(64), out = buffer(64), e = [begin() computeCommandEncoder];
    memcpy([in contents], (const float[4]){1, 2, 3, 4}, 16);
    [encoder setArgumentBuffer:bytes offset:0];
    [encoder setBuffer:in offset:0 atIndex:0];
    memcpy([encoder constantDataAtIndex:1], (const float[2]){10, 20}, 8);
    [encoder setBuffer:out offset:0 atIndex:2];
    [e setBuffer:bytes offset:0 atIndex:3];
    [e useResource:in usage:1];
    [e useResource:out usage:2];
    if (!run_kernel(kernel_of(simple, "k"), e, size3(1, 1, 1), size3(1, 1, 1), "described argument buffer")) return;
    const float *o = [out contents];
    CHECK(o[0] == 11 && o[1] == 22 && o[2] == 13 && o[3] == 24, "an encoder from descriptors: %g %g %g %g (11 22 13 24)", o[0], o[1], o[2], o[3]);
}

/* ---- pixel formats ---- */

struct format { NSUInteger format; const char *name; int block, bytes; uint8_t raw[16]; float want[4]; int whole, target; };
static const struct format formats[] = { /* whole: integers. target: 1 can be drawn and written to, 2 only drawn to */
    {1, "A8", 1, 1, {0x80}, {0, 0, 0, .502f}, 0, 1}, {10, "R8", 1, 1, {0x40}, {.251f, 0, 0, 1}, 0, 1}, {12, "R8 snorm", 1, 1, {0x81}, {-1, 0, 0, 1}, 0, 1}, {13, "R8 uint", 1, 1, {200}, {200, 0, 0, 1}, 1, 1},
    {20, "R16", 1, 2, {0, 0x80}, {.5f, 0, 0, 1}, 0, 1}, {23, "R16 uint", 1, 2, {1, 2}, {513, 0, 0, 1}, 1, 1}, {25, "R16 float", 1, 2, {0, 0xc0}, {-2, 0, 0, 1}, 0, 1}, {30, "RG8", 1, 2, {0xff, 0x33}, {1, .2f, 0, 1}, 0, 1},
    {40, "B5G6R5", 1, 2, {0x1f, 0x80}, {.516f, 0, 1, 1}, 0, 2}, {42, "ABGR4", 1, 2, {0x3f, 0xf0}, {1, 0, .2f, 1}, 0, 2}, {43, "BGR5A1", 1, 2, {0x1f, 0x80}, {0, 0, 1, 1}, 0, 2},
    {53, "R32 uint", 1, 4, {1, 0, 1}, {65537, 0, 0, 1}, 1, 1}, {55, "R32 float", 1, 4, {0, 0, 0xc0, 0x3f}, {1.5f, 0, 0, 1}, 0, 1}, {60, "RG16", 1, 4, {0xff, 0xff, 0, 0x80}, {1, .5f, 0, 1}, 0, 1},
    {65, "RG16 float", 1, 4, {0, 0x3c, 0, 0x38}, {1, .5f, 0, 1}, 0, 1}, {70, "RGBA8", 1, 4, {0xff, 0, 0x33, 0x66}, {1, 0, .2f, .4f}, 0, 1}, {71, "RGBA8 sRGB", 1, 4, {0xff, 0, 0xbc, 0x66}, {1, 0, .503f, .4f}, 0, 2},
    {72, "RGBA8 snorm", 1, 4, {0x7f, 0, 0x81, 0x7f}, {1, 0, -1, 1}, 0, 1}, {73, "RGBA8 uint", 1, 4, {1, 2, 3, 255}, {1, 2, 3, 255}, 1, 1}, {80, "BGRA8", 1, 4, {0xff, 0, 0x33, 0x66}, {.2f, 0, 1, .4f}, 0, 1},
    {81, "BGRA8 sRGB", 1, 4, {0xff, 0, 0xbc, 0x66}, {.503f, 0, 1, .4f}, 0, 2}, {90, "RGB10A2", 1, 4, {0xff, 0x03, 0, 0xc0}, {1, 0, 0, 1}, 0, 1}, {94, "BGR10A2", 1, 4, {0xff, 0x03, 0, 0xc0}, {0, 0, 1, 1}, 0, 2},
    {92, "RG11B10 float", 1, 4, {0xc0, 0x03, 0, 0x70}, {1, 0, .5f, 1}, 0, 1}, {93, "RGB9E5 float", 1, 4, {0, 0x01, 0, 0x80}, {1, 0, 0, 1}, 0, 0}, {105, "RG32 float", 1, 8, {0, 0, 0x80, 0x3f, 0, 0, 0, 0xc0}, {1, -2, 0, 1}, 0, 1},
    {110, "RGBA16", 1, 8, {0xff, 0xff, 0, 0, 0, 0x80, 0xff, 0xff}, {1, 0, .5f, 1}, 0, 1}, {113, "RGBA16 uint", 1, 8, {1, 0, 2, 0, 3, 0, 0, 1}, {1, 2, 3, 256}, 1, 1}, {115, "RGBA16 float", 1, 8, {0, 0x3c, 0, 0x40, 0, 0xbc, 0, 0x38}, {1, 2, -1, .5f}, 0, 1},
    {123, "RGBA32 uint", 1, 16, {1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0, 4}, {1, 2, 3, 4}, 1, 1}, {125, "RGBA32 float", 1, 16, {0, 0, 0x80, 0x3f, 0, 0, 0, 0x40, 0, 0, 0x80, 0xbf, 0, 0, 0, 0x3f}, {1, 2, -1, .5f}, 0, 1},
    {180, "ETC2 RGB8", 4, 8, {0xff, 0x00, 0x88, 0x00}, {1, .0078f, .541f, 1}, 0, 0}, {204, "ASTC 4x4", 4, 16, {0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0, 0x80, 0, 0, 0xff, 0xff}, {1, .5f, 0, 1}, 0, 0},
    {252, "depth 32 float", 1, 4, {0, 0, 0, 0x3f}, {.5f, 0, 0, 1}, 2, 0}, {250, "depth 16", 1, 2, {0, 0x80}, {.5f, 0, 0, 1}, 2, 0},
};
static void test_formats(void) {
    id lib = library(HEAD "kernel void f(texture2d<float> t [[texture(0)]], device float4 *o [[buffer(0)]]) { o[0] = t.read(uint2(5, 6)); constexpr sampler s; o[1] = t.sample(s, float2(.8, .3)); }\n"
        "kernel void u(texture2d<uint> t [[texture(0)]], device float4 *o [[buffer(0)]]) { o[0] = float4(t.read(uint2(5, 6))); o[1] = o[0]; }\n"
        "kernel void d(depth2d<float> t [[texture(0)]], device float4 *o [[buffer(0)]]) { o[0] = float4(t.read(uint2(5, 6)), 0, 0, 1); constexpr sampler s; o[1] = float4(t.sample(s, float2(.8, .3)), 0, 0, 1); }\n"
        "kernel void wf(texture2d<float, access::write> t [[texture(0)]], constant float4 &c [[buffer(0)]], uint2 p [[thread_position_in_grid]]) { t.write(c, p); }\n"
        "kernel void wu(texture2d<uint, access::write> t [[texture(0)]], constant float4 &c [[buffer(0)]], uint2 p [[thread_position_in_grid]]) { t.write(uint4(c), p); }\n");
    id reads[3] = {kernel_of(lib, "f"), kernel_of(lib, "u"), kernel_of(lib, "d")}, writes[2] = {kernel_of(lib, "wf"), kernel_of(lib, "wu")}, out = buffer(256);
    for (unsigned i = 0; i < sizeof(formats) / sizeof(*formats); i++) {
        const struct format *f = &formats[i];
        const int blocks = 8 / f->block, row = blocks * f->bytes;
        uint8_t data[8 * 8 * 16], got[8 * 8 * 16];
        for (int b = 0; b < blocks * blocks; b++) memcpy(data + b * f->bytes, f->raw, f->bytes);
        id t = texture(f->format, 8, 8);
        [t replaceRegion:region(8, 8) mipmapLevel:0 slice:0 withBytes:data bytesPerRow:row bytesPerImage:row * blocks];
        id e = [begin() computeCommandEncoder];
        [e setTexture:t atIndex:0];
        [e setBuffer:out offset:0 atIndex:0];
        if (run_kernel(reads[f->whole], e, size3(1, 1, 1), size3(1, 1, 1), f->name)) {
            const float *o = [out contents];
            int off = 0;
            for (int c = 0; c < 8; c++) off += !near(o[c], f->want[c % 4], .006);
            CHECK(!off, "%s read: %g %g %g %g, sampled: %g %g %g %g (%g %g %g %g)", f->name, o[0], o[1], o[2], o[3], o[4], o[5], o[6], o[7], f->want[0], f->want[1], f->want[2], f->want[3]);
        }
        for (int way = 0; way < 2; way++) { /* clear it as a target, write it in a kernel */
            if (!f->target || (way && f->target != 1)) continue;
            t = texture(f->format, 8, 8);
            memset(got, 0xaa, sizeof(got));
            if (!way) {
                id pass = object("MTLRenderPassDescriptor"), a = [[pass colorAttachments] objectAtIndexedSubscript:0];
                [a setTexture:t];
                [a setLoadAction:2];
                [a setStoreAction:1];
                [a setClearColor:(MTLClearColor){f->want[0], f->want[1], f->want[2], f->want[3]}];
                [[begin() renderCommandEncoderWithDescriptor:pass] endEncoding];
                if (!finish(f->name)) continue;
            } else {
                e = [begin() computeCommandEncoder];
                [e setTexture:t atIndex:0];
                [e setBytes:f->want length:16 atIndex:0];
                if (!run_kernel(writes[f->whole], e, size3(1, 1, 1), size3(8, 8, 1), f->name)) continue;
            }
            [t getBytes:got bytesPerRow:row bytesPerImage:row * 8 fromRegion:region(8, 8) mipmapLevel:0 slice:0];
            const uint8_t *g = got + 6 * row + 5 * f->bytes;
            int off = 0; /* a step of the format is allowed: in a half or a small format it may show in every byte */
            for (int b = 0; b < f->bytes; b++) off += g[b] != f->raw[b] && !(g[b] + 1 == f->raw[b] || g[b] - 1 == f->raw[b] || (f->raw[b] == 0 && g[b] == 0xff) || (f->raw[b] == 0xff && g[b] == 0));
            CHECK(!off, "%s %s: %02x %02x %02x %02x %02x %02x %02x %02x (%02x %02x %02x %02x %02x %02x %02x %02x)", f->name, way ? "written in a kernel" : "cleared", g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7],
                  f->raw[0], f->raw[1], f->raw[2], f->raw[3], f->raw[4], f->raw[5], f->raw[6], f->raw[7]);
        }
    }
}

/* ---- textures of other kinds, mip levels, views ---- */

static void test_textures(void) {
    id lib = library(HEAD "kernel void k(texture2d_array<float> a [[texture(0)]], texture3d<float> v [[texture(1)]], texturecube<float> c [[texture(2)]], texture2d<float> m [[texture(3)]], texture1d<float> l [[texture(4)]],\n"
        "  texture2d<float> view [[texture(5)]], device float4 *o [[buffer(0)]]) { constexpr sampler s(filter::linear, mip_filter::linear); o[0] = a.sample(s, float2(.5), 2); o[1] = v.sample(s, float3(.5, .5, .5));\n"
        "  o[2] = c.sample(s, float3(0, -1, 0)); o[3] = m.sample(s, float2(.5), level(1)); o[4] = l.read(uint(3)); o[5] = float4(a.get_array_size(), v.get_depth(), m.get_num_mip_levels(), c.get_width()); o[6] = view.read(uint2(0)); }\n");
    uint8_t texels[8 * 8 * 4];
#define FILL(v) memset(texels, v, sizeof(texels))
    id array = texture_with(3, 70, 8, 8, 1, 4, 1, 1, nil), volume = texture_with(7, 70, 4, 4, 2, 1, 1, 1, nil), cube = texture_with(5, 70, 8, 8, 1, 1, 1, 1, nil), mips = texture_with(2, 70, 8, 8, 1, 1, 4, 1, nil), line = texture_with(0, 70, 8, 1, 1, 1, 1, 1, nil), out = buffer(256);
    for (int i = 0; i < 4; i++) FILL(51 * i), [array replaceRegion:region(8, 8) mipmapLevel:0 slice:i withBytes:texels bytesPerRow:32 bytesPerImage:256];
    for (int i = 0; i < 2; i++) FILL(102 * i), [volume replaceRegion:(MTLRegion){{0, 0, i}, {4, 4, 1}} mipmapLevel:0 slice:0 withBytes:texels bytesPerRow:16 bytesPerImage:64];
    for (int i = 0; i < 6; i++) FILL(51 * i), [cube replaceRegion:region(8, 8) mipmapLevel:0 slice:i withBytes:texels bytesPerRow:32 bytesPerImage:256];
    for (int i = 0; i < 256; i++) texels[i] = (i / 4 + i / 32) % 2 ? 255 : 0; /* a chessboard: grey in the next level */
    [mips replaceRegion:region(8, 8) mipmapLevel:0 slice:0 withBytes:texels bytesPerRow:32 bytesPerImage:256];
    for (int i = 0; i < 32; i++) texels[i] = (uint8_t)(i / 4 * 17);
    [line replaceRegion:region(8, 1) mipmapLevel:0 slice:0 withBytes:texels bytesPerRow:0 bytesPerImage:0];
    id plain = texture(70, 8, 8);
    FILL(0), texels[0] = 255;
    [plain replaceRegion:region(8, 8) mipmapLevel:0 slice:0 withBytes:texels bytesPerRow:32 bytesPerImage:256];
    id c = begin(), e = [c blitCommandEncoder];
    [e generateMipmapsForTexture:mips];
    [e endEncoding];
    e = [c computeCommandEncoder];
    id all[] = {array, volume, cube, mips, line, [plain newTextureViewWithPixelFormat:80]};
    for (int i = 0; i < 6; i++) [e setTexture:all[i] atIndex:i];
    [e setBuffer:out offset:0 atIndex:0];
    if (!run_kernel(kernel_of(lib, "k"), e, size3(1, 1, 1), size3(1, 1, 1), "kinds of textures")) return;
    const float *o = [out contents];
    CHECK(near(o[0], .4, .01), "layer 2 of an array: %g (0.4)", o[0]);
    CHECK(near(o[4], .2, .01), "between two layers of a 3D texture: %g (0.2)", o[4]);
    CHECK(near(o[8], .6, .01), "a cube's face -y: %g (0.6)", o[8]);
    CHECK(near(o[12], .5, .02), "a level made by generateMipmaps: %g (0.5)", o[12]);
    CHECK(near(o[16], .2, .01), "a 1D texture: %g (0.2)", o[16]);
    CHECK(o[20] == 4 && o[21] == 2 && o[22] == 4 && o[23] == 8, "sizes: %g %g %g %g (4 2 4 8)", o[20], o[21], o[22], o[23]);
    CHECK(o[24] == 0 && o[26] == 1, "an RGBA texture seen as BGRA: %g %g %g (0 0 1)", o[24], o[25], o[26]);
}

/* Compressed pictures whose blocks are not all squares, with two slices and two levels, some of the blocks at the edge not full:
 * every block has a colour of its own, goes in with replaceRegion, through a copy of the texture, and is read in a kernel. */
static void test_blocks(void) {
    static const struct { NSUInteger format; const char *name; int w, h, bytes; } kinds[] = {
        {180, "ETC2 RGB8", 4, 4, 8}, {204, "ASTC 4x4", 4, 4, 16}, {187, "ASTC 5x4 sRGB", 5, 4, 16}, {210, "ASTC 8x5", 8, 5, 16}, {211, "ASTC 8x6", 8, 6, 16}, {214, "ASTC 10x6", 10, 6, 16}, {218, "ASTC 12x12", 12, 12, 16}, {130, "BC1", 4, 4, 8}, {152, "BC7", 4, 4, 16}};
    enum { W = 45, H = 34 };
    id lib = library(HEAD "kernel void k(texture2d_array<float> t [[texture(0)]], device float4 *o [[buffer(0)]], constant uint2 &a [[buffer(1)]], uint2 p [[thread_position_in_grid]], uint2 n [[threads_per_grid]]) {\n"
        "  o[p.y * n.x + p.x] = t.read(p, a.x, a.y); }\n");
    id k = kernel_of(lib, "k"), out = buffer(W * H * 16);
    for (unsigned i = 0; i < sizeof(kinds) / sizeof(*kinds); i++) {
        if ((kinds[i].format == 130 || kinds[i].format == 152) && ![device supportsBCTextureCompression]) continue;
        id t = texture_with(3, kinds[i].format, W, H, 1, 2, 2, 1, nil), copy = texture_with(3, kinds[i].format, W, H, 1, 2, 2, 1, nil);
        id c = begin(), e = [c blitCommandEncoder];
        for (int l = 0; l < 2; l++)
            for (int s = 0; s < 2; s++) {
                uint8_t data[12 * 9 * 16];
                const int w = W >> l, h = H >> l, bw = (w + kinds[i].w - 1) / kinds[i].w, bh = (h + kinds[i].h - 1) / kinds[i].h;
                memset(data, 0, sizeof(data));
                for (int b = 0; b < bw * bh; b++) {
                    uint8_t *p = data + b * kinds[i].bytes, v = (uint8_t)((b * 7 + 80 * s + 30 * l) | 1); /* red; the other channels do not matter */
                    if (kinds[i].format == 180) p[0] = (uint8_t)((v >> 4) * 0x11); /* both halves of the block */
                    else if (kinds[i].format == 130) p[1] = v & 0xf8;
                    else if (kinds[i].format == 152) { const uint64_t x = 1 << 6 | (uint64_t)(v >> 1) << 7 | (uint64_t)(v >> 1) << 14 | 1ull << 63; memcpy(p, &x, 8), p[8] = 1; }
                    else memcpy(p, &(const uint64_t){0xFFFFFFFFFFFFFDFC}, 8), p[8] = p[9] = v;
                }
                [t replaceRegion:region(w, h) mipmapLevel:l slice:s withBytes:data bytesPerRow:bw * kinds[i].bytes bytesPerImage:bw * bh * kinds[i].bytes];
                [e copyFromTexture:t sourceSlice:s sourceLevel:l sourceOrigin:(MTLOrigin){0, 0, 0} sourceSize:size3(w, h, 1) toTexture:copy destinationSlice:s destinationLevel:l destinationOrigin:(MTLOrigin){0, 0, 0}];
            }
        [e endEncoding];
        if (!finish(kinds[i].name)) continue;
        int off = 0, first = -1;
        float is_ = 0, should = 0;
        for (int l = 0; l < 2; l++)
            for (int s = 0; s < 2; s++) {
                const uint32_t w = W >> l, h = H >> l, a[2] = {s, l};
                const int bw = ((int)w + kinds[i].w - 1) / kinds[i].w;
                e = [begin() computeCommandEncoder];
                [e setComputePipelineState:k];
                [e setTexture:copy atIndex:0];
                [e setBuffer:out offset:0 atIndex:0];
                [e setBytes:a length:8 atIndex:1];
                [e dispatchThreads:size3(w, h, 1) threadsPerThreadgroup:size3(8, 8, 1)];
                [e endEncoding];
                if (!finish(kinds[i].name)) return;
                const float *o = [out contents];
                for (int q = 0; q < (int)(w * h); q++) {
                    const int b = q / (int)w / kinds[i].h * bw + q % (int)w / kinds[i].w, v = ((b * 7 + 80 * s + 30 * l) | 1) & 255;
                    double x = kinds[i].format == 180 ? ((v >> 4) * 17 + 2 > 255 ? 255 : (v >> 4) * 17 + 2) / 255. : kinds[i].format == 130 ? (v >> 3) / 31. : v / 255.;
                    if (kinds[i].format == 187) x = x <= .04045 ? x / 12.92 : pow((x + .055) / 1.055, 2.4);
                    if (!near(o[4 * q], x, .006) && !off++) first = q + 10000 * s + 100000 * l, is_ = o[4 * q], should = (float)x;
                }
            }
        CHECK(!off, "%s, two slices and two levels: %d pixels wrong (%d: %g for %g)", kinds[i].name, off, first, is_, should);
    }
}

/* ---- a kernel that gets its inputs from buffers ---- */

static void test_stage_input(void) {
    id lib = library(HEAD "struct in { float3 p [[attribute(0)]]; float4 c [[attribute(3)]]; ushort2 n [[attribute(1)]]; };\n"
        "kernel void k(in v [[stage_in]], uint i [[thread_position_in_grid]], device float4 *o [[buffer(0)]]) { o[2 * i] = float4(v.p, v.n.y); o[2 * i + 1] = v.c; }\n");
    id d = object("MTLComputePipelineDescriptor"), s = [(id)objc_getClass("MTLStageInputOutputDescriptor") stageInputOutputDescriptor], error = nil;
    static const struct { int attribute; NSUInteger format, offset, buffer; } a[] = {{0, 30, 0, 5}, {1, 13, 12, 5}, {3, 9, 0, 6}}; /* float3, ushort2, uchar4 normalised */
    for (int i = 0; i < 3; i++) {
        id at = [[s attributes] objectAtIndexedSubscript:a[i].attribute];
        [at setFormat:a[i].format];
        [at setOffset:a[i].offset];
        [at setBufferIndex:a[i].buffer];
    }
    for (int i = 0; i < 2; i++) {
        id l = [[s layouts] objectAtIndexedSubscript:5 + i];
        [l setStride:i ? 4 : 16];
        [l setStepFunction:5]; /* the thread's x */
    }
    [d setComputeFunction:[lib newFunctionWithName:string("k")]];
    [d setStageInputDescriptor:s];
    id p = [device newComputePipelineStateWithDescriptor:d options:0 reflection:NULL error:&error];
    need(p, "a pipeline with a stage input descriptor", error);
    id places = buffer(16 * 20), colours = buffer(4 * 20), out = buffer(32 * 20), e = [begin() computeCommandEncoder];
    for (int i = 0; i < 20; i++) {
        memcpy((char *)[places contents] + 16 * i, (const float[3]){i, i * .5f, -i}, 12);
        memcpy((char *)[places contents] + 16 * i + 12, (const uint16_t[2]){9, (uint16_t)(i * 3)}, 4);
        memcpy((char *)[colours contents] + 4 * i, (const uint8_t[4]){255, (uint8_t)(i * 5), 0, 51}, 4);
    }
    [e setComputePipelineState:p];
    [e setBuffer:out offset:0 atIndex:0];
    [e setBuffer:places offset:0 atIndex:5];
    [e setBuffer:colours offset:0 atIndex:6];
    [e dispatchThreads:size3(20, 1, 1) threadsPerThreadgroup:size3(8, 1, 1)];
    [e endEncoding];
    if (!finish("stage input")) return;
    int off = 0;
    const float *o = [out contents];
    for (int i = 0; i < 20; i++, o += 8) off += o[0] != i || o[1] != i * .5f || o[2] != -i || o[3] != i * 3 || !near(o[4], 1, .001) || !near(o[5], i * 5 / 255., .001) || o[6] || !near(o[7], .2, .001);
    CHECK(!off, "a kernel's inputs out of two buffers: %d of 20 threads wrong", off);
}

/* ---- drawing ---- */

#define DRAWING HEAD "struct v { float4 p [[position]]; float4 c; };\nstruct in { packed_float4 p; packed_float4 c; };\n" \
    "vertex v vs(constant in *a [[buffer(0)]], uint i [[vertex_id]], uint n [[instance_id]]) { v o; o.p = float4(a[i].p); o.p.x += n; o.c = float4(a[i].c); return o; }\nfragment float4 fs(v i [[stage_in]]) { return i.c; }\n"
struct drawing { id pass, pipeline, colour, depth, resolved; };
static struct drawing drawing(id lib, const char *fs, NSUInteger samples, NSUInteger depth_format, int blend) {
    struct drawing d = {object("MTLRenderPassDescriptor"), nil, texture_with(samples > 1 ? 4 : 2, 70, 16, 16, 1, 1, 1, samples, nil), nil, nil};
    id p = object("MTLRenderPipelineDescriptor"), error = nil, a = [[p colorAttachments] objectAtIndexedSubscript:0], c = [[d.pass colorAttachments] objectAtIndexedSubscript:0];
    [p setVertexFunction:[lib newFunctionWithName:string("vs")]];
    [p setFragmentFunction:[lib newFunctionWithName:string(fs)]];
    [p setRasterSampleCount:samples];
    [a setPixelFormat:70];
    if (blend) [a setBlendingEnabled:1], [a setSourceRGBBlendFactor:4], [a setDestinationRGBBlendFactor:5], [a setSourceAlphaBlendFactor:1], [a setDestinationAlphaBlendFactor:5];
    [c setTexture:d.colour];
    [c setLoadAction:2];
    [c setStoreAction:1];
    [c setClearColor:(MTLClearColor){0, 0, 0, 1}];
    if (samples > 1) d.resolved = texture(70, 16, 16), [c setResolveTexture:d.resolved], [c setStoreAction:2];
    if (depth_format) {
        d.depth = texture_with(samples > 1 ? 4 : 2, depth_format, 16, 16, 1, 1, 1, samples, nil);
        [p setDepthAttachmentPixelFormat:depth_format];
        id z = [d.pass depthAttachment];
        [z setTexture:d.depth];
        [z setLoadAction:2];
        [z setClearDepth:1];
        if (depth_format == 260 || depth_format == 255) {
            [p setStencilAttachmentPixelFormat:depth_format];
            id s = [d.pass stencilAttachment];
            [s setTexture:d.depth];
            [s setLoadAction:2];
            [s setClearStencil:0];
        }
    }
    d.pipeline = [device newRenderPipelineStateWithDescriptor:p error:&error];
    need(d.pipeline, "render pipeline", error);
    return d;
}
static id pass_of(struct drawing d) {
    id e = [begin() renderCommandEncoderWithDescriptor:d.pass];
    need(e, "render pass", nil);
    [e setRenderPipelineState:d.pipeline];
    return e;
}
static const uint8_t *pixels(id t) {
    static uint8_t p[16 * 16 * 4];
    [t getBytes:p bytesPerRow:64 bytesPerImage:1024 fromRegion:region(16, 16) mipmapLevel:0 slice:0];
    return p;
}
static void square(float v[32], float x0, float y0, float x1, float y1, float z, float r, float g, float b, float a) { /* a strip */
    const float at[4][2] = {{x0, y0}, {x1, y0}, {x0, y1}, {x1, y1}};
    for (int i = 0; i < 4; i++) memcpy(v + 8 * i, (const float[8]){at[i][0], at[i][1], z, 1, r, g, b, a}, 32);
}
#define PIXEL(p, x, y) ((p) + 4 * (16 * (y) + (x)))
static int is(const uint8_t *p, int r, int g, int b) { return abs(p[0] - r) <= 2 && abs(p[1] - g) <= 2 && abs(p[2] - b) <= 2; }

static void test_draw(void) {
    id lib = library(DRAWING);
    struct drawing d = drawing(lib, "fs", 1, 0, 1);
    float v[64];
    square(v, -1, -1, 0, 1, .5f, 1, 0, 0, 1);
    square(v + 32, -1, -1, 1, 0, .5f, 0, 1, 0, .5f); /* half see-through over the lower half */
    id b = buffer(4096), e = pass_of(d);
    memcpy([b contents], v, sizeof(v));
    [e setVertexBuffer:b offset:0 atIndex:0];
    [e drawPrimitives:4 vertexStart:0 vertexCount:4];
    [e drawPrimitives:4 vertexStart:4 vertexCount:4];
    [e endEncoding];
    if (finish("draw")) {
        const uint8_t *p = pixels(d.colour);
        CHECK(is(PIXEL(p, 2, 2), 255, 0, 0) && is(PIXEL(p, 12, 2), 0, 0, 0) && is(PIXEL(p, 2, 13), 128, 128, 0) && is(PIXEL(p, 12, 13), 0, 128, 0), "two squares, one see-through: %d,%d,%d %d,%d,%d %d,%d,%d", PIXEL(p, 2, 2)[0], PIXEL(p, 2, 2)[1], PIXEL(p, 2, 2)[2],
              PIXEL(p, 2, 13)[0], PIXEL(p, 2, 13)[1], PIXEL(p, 2, 13)[2], PIXEL(p, 12, 13)[0], PIXEL(p, 12, 13)[1], PIXEL(p, 12, 13)[2]);
    }
    /* one narrow square: instances move it to the right by 1, that is 8 pixels */
    square(v, -1, -1, -.5f, 1, .5f, 1, 1, 1, 1);
    memcpy((char *)[b contents] + 32 * 5, v, 128); /* vertices 5 to 8 */
    uint16_t *index = (uint16_t *)((char *)[b contents] + 2048);
    for (int i = 0; i < 4; i++) index[i + 2] = (uint16_t)(i + 2);
    uint32_t *args = (uint32_t *)((char *)[b contents] + 3072);
    memcpy(args, (const uint32_t[4]){4, 2, 5, 0}, 16);        /* vertices, instances, first vertex, first instance */
    memcpy(args + 4, (const uint32_t[5]){4, 2, 2, 3, 0}, 20); /* indices, instances, first index, base vertex, first instance */
    memcpy(args + 12, (const uint32_t[4]){4, 1, 5, 1}, 16);
    for (int way = 0; way < 5; way++) {
        static const char *const names[] = {"two instances", "indices with a base vertex", "an indirect draw", "an indirect draw with indices", "an indirect draw from instance 1"};
        e = pass_of(d);
        [e setVertexBuffer:b offset:0 atIndex:0];
        if (way == 0) [e drawPrimitives:4 vertexStart:5 vertexCount:4 instanceCount:2 baseInstance:0];
        if (way == 1) [e drawIndexedPrimitives:4 indexCount:4 indexType:0 indexBuffer:b indexBufferOffset:2048 + 4 instanceCount:2 baseVertex:3 baseInstance:0];
        if (way == 2) [e drawPrimitives:4 indirectBuffer:b indirectBufferOffset:3072];
        if (way == 3) [e drawIndexedPrimitives:4 indexType:0 indexBuffer:b indexBufferOffset:2048 indirectBuffer:b indirectBufferOffset:3072 + 16];
        if (way == 4) [e drawPrimitives:4 indirectBuffer:b indirectBufferOffset:3072 + 48];
        [e endEncoding];
        if (!finish(names[way])) continue;
        const uint8_t *p = pixels(d.colour);
        const int left = PIXEL(p, 1, 8)[0], gap = PIXEL(p, 6, 8)[0], right = PIXEL(p, 9, 8)[0];
        CHECK(left == (way == 4 ? 0 : 255) && !gap && right == 255, "%s: %d %d %d (%d 0 255)", names[way], left, gap, right, way == 4 ? 0 : 255);
    }
    /* what is cut off */
    e = pass_of(d);
    square(v, -1, -1, 1, 1, .5f, 1, 1, 1, 1);
    [e setVertexBytes:v length:128 atIndex:0];
    [e setViewport:(MTLViewport){0, 0, 8, 16, 0, 1}];
    [e setScissorRect:(MTLScissorRect){4, 4, 12, 4}];
    [e drawPrimitives:4 vertexStart:0 vertexCount:4];
    [e endEncoding];
    if (finish("scissor")) {
        const uint8_t *p = pixels(d.colour);
        int n = 0;
        for (int i = 0; i < 256; i++) n += p[4 * i] == 255;
        CHECK(n == 16 && PIXEL(p, 4, 4)[0] && PIXEL(p, 7, 7)[0], "viewport and scissors leave %d pixels (16)", n);
    }
}

static id depth_state(NSUInteger compare, _Bool write, NSUInteger stencil, NSUInteger pass) {
    id d = object("MTLDepthStencilDescriptor"), s = object("MTLStencilDescriptor");
    [d setDepthCompareFunction:compare];
    [d setDepthWriteEnabled:write];
    [s setStencilCompareFunction:stencil];
    [s setDepthStencilPassOperation:pass];
    [d setFrontFaceStencil:s];
    [d setBackFaceStencil:s];
    return [device newDepthStencilStateWithDescriptor:d];
}
static void test_depth(void) {
    id lib = library(DRAWING);
    static const NSUInteger kinds[] = {250, 252, 260};
    for (int k = 0; k < 3; k++) for (NSUInteger samples = 1; samples <= 4; samples *= 4) {
        const int stencil = kinds[k] == 260;
        struct drawing d = drawing(lib, "fs", samples, kinds[k], 0);
        float near_[32], far_[32];
        square(near_, -1, -1, 0, 1, .25f, 1, 0, 0, 1);
        square(far_, -1, -1, 1, 1, .75f, 0, 1, 0, 1);
        id e = pass_of(d);
        [e setDepthStencilState:depth_state(1, 1, 7, stencil ? 2 : 0)]; /* less; the stencil gets 3 */
        [e setStencilReferenceValue:3];
        [e setVertexBytes:near_ length:128 atIndex:0];
        [e drawPrimitives:4 vertexStart:0 vertexCount:4];
        [e setDepthStencilState:depth_state(1, 1, 7, 0)];
        [e setVertexBytes:far_ length:128 atIndex:0];
        [e drawPrimitives:4 vertexStart:0 vertexCount:4];
        if (stencil) { /* blue where the stencil is 3 */
            square(far_, -1, -1, 1, 0, .1f, 0, 0, 1, 1);
            [e setDepthStencilState:depth_state(7, 0, 2, 0)];
            [e setVertexBytes:far_ length:128 atIndex:0];
            [e drawPrimitives:4 vertexStart:0 vertexCount:4];
        }
        [e endEncoding];
        if (!finish("depth")) continue;
        const uint8_t *p = pixels(samples > 1 ? d.resolved : d.colour), *a = PIXEL(p, 3, 3), *b = PIXEL(p, 12, 3), *c = PIXEL(p, 3, 12), *f = PIXEL(p, 12, 12);
        CHECK(is(a, 255, 0, 0) && is(b, 0, 255, 0) && (stencil ? is(c, 0, 0, 255) : is(c, 255, 0, 0)) && is(f, 0, 255, 0), "depth format %lu, %lu samples: %d,%d,%d %d,%d,%d %d,%d,%d %d,%d,%d", kinds[k], samples, a[0], a[1], a[2], b[0], b[1], b[2], c[0], c[1], c[2], f[0], f[1], f[2]);
    }
}

static void test_samples(void) { /* the edge at x = 8.5 pixels covers half of the samples of column 8 */
    id lib = library(DRAWING "fragment float4 each(v i [[stage_in]], uint s [[sample_id]]) { return s == 0 ? float4(1) : float4(0, 0, 0, 1); }\n");
    float v[32];
    for (int way = 0; way < 2; way++) {
        struct drawing d = drawing(lib, way ? "each" : "fs", 4, 0, 0);
        square(v, -1, -1, way ? 1 : .0625f, 1, .5f, 1, 1, 1, 1);
        id e = pass_of(d);
        [e setVertexBytes:v length:128 atIndex:0];
        [e drawPrimitives:4 vertexStart:0 vertexCount:4];
        [e endEncoding];
        if (!finish("samples")) continue;
        const uint8_t *p = pixels(d.resolved);
        if (way) CHECK(is(PIXEL(p, 5, 5), 64, 64, 64), "one of four samples is white, by sample_id: %d (64)", PIXEL(p, 5, 5)[0]);
        else CHECK(PIXEL(p, 7, 5)[0] == 255 && is(PIXEL(p, 8, 5), 128, 128, 128) && !PIXEL(p, 9, 5)[0], "an edge through a pixel, resolved from 4 samples: %d %d %d (255 128 0)", PIXEL(p, 7, 5)[0], PIXEL(p, 8, 5)[0], PIXEL(p, 9, 5)[0]);
    }
}

/* ---- the rest of what applications draw with ---- */

static id sketch(id lib, const char *vs, const char *fs) { /* a pipeline's description, for a target of format 70 */
    id p = object("MTLRenderPipelineDescriptor");
    [p setVertexFunction:[lib newFunctionWithName:string(vs)]];
    [p setFragmentFunction:[lib newFunctionWithName:string(fs)]];
    [[[p colorAttachments] objectAtIndexedSubscript:0] setPixelFormat:70];
    return p;
}
static id pipeline_of(id sketch_) {
    id error = nil, p = [device newRenderPipelineStateWithDescriptor:sketch_ error:&error];
    need(p, "render pipeline", error);
    return p;
}
static int lit(id t) { /* pixels with any colour */
    const uint8_t *p = pixels(t);
    int n = 0;
    for (int i = 0; i < 256; i++) n += p[4 * i] || p[4 * i + 1] || p[4 * i + 2];
    return n;
}

static void test_shapes(void) {
    id lib = library(DRAWING
        "struct w { float4 p [[position]]; float size [[point_size]]; };\nvertex w dot(constant in *a [[buffer(0)]], uint i [[vertex_id]]) { return {float4(a[i].p), 4}; }\n"
        "fragment float4 inside(float2 c [[point_coord]]) { return float4(c, 1, 1); }\n"
        "struct x { float4 p [[position]]; float d [[clip_distance]] [1]; };\nvertex x cut(constant in *a [[buffer(0)]], uint i [[vertex_id]]) { x o; o.p = float4(a[i].p); o.d[0] = o.p.x; return o; }\n"
        "fragment float4 white() { return 1; }\nfragment float4 place(float4 p [[position]]) { return float4(p.xy / 16, p.z, 1); }\n");
    struct drawing d = drawing(lib, "fs", 1, 252, 0);
    float v[64], full[32];
    square(full, -1, -1, 1, 1, .5f, 1, 1, 1, 1);
    id colour = object("MTLRenderPassDescriptor"), a = [[colour colorAttachments] objectAtIndexedSubscript:0]; /* without depth */
    [a setTexture:d.colour];
    [a setLoadAction:2];
    [a setStoreAction:1];
    struct drawing flat = {colour, pipeline_of(sketch(lib, "dot", "inside")), d.colour, nil, nil};

    id e = pass_of(flat);
    [e setVertexBytes:(const float[8]){0, 0, .5f, 1, 1, 1, 1, 1} length:32 atIndex:0];
    [e drawPrimitives:0 vertexStart:0 vertexCount:1];
    [e endEncoding];
    if (finish("a point")) {
        const uint8_t *p = pixels(d.colour);
        CHECK(lit(d.colour) == 16 && is(PIXEL(p, 6, 6), 32, 32, 255) && is(PIXEL(p, 9, 7), 223, 96, 255), "a point of 4 x 4 pixels has %d (16), its corner is at %d %d (32 32), another place at %d %d (223 96)", lit(d.colour), PIXEL(p, 6, 6)[0], PIXEL(p, 6, 6)[1], PIXEL(p, 9, 7)[0], PIXEL(p, 9, 7)[1]);
    }
    flat.pipeline = pipeline_of(sketch(lib, "vs", "white"));
    for (int strip = 0; strip < 2; strip++) { /* pixels 2 to 12 of row 5, and with the strip on to row 12 */
        const float line[24] = {-.6875f, .3125f, .5f, 1, 1, 1, 1, 1, .5625f, .3125f, .5f, 1, 1, 1, 1, 1, .5625f, -.5625f, .5f, 1, 1, 1, 1, 1};
        e = pass_of(flat);
        [e setVertexBytes:line length:96 atIndex:0];
        [e drawPrimitives:1 + strip vertexStart:0 vertexCount:2 + strip];
        [e endEncoding];
        if (!finish("lines")) continue;
        const uint8_t *p = pixels(d.colour);
        const int n = lit(d.colour), want = strip ? 17 : 10;
        CHECK(n >= want && n <= want + 1 && PIXEL(p, 7, 5)[0], "a line%s has %d pixels (%d or one more)", strip ? " strip" : "", n, want);
    }
    /* two squares in one strip of indices, with a cut between them */
    square(v, -1, -1, -.5f, 1, .5f, 1, 1, 1, 1), square(v + 32, .5f, -1, 1, 1, .5f, 1, 1, 1, 1);
    for (int wide = 0; wide < 2; wide++) {
        id index = buffer(64);
        for (int i = 0; i < 9; i++) {
            const uint32_t n = i == 4 ? 0xffffffffu : (uint32_t)(i - (i > 4));
            if (wide) ((uint32_t *)[index contents])[i] = n; else ((uint16_t *)[index contents])[i] = (uint16_t)n;
        }
        e = pass_of(flat);
        [e setVertexBytes:v length:256 atIndex:0];
        [e drawIndexedPrimitives:4 indexCount:9 indexType:wide indexBuffer:index indexBufferOffset:0 instanceCount:1 baseVertex:0 baseInstance:0];
        [e endEncoding];
        if (finish("a cut in a strip")) CHECK(lit(d.colour) == 128, "a strip with a cut, %d-bit indices: %d pixels (128)", wide ? 32 : 16, lit(d.colour));
    }
    for (int way = 0; way < 4; way++) { /* the square runs against the clock. Metal's front is with it, unless told */
        e = pass_of(flat);
        [e setVertexBytes:full length:128 atIndex:0];
        [e setFrontFacingWinding:way >> 1];
        [e setCullMode:1 + (way & 1)];
        [e drawPrimitives:4 vertexStart:0 vertexCount:4];
        [e endEncoding];
        if (finish("cull")) CHECK(lit(d.colour) == (way == 0 || way == 3 ? 256 : 0), "front %s the clock, no %s: %d pixels (%d)", way >> 1 ? "against" : "with", way & 1 ? "back" : "front", lit(d.colour), way == 0 || way == 3 ? 256 : 0);
    }
    e = pass_of(flat);
    [e setVertexBytes:full length:128 atIndex:0];
    [e setTriangleFillMode:1];
    [e drawPrimitives:4 vertexStart:0 vertexCount:4];
    [e endEncoding];
    if (finish("only lines")) CHECK(lit(d.colour) >= 16 && !PIXEL(pixels(d.colour), 3, 8)[0], "triangles as lines: %d pixels, inside %d (0)", lit(d.colour), PIXEL(pixels(d.colour), 3, 8)[0]);
    flat.pipeline = pipeline_of(sketch(lib, "cut", "white"));
    e = pass_of(flat);
    [e setVertexBytes:full length:128 atIndex:0];
    [e drawPrimitives:4 vertexStart:0 vertexCount:4];
    [e endEncoding];
    if (finish("clip distance")) CHECK(lit(d.colour) == 128 && !PIXEL(pixels(d.colour), 7, 8)[0], "a clip distance leaves %d pixels (128)", lit(d.colour));
    flat.pipeline = pipeline_of(sketch(lib, "vs", "place"));
    e = pass_of(flat);
    [e setVertexBytes:full length:128 atIndex:0];
    [e drawPrimitives:4 vertexStart:0 vertexCount:4];
    [e endEncoding];
    if (finish("position")) { const uint8_t *p = PIXEL(pixels(d.colour), 3, 5); CHECK(is(p, 56, 88, 128), "[[position]] in pixel 3, 5: %d %d %d (56 88 128: the pixel's middle)", p[0], p[1], p[2]); }
    /* the same depth again passes "less" only with a bias */
    for (int bias = 0; bias < 2; bias++) {
        float red[32];
        square(red, -1, -1, 1, 1, .5f, 1, 0, 0, 1);
        e = pass_of(d);
        [e setDepthStencilState:depth_state(1, 1, 7, 0)];
        [e setVertexBytes:full length:128 atIndex:0];
        [e drawPrimitives:4 vertexStart:0 vertexCount:4];
        if (bias) [e setDepthBias:-1000 slopeScale:0 clamp:0];
        [e setVertexBytes:red length:128 atIndex:0];
        [e drawPrimitives:4 vertexStart:0 vertexCount:4];
        [e endEncoding];
        if (finish("depth bias")) CHECK(PIXEL(pixels(d.colour), 8, 8)[1] == (bias ? 0 : 255), "the same depth %s bias: green %d (%d)", bias ? "with a" : "without", PIXEL(pixels(d.colour), 8, 8)[1], bias ? 0 : 255);
    }
}

static double factor(int f, int c, const double *s, const double *d, const double *k) {
    switch (f) {
    case 0: return 0; case 1: return 1; case 2: return s[c]; case 3: return 1 - s[c]; case 4: return s[3]; case 5: return 1 - s[3]; case 6: return d[c]; case 7: return 1 - d[c];
    case 8: return d[3]; case 9: return 1 - d[3]; case 10: return c == 3 ? 1 : s[3] < 1 - d[3] ? s[3] : 1 - d[3]; case 11: return k[c]; case 12: return 1 - k[c]; case 13: return k[3]; default: return 1 - k[3];
    }
}
static void test_blend(void) {
    id lib = library(DRAWING "struct two { float4 a [[color(0)]]; float4 b [[color(1)]]; };\nfragment two both(v i [[stage_in]]) { return {i.c, i.c.bgra}; }\n");
    static const double src[4] = {.8, .4, .2, .5}, dst[4] = {.2, .6, .4, .6}, constant_[4] = {.1, .5, .9, .3};
    struct drawing d = drawing(lib, "fs", 1, 0, 0);
    [[[d.pass colorAttachments] objectAtIndexedSubscript:0] setClearColor:(MTLClearColor){dst[0], dst[1], dst[2], dst[3]}];
    float v[32];
    square(v, -1, -1, 1, 1, .5f, (float)src[0], (float)src[1], (float)src[2], (float)src[3]);
    int off = 0, all = 0;
    char first[120] = "";
    for (int i = 0; i < 40; i++) { /* every operation with every factor on both sides, not every pair */
        const int op = i % 5, sf = i < 15 ? i : (i * 7) % 15, df = i < 15 ? (i * 4 + 1) % 15 : (i * 11 + 3) % 15;
        id s = sketch(lib, "vs", "fs"), a = [[s colorAttachments] objectAtIndexedSubscript:0];
        [a setBlendingEnabled:1];
        [a setRgbBlendOperation:op];
        [a setAlphaBlendOperation:op];
        [a setSourceRGBBlendFactor:sf];
        [a setSourceAlphaBlendFactor:sf];
        [a setDestinationRGBBlendFactor:df];
        [a setDestinationAlphaBlendFactor:df];
        d.pipeline = pipeline_of(s);
        id e = pass_of(d);
        [e setBlendColorRed:.1f green:.5f blue:.9f alpha:.3f];
        [e setVertexBytes:v length:128 atIndex:0];
        [e drawPrimitives:4 vertexStart:0 vertexCount:4];
        [e endEncoding];
        if (!finish("blend")) return;
        const uint8_t *p = PIXEL(pixels(d.colour), 5, 5);
        for (int c = 0; c < 4; c++, all++) {
            const double x = src[c] * factor(sf, c, src, dst, constant_), y = dst[c] * factor(df, c, src, dst, constant_);
            double r = op == 0 ? x + y : op == 1 ? x - y : op == 2 ? y - x : op == 3 ? (src[c] < dst[c] ? src[c] : dst[c]) : src[c] > dst[c] ? src[c] : dst[c];
            r = r < 0 ? 0 : r > 1 ? 1 : r;
            if (!near(p[c], r * 255, 2.5) && !off++) snprintf(first, sizeof(first), "; the first: operation %d, factors %d %d, channel %d is %d (%d)", op, sf, df, c, p[c], (int)(r * 255 + .5));
        }
    }
    CHECK(!off, "40 ways to blend: %d of %d values wrong%s", off, all, first);
    for (int mask = 0; mask < 16; mask += 5) {
        id s = sketch(lib, "vs", "fs");
        [[[s colorAttachments] objectAtIndexedSubscript:0] setWriteMask:mask];
        d.pipeline = pipeline_of(s);
        id e = pass_of(d);
        [e setVertexBytes:v length:128 atIndex:0];
        [e drawPrimitives:4 vertexStart:0 vertexCount:4];
        [e endEncoding];
        if (!finish("write mask")) return;
        const uint8_t *p = PIXEL(pixels(d.colour), 5, 5);
        int good = 1;
        for (int c = 0; c < 4; c++) good &= near(p[c], 255 * (mask & 8 >> c ? src[c] : dst[c]), 1.5);
        CHECK(good, "write mask %d: %d %d %d %d", mask, p[0], p[1], p[2], p[3]);
    }
    id s = sketch(lib, "vs", "both"), second = texture(115, 16, 16), t = [[d.pass colorAttachments] objectAtIndexedSubscript:1];
    [[[s colorAttachments] objectAtIndexedSubscript:1] setPixelFormat:115];
    [t setTexture:second];
    [t setLoadAction:2];
    [t setStoreAction:1];
    d.pipeline = pipeline_of(s);
    id e = pass_of(d);
    [e setVertexBytes:v length:128 atIndex:0];
    [e drawPrimitives:4 vertexStart:0 vertexCount:4];
    [e endEncoding];
    if (!finish("two targets")) return;
    static uint16_t h[16 * 16 * 4];
    [second getBytes:h bytesPerRow:128 bytesPerImage:2048 fromRegion:region(16, 16) mipmapLevel:0 slice:0];
    const uint8_t *p = PIXEL(pixels(d.colour), 5, 5);
    const uint16_t *q = h + 4 * (16 * 5 + 5); /* .2 .4 .8 .5 as halves */
    CHECK(is(p, 204, 102, 51) && abs(q[0] - 0x3266) < 3 && abs(q[1] - 0x3666) < 3 && abs(q[2] - 0x3a66) < 3 && q[3] == 0x3800, "two targets of different formats: %d %d %d (204 102 51), %04x %04x %04x %04x (3266 3666 3a66 3800)", p[0], p[1], p[2], q[0], q[1], q[2], q[3]);
}

static void test_sampling(void) {
    id lib = library(HEAD "kernel void edge(texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]], device float *o [[buffer(0)]], uint i [[thread_position_in_grid]]) { o[i] = t.sample(s, float2((float(i) - 5.5) / 4, .5), level(0)).x; }\n"
        "kernel void shade(depth2d<float> t [[texture(0)]], sampler s [[sampler(0)]], device float *o [[buffer(0)]], uint i [[thread_position_in_grid]]) { o[i] = t.sample_compare(s, float2(.5), i * .25 + .125, level(0)); }\n"
        "kernel void more(texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]], device float4 *o [[buffer(0)]]) { o[0] = t.gather(s, float2(.5)); o[1] = t.sample(s, float2(.125, .5), level(0), int2(2, 0));\n"
        "  o[2] = t.sample(s, float2(.5), level(1)); o[3] = t.sample(s, float2(.5), level(.5)); }\n");
    id t = texture(70, 4, 1), out = buffer(256);
    const uint8_t row[16] = {10, 0, 0, 255, 20, 0, 0, 255, 30, 0, 0, 255, 40, 0, 0, 255};
    [t replaceRegion:region(4, 1) mipmapLevel:0 slice:0 withBytes:row bytesPerRow:16 bytesPerImage:16];
    static const struct { const char *name; int mode, want[16]; } modes[] = { /* places -6 to 9 */
        {"clamp to edge", 0, {10, 10, 10, 10, 10, 10, 10, 20, 30, 40, 40, 40}}, {"repeat", 2, {30, 40, 10, 20, 30, 40, 10, 20, 30, 40, 10, 20}},
        {"mirrored repeat", 3, {30, 40, 40, 30, 20, 10, 10, 20, 30, 40, 40, 30}}, {"clamp to zero", 4, {0, 0, 0, 0, 0, 0, 10, 20, 30, 40, 0, 0}}, {"mirror, clamp to edge", 1, {40, 40, 40, 30, 20, 10, 10, 20, 30, 40, 40, 40}}};
    id k = kernel_of(lib, "edge");
    for (unsigned m = 0; m < sizeof(modes) / sizeof(*modes); m++) {
        id s = object("MTLSamplerDescriptor");
        [s setSAddressMode:modes[m].mode];
        [s setTAddressMode:modes[m].mode];
        id e = [begin() computeCommandEncoder];
        [e setBuffer:out offset:0 atIndex:0];
        [e setTexture:t atIndex:0];
        [e setSamplerState:[device newSamplerStateWithDescriptor:s] atIndex:0];
        if (!run_kernel(k, e, size3(1, 1, 1), size3(12, 1, 1), modes[m].name)) continue;
        const float *o = [out contents];
        int off = 0;
        for (int i = 0; i < 12; i++) off += !near(o[i] * 255, modes[m].want[i], .5);
        CHECK(!off, "%s: %d of 12 places wrong (%g %g %g %g ... %g %g)", modes[m].name, off, o[0] * 255, o[1] * 255, o[2] * 255, o[3] * 255, o[10] * 255, o[11] * 255);
    }
    /* a shadow map: all of it at .5 */
    id depth = texture(252, 16, 16), pass = object("MTLRenderPassDescriptor"), z = [pass depthAttachment], s = object("MTLSamplerDescriptor");
    [z setTexture:depth];
    [z setLoadAction:2];
    [z setStoreAction:1];
    [z setClearDepth:.5];
    id c = begin();
    [[c renderCommandEncoderWithDescriptor:pass] endEncoding];
    [s setCompareFunction:1];
    id e = [c computeCommandEncoder];
    [e setBuffer:out offset:0 atIndex:0];
    [e setTexture:depth atIndex:0];
    [e setSamplerState:[device newSamplerStateWithDescriptor:s] atIndex:0];
    if (run_kernel(kernel_of(lib, "shade"), e, size3(1, 1, 1), size3(4, 1, 1), "compare")) {
        const float *o = [out contents];
        CHECK(o[0] == 1 && o[1] == 1 && o[2] == 0 && o[3] == 0, "compared with a depth of .5: %g %g %g %g (1 1 0 0)", o[0], o[1], o[2], o[3]);
    }
    id two = texture_with(2, 70, 4, 4, 1, 1, 2, 1, nil);
    uint8_t a[64], b[16];
    for (int i = 0; i < 16; i++) a[4 * i] = (uint8_t)(10 * i), a[4 * i + 1] = a[4 * i + 2] = 0, a[4 * i + 3] = 255;
    memset(b, 255, 16);
    [two replaceRegion:region(4, 4) mipmapLevel:0 slice:0 withBytes:a bytesPerRow:16 bytesPerImage:64];
    [two replaceRegion:region(2, 2) mipmapLevel:1 slice:0 withBytes:b bytesPerRow:8 bytesPerImage:16];
    s = object("MTLSamplerDescriptor");
    [s setMinFilter:1];
    [s setMagFilter:1];
    [s setMipFilter:2];
    e = [begin() computeCommandEncoder];
    [e setBuffer:out offset:0 atIndex:0];
    [e setTexture:two atIndex:0];
    [e setSamplerState:[device newSamplerStateWithDescriptor:s] atIndex:0];
    if (!run_kernel(kernel_of(lib, "more"), e, size3(1, 1, 1), size3(1, 1, 1), "gather")) return;
    const float *o = [out contents]; /* the middle lies between 50, 60, 90 and 100 */
    CHECK(near(o[0] * 255, 90, .5) && near(o[1] * 255, 100, .5) && near(o[2] * 255, 60, .5) && near(o[3] * 255, 50, .5), "gather: %g %g %g %g (90 100 60 50)", o[0] * 255, o[1] * 255, o[2] * 255, o[3] * 255);
    CHECK(near(o[4] * 255, 80, 1), "an offset of two pixels: %g (80)", o[4] * 255);
    CHECK(o[8] == 1 && near(o[12] * 255, 165, 2), "level 1: %g (1), between the levels: %g (165)", o[8], o[12] * 255);
}

static void test_targets(void) {
    id lib = library(DRAWING);
    struct drawing d = drawing(lib, "fs", 1, 0, 0);
    float v[64];
    square(v, -1, -1, 1, 1, .5f, 1, 0, 0, 1), square(v + 32, -1, -1, 0, 1, .5f, 0, 1, 0, 1);
    id b = buffer(4096), seen = buffer(64);
    memcpy([b contents], v, sizeof(v));
    for (int pass = 1; pass <= 3; pass++) { /* nothing changes from one to the next */
        id e = pass_of(d);
        [e setVertexBuffer:b offset:0 atIndex:0];
        [e drawPrimitives:4 vertexStart:0 vertexCount:4];
        [e endEncoding];
        if (finish("again")) CHECK(is(PIXEL(pixels(d.colour), 9, 9), 255, 0, 0) && lit(d.colour) == 256, "pass %d with the same pipeline and buffer: %d pixels (256)", pass, lit(d.colour));
    }
    /* only into level 1 of slice 1 */
    id t = texture_with(3, 70, 32, 32, 1, 2, 2, 1, nil), into = object("MTLRenderPassDescriptor"), a = [[into colorAttachments] objectAtIndexedSubscript:0], c = begin();
    for (int s = 0; s < 2; s++) for (int l = 0; l < 2; l++) {
        id clear = object("MTLRenderPassDescriptor"), x = [[clear colorAttachments] objectAtIndexedSubscript:0];
        [x setTexture:t];
        [x setSlice:s];
        [x setLevel:l];
        [x setLoadAction:2];
        [x setStoreAction:1];
        [x setClearColor:(MTLClearColor){0, 0, (s * 2 + l + 1) * .2, 1}];
        [[c renderCommandEncoderWithDescriptor:clear] endEncoding];
    }
    [a setTexture:t];
    [a setSlice:1];
    [a setLevel:1];
    [a setLoadAction:1];
    [a setStoreAction:1];
    id e = [c renderCommandEncoderWithDescriptor:into];
    [e setRenderPipelineState:d.pipeline];
    [e setVertexBuffer:b offset:128 atIndex:0];
    [e drawPrimitives:4 vertexStart:0 vertexCount:4];
    [e endEncoding];
    if (finish("a level of a slice")) {
        static uint8_t p[32 * 32 * 4];
        int good = 1;
        for (int s = 0; s < 2; s++) for (int l = 0; l < 2; l++) {
            const int n = 32 >> l;
            [t getBytes:p bytesPerRow:4 * n bytesPerImage:4 * n * n fromRegion:region(n, n) mipmapLevel:l slice:s];
            const uint8_t *left = p + 4 * (n * 3 + 2), *right = p + 4 * (n * 3 + n - 2);
            good &= is(right, 0, 0, 51 * (s * 2 + l + 1)) && (s && l ? is(left, 0, 255, 0) : is(left, 0, 0, 51 * (s * 2 + l + 1)));
        }
        CHECK(good, "drawn into level 1 of slice 1, the other levels and slices as they were");
    }
    /* how many pixels were seen */
    memset([seen contents], 0xee, 64);
    [d.pass setVisibilityResultBuffer:seen];
    e = pass_of(d);
    [e setVertexBuffer:b offset:0 atIndex:0];
    [e setVisibilityResultMode:2 offset:0];
    [e drawPrimitives:4 vertexStart:0 vertexCount:4];
    [e setVisibilityResultMode:2 offset:8];
    [e drawPrimitives:4 vertexStart:4 vertexCount:4];
    [e setVisibilityResultMode:1 offset:16];
    [e drawPrimitives:4 vertexStart:4 vertexCount:4];
    [e setVisibilityResultMode:1 offset:24];
    [e setScissorRect:(MTLScissorRect){12, 0, 4, 4}];
    [e drawPrimitives:4 vertexStart:4 vertexCount:4];
    [e setVisibilityResultMode:0 offset:0];
    [e endEncoding];
    if (finish("visibility")) {
        const uint64_t *n = [seen contents];
        CHECK(n[0] == 256 && n[1] == 128 && n[2] && !n[3], "pixels seen: %lu (256), %lu (128), %lu (not 0), %lu (0)", (unsigned long)n[0], (unsigned long)n[1], (unsigned long)n[2], (unsigned long)n[3]);
    }
}

static void test_fragment_arguments(void) {
    id lib = library(DRAWING "struct args { texture2d<float> t [[id(0)]]; float4 add [[id(1)]]; sampler s [[id(2)]]; constant float4 *b [[id(3)]]; };\n"
        "fragment float4 fa(v i [[stage_in]], constant args &a [[buffer(2)]]) { return a.t.sample(a.s, float2(.5)) + a.add + a.b[0]; }\n");
    struct drawing d = drawing(lib, "fa", 1, 0, 0);
    id encoder = [[lib newFunctionWithName:string("fa")] newArgumentEncoderWithBufferIndex:2];
    need(encoder, "argument encoder", nil);
    id bytes = buffer([encoder encodedLength]), t = colour(.2f, 0, 0, 0, nil), b = buffer(64);
    memcpy([b contents], (const float[4]){0, 0, .6f, 0}, 16);
    [encoder setArgumentBuffer:bytes offset:0];
    [encoder setTexture:t atIndex:0];
    memcpy([encoder constantDataAtIndex:1], (const float[4]){0, .4f, 0, 1}, 16);
    [encoder setSamplerState:sampler(0) atIndex:2];
    [encoder setBuffer:b offset:0 atIndex:3];
    float v[32];
    square(v, -1, -1, 1, 1, .5f, 0, 0, 0, 0);
    id e = pass_of(d);
    [e setVertexBytes:v length:128 atIndex:0];
    [e setFragmentBuffer:bytes offset:0 atIndex:2];
    [e useResource:t usage:1 stages:2];
    [e useResource:b usage:1 stages:2];
    [e drawPrimitives:4 vertexStart:0 vertexCount:4];
    [e endEncoding];
    if (!finish("argument buffer in a fragment function")) return;
    const uint8_t *p = PIXEL(pixels(d.colour), 8, 8);
    CHECK(is(p, 51, 102, 153), "texture, constant, sampler and buffer: %d %d %d (51 102 153)", p[0], p[1], p[2]);
}

static const struct { const char *name; void (*run)(void); } tests[] = {
    {"claims", test_claims}, {"compute", test_compute}, {"constants", test_constants}, {"order", test_order}, {"arguments", test_arguments}, {"formats", test_formats}, {"textures", test_textures}, {"blocks", test_blocks}, {"stage_input", test_stage_input},
    {"draw", test_draw}, {"depth", test_depth}, {"samples", test_samples}, {"shapes", test_shapes}, {"blend", test_blend}, {"sampling", test_sampling}, {"targets", test_targets}, {"fragment_arguments", test_fragment_arguments},
};
/* Without CoreGraphics a program gets no default device: Apple's documentation of the function. So this one is linked with it, as every
 * application is. */
static int find_device(int say) {
    id all = MTLCopyAllDevices();
    const unsigned long count = [all count];
    device = MTLCreateSystemDefaultDevice();
    if (say || !device) printf("%s device: main display %u, %lu devices, default %s\n", device ? "ok " : "OFF", CGMainDisplayID(), count, device ? [[device name] UTF8String] : "none");
    if (!device && count) device = [all firstObject];
    return device != nil;
}
int main(int argc, char **argv) {
    const unsigned count = sizeof(tests) / sizeof(*tests);
    if (argc < 2) {
        printf("device\n");
        for (unsigned i = 0; i < count; i++) printf("%s\n", tests[i].name);
        return 0;
    }
    void *pool = objc_autoreleasePoolPush();
    running = "device";
    if (!find_device(!strcmp(argv[1], "device"))) return 1;
    queue = [device newCommandQueue];
    for (int a = 1; a < argc; a++)
        for (unsigned i = 0; i < count; i++)
            if (!strcmp(argv[a], tests[i].name)) running = tests[i].name, tests[i].run();
    objc_autoreleasePoolPop(pool);
    return bad != 0;
}
