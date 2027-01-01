/* SPDX-License-Identifier: MIT */
/* One small check for each thing that a program can ask the device about and that no other test needs anyway. Each is a process of its own, as a shader that doesn't compile ends it. */
#include "test.h"

/* A kernel that writes floats, with what the case binds beside them */
static const float *run(const char *source, NSUInteger threads, void (^bind)(id e), const char *what) {
    id lib = library(source), p = kernel_of(lib, "k"), out = buffer(4096), e = [begin() computeCommandEncoder];
    memset([out contents], 0x7f, 4096);
    [e setComputePipelineState:p], [e setBuffer:out offset:0 atIndex:0];
    if (bind) bind(e);
    [e dispatchThreadgroups:size3(1, 1, 1) threadsPerThreadgroup:size3(threads, 1, 1)], [e endEncoding];
    if (!finish(what)) exit(1);
    return [out contents];
}
#define K HEAD "kernel void k(device float *o [[buffer(0)]], uint i [[thread_position_in_grid]]"
#define FULL "struct full { float4 p [[position]]; float2 c; };\nvertex full whole(uint i [[vertex_id]]) { full o; o.c = float2(i == 1 ? 2.0 : 0.0, i == 2 ? 2.0 : 0.0); o.p = float4(o.c * 2 - 1, .5, 1); return o; }\n"
static id grey(NSUInteger type, NSUInteger format, NSUInteger n, NSUInteger layers, NSUInteger levels) { /* of R32F: each texel is 100 * slice + 10 * level + x + w * y */
    id t = texture_with(type, format, n, type == 0 ? 1 : n, 1, layers, levels, 1, nil);
    const NSUInteger slices = layers * (type == 5 || type == 6 ? 6 : 1);
    for (NSUInteger s = 0; s < slices; s++) for (NSUInteger l = 0; l < levels; l++) {
        float v[256];
        const NSUInteger w = n >> l;
        for (NSUInteger q = 0; q < w * w; q++) v[q] = (float)(100 * s + 10 * l + q);
        [t replaceRegion:region(w, type == 0 ? 1 : w) mipmapLevel:l slice:s withBytes:v bytesPerRow:type == 0 ? 0 : w * 4 bytesPerImage:type == 0 ? 0 : w * w * 4];
    }
    return t;
}
static id a_sampler(NSUInteger filter, NSUInteger address) {
    id d = object("MTLSamplerDescriptor");
    [d setMinFilter:filter], [d setMagFilter:filter], [d setMipFilter:1], [d setSAddressMode:address], [d setTAddressMode:address], [d setRAddressMode:address];
    return d;
}
static id state(id d) {
    id s = [device newSamplerStateWithDescriptor:d];
    need(s, "sampler", nil);
    return s;
}
static void one_texel(id t, NSUInteger x, NSUInteger y, void *to, NSUInteger bytes) { [t getBytes:to bytesPerRow:bytes fromRegion:(MTLRegion){{x, y, 0}, {1, 1, 1}} mipmapLevel:0]; }
static id plain_pass(id t) {
    id p = object("MTLRenderPassDescriptor");
    target(p, 0, t, 2, 1, 0, 0, 0, 1);
    return [begin() renderCommandEncoderWithDescriptor:p];
}

/* ---- numbers ---- */

static void int64(void) {
    static const uint64_t a[2] = {0x123456789abcdef1ull, 0xfedcba9876543217ull};
    const int64_t n = -123456789012345678ll;
    const uint64_t *u = (const void *)run(K ", constant ulong2 &a [[buffer(1)]], constant long &n [[buffer(2)]]) { device ulong *u = (device ulong *)o; u[0] = a.x * a.y; u[1] = a.x + a.y; u[2] = ulong(n / 7); u[3] = ulong(n >> 3); u[4] = a.x << 37; u[5] = n < 0; }\n", 1,
                                          ^(id e) { [e setBytes:a length:16 atIndex:1], [e setBytes:&n length:8 atIndex:2]; }, "64 bits");
    CLAIM("supportsInt64", u[0] == a[0] * a[1] && u[1] == a[0] + a[1] && u[2] == (uint64_t)(n / 7) && u[3] == (uint64_t)(n >> 3) && u[4] == a[0] << 37 && u[5] == 1, "whole numbers of 64 bits: %llx %llx %llx %llx %llx", (unsigned long long)u[0], (unsigned long long)u[1], (unsigned long long)u[2], (unsigned long long)u[3], (unsigned long long)u[4]);
}
static void bits(void) {
    static const uint32_t a = 0xf2345679;
    uint32_t turned = 0, ones = 0;
    for (int i = 0; i < 32; i++) turned |= (a >> i & 1) << (31 - i), ones += a >> i & 1;
    const uint32_t *u = (const void *)run(K ", constant uint &a [[buffer(1)]]) { device uint *u = (device uint *)o; u[0] = extract_bits(a, 4, 9); u[1] = as_type<uint>(extract_bits(as_type<int>(a), 20, 12)); u[2] = insert_bits(a, 0x5u, 8, 4); u[3] = reverse_bits(a); u[4] = popcount(a); u[5] = clz(a >> 5); u[6] = ctz(a << 3); }\n", 1,
                                          ^(id e) { [e setBytes:&a length:4 atIndex:1]; }, "bits");
    CLAIM("extract,_insert_and_reverse_bits", u[0] == (a >> 4 & 511) && u[1] == (uint32_t)((int32_t)a >> 20) && u[2] == 0xf2345579 && u[3] == turned && u[4] == ones && u[5] == 5 && u[6] == 3, "bits: %x %x %x %x %u %u %u (%x %x f2345579 %x %u 5 3)", u[0], u[1], u[2], u[3], u[4], u[5], u[6], a >> 4 & 511, (uint32_t)((int32_t)a >> 20), turned, ones);
}
static void halves(void) { /* with 16 bits 2048 + 1 is 2048, and 90,000 is too large */
    const float *o = run(K ", constant float4 &a [[buffer(1)]]) { half x = half(a.x), y = half(a.y), z = half(a.z); o[0] = x + y; half q = z * z; device uint *u = (device uint *)o; u[1] = as_type<ushort>(q); o[3] = half(a.w); }\n", 1,
                         ^(id e) { [e setBytes:(const float[4]){2048, 1, 300, .1f} length:16 atIndex:1]; }, "halves");
    CLAIM("supportsNativeHardwareFP16", o[0] == 2048 && ((const uint32_t *)o)[1] == 0x7c00 && o[3] == .0999755859375f, "halves are computed as halves: %g, %x, %.10g (2048, 7c00, 0.0999755859)", o[0], ((const uint32_t *)o)[1], o[3]);
}
static void bfloat16(void) {
    id written_ = buffer(16);
    const uint16_t *w = [written_ contents];
    const float *o = run(HEAD "kernel void k(device float *o [[buffer(0)]], device const bfloat *b [[buffer(1)]], device bfloat *w [[buffer(2)]], constant float4 &a [[buffer(3)]]) { o[0] = float(b[0]); o[1] = float(b[1]); for (int i = 0; i < 4; i++) w[i] = bfloat(a[i]); }\n", 1,
                         ^(id e) { [e setBytes:(const uint16_t[2]){0x3fc0, 0xc2f7} length:4 atIndex:1], [e setBuffer:written_ offset:0 atIndex:2], [e setBytes:(const uint32_t[4]){0x3f808000, 0x3f818000, 0x3f808001, 0xbf807fff} length:16 atIndex:3]; }, "bfloat");
    CLAIM("supportsBfloat16Format supportsBfloat16Buffers", o[0] == 1.5f && o[1] == -123.5f && w[0] == 0x3f80 && w[1] == 0x3f82 && w[2] == 0x3f81 && w[3] == 0xbf80, "bfloat read: %g %g (1.5 -123.5); written, to the nearest and halves to even: %04x %04x %04x %04x (3f80 3f82 3f81 bf80)", o[0], o[1], w[0], w[1], w[2], w[3]);
}
static void not_a_number(void) {
    id options = object("MTLCompileOptions"), error = nil, out = buffer(64);
    [options setFastMathEnabled:0];
    id l = [device newLibraryWithSource:string(K ", constant float4 &a [[buffer(1)]]) { float n = a.x / a.x, f = a.y / a.x; o[0] = isnan(n); o[1] = isinf(f); o[2] = f; o[3] = n == n; o[4] = fmin(n, 3.0f); o[5] = -f < 0; }\n") options:options error:&error];
    need(l, "compile", error);
    id e = [begin() computeCommandEncoder];
    [e setBuffer:out offset:0 atIndex:0], [e setBytes:(const float[4]){0, 1, 2, 3} length:16 atIndex:1];
    if (!run_kernel(kernel_of(l, "k"), e, size3(1, 1, 1), size3(1, 1, 1), "no number")) return;
    const float *o = [out contents];
    CLAIM("supportsFastMathInfNaNPropagation", o[0] == 1 && o[1] == 1 && isinf(o[2]) && !o[3] && o[4] == 3 && o[5] == 1, "0/0 and 1/0 without fast math: %g %g %g %g %g %g (1 1 inf 0 3 1)", o[0], o[1], o[2], o[3], o[4], o[5]);
}

/* ---- groups of threads ---- */

static void simd(void) {
    const float *o = run(HEAD "kernel void k(device float *o [[buffer(0)]], uint i [[thread_position_in_grid]], uint n [[threads_per_simdgroup]], uint l [[thread_index_in_simdgroup]]) {\n"
        "  device float *p = o + i * 8; p[0] = simd_sum(l + 1); p[1] = simd_max(l * 3); p[2] = simd_shuffle(float(i), ushort(n - 1 - l)); p[3] = simd_broadcast(float(i), ushort(2)); p[4] = simd_prefix_exclusive_sum(l); p[5] = simd_all(l < n) && simd_any(l == 3); p[6] = n; }\n", 64, nil, "SIMD groups");
    const int n = (int)o[6];
    if (n < 4 || n > 64) { CHECK(0, "a SIMD group of %d threads", n); return; }
    int sum = 0, move = 0;
    for (int i = 0; i < 64; i++) {
        const float *p = o + 8 * i;
        const int l = i % n, g = i / n * n;
        sum += p[0] != n * (n + 1) / 2 || p[1] != (n - 1) * 3 || p[4] != l * (l - 1) / 2 || p[5] != 1;
        move += p[2] != g + n - 1 - l || p[3] != g + 2;
    }
    CLAIM("supportsSIMDGroup supportsSIMDReduction", !sum, "sums over SIMD groups of %d: %d of 64 threads wrong", n, sum);
    CLAIM("supportsSIMDGroup supportsSIMDShufflesAndBroadcast", !move, "values from other threads of it: %d of 64 wrong", move);
}
static void simd_fill(void) {
    const float *o = run(HEAD "kernel void k(device float *o [[buffer(0)]], uint i [[thread_position_in_grid]], uint n [[threads_per_simdgroup]]) { o[i * 2] = simd_shuffle_and_fill_up(float(i), float(1000 + i), ushort(3)); o[i * 2 + 1] = n; }\n", 64, nil, "fill");
    const int n = (int)o[1];
    int off = n < 4 || n > 64;
    for (int i = 0; i < 64 && !off; i++) off += o[2 * i] != (i % n >= 3 ? i - 3 : 1000 + i / n * n + n - 3 + i % n);
    CLAIM("supportsSIMDShuffleAndFill", !off, "moved by three, and filled up: wrong %d", off);
}
static void quads(void) {
    const float *o = run(HEAD "kernel void k(device float *o [[buffer(0)]], uint i [[thread_position_in_grid]], uint q [[thread_index_in_quadgroup]]) { device float *p = o + i * 4; p[0] = quad_sum(q + 1); p[1] = quad_broadcast(float(i), ushort(1)); p[2] = quad_shuffle_xor(float(i), ushort(3)); p[3] = q; }\n", 64, nil, "quads");
    int sum = 0, move = 0;
    for (int i = 0; i < 64; i++) sum += o[4 * i] != 10 || o[4 * i + 3] != i % 4, move += o[4 * i + 1] != i / 4 * 4 + 1 || o[4 * i + 2] != (i ^ 3);
    CLAIM("supportsQuadGroup supportsQuadReduction", !sum, "sums over quads: %d of 64 wrong", sum);
    CLAIM("supportsQuadGroup supportsQuadShufflesAndBroadcast isQuadDataSharingSupported", !move, "values from other threads of a quad: %d of 64 wrong", move);
}
static void simd_wait(void) {
    const float *o = run(HEAD "kernel void k(device float *o [[buffer(0)]], uint i [[thread_position_in_grid]], uint l [[thread_index_in_simdgroup]], uint n [[threads_per_simdgroup]], threadgroup uint *t [[threadgroup(0)]]) { t[i] = i; simdgroup_barrier(mem_flags::mem_threadgroup); o[i] = t[i - l + (l + 1) % n]; if (i == 0) o[64] = n; }\n", 64,
                         ^(id e) { [e setThreadgroupMemoryLength:256 atIndex:0]; }, "a barrier for a SIMD group");
    const int n = (int)o[64];
    int off = n < 4 || n > 64;
    for (int i = 0; i < 64 && !off; i++) off += o[i] != i / n * n + (i % n + 1) % n;
    CLAIM("a_barrier_for_16_threads", !off, "what the next thread of %d has written before the barrier: wrong %d", n, off);
}
static void uniforms(void) {
    const float *o = run(HEAD "kernel void k(device float *o [[buffer(0)]], uint i [[thread_position_in_grid]], constant uint &u [[buffer(1)]]) { uniform<float> x = make_uniform(float(u)); o[i] = x * float(i) + 1; }\n", 32,
                         ^(id e) { [e setBytes:(const uint32_t[1]){5} length:4 atIndex:1]; }, "uniform values");
    int off = 0;
    for (int i = 0; i < 32; i++) off += o[i] != 5 * i + 1;
    CLAIM("values_that_are_uniform", !off, "values that are the same for all threads: %d of 32 wrong", off);
}

/* ---- textures ---- */

static void texture_kinds(void) {
    id cubes = grey(6, 55, 8, 2, 1), line = grey(0, 55, 8, 1, 1), flat = grey(2, 55, 8, 1, 3);
    const float *o = run(K ", texturecube_array<float> c [[texture(0)]], texture1d<float> l [[texture(1)]], texture2d<float> t [[texture(2)]]) { constexpr sampler s; o[0] = c.sample(s, float3(1, 0, 0), 1, level(0)).x; o[1] = c.sample(s, float3(0, 0, -1), 0, level(0)).x; o[2] = c.get_array_size();\n"
        "  o[3] = l.read(ushort(5)).x; o[4] = t.read(ushort2(3, 2), ushort(1)).x; o[5] = t.read(uint2(1, 1), 2).x; o[6] = t.read(uint2(8, 0)).x; o[7] = t.read(uint2(3, 200)).x; o[8] = t.read(uint2(2, 1), 9).x; }\n", 1,
        ^(id e) { [e setTexture:cubes atIndex:0], [e setTexture:line atIndex:1], [e setTexture:flat atIndex:2]; }, "kinds of textures");
    CLAIM("supportsTextureCubeArray", (int)o[0] / 100 == 6 && (int)o[1] / 100 == 5 && o[2] == 2, "two cubes: %g %g %g (600 to 663, 500 to 563, 2)", o[0], o[1], o[2]);
    CLAIM("coordinates_with_16_bits", o[3] == 5 && o[4] == 10 + 2 * 4 + 3, "coordinates of 16 bits: %g %g (5 21)", o[3], o[4]);
    CHECK(o[5] == 20 + 2 + 1, "a texel of level 2: %g (23)", o[5]);
    CLAIM("supportsTextureOutOfBoundsReads", !o[6] && !o[7] && !o[8], "outside of it there is nothing: %g %g %g (0 0 0)", o[6], o[7], o[8]);
}
static void swizzled(void) {
    id t = texture(70, 4, 4), d = texture_sketch(2, 70, 4, 4, 1, 1, 1, 1);
    uint8_t px[64];
    for (int i = 0; i < 16; i++) px[4 * i] = 51, px[4 * i + 1] = 102, px[4 * i + 2] = 153, px[4 * i + 3] = 204;
    [t replaceRegion:region(4, 4) mipmapLevel:0 withBytes:px bytesPerRow:16];
    [d setSwizzle:(MTLTextureSwizzleChannels){0, 2, 2, 1}], [d setUsage:1];
    id v = [t newTextureViewWithPixelFormat:70 textureType:2 levels:(NSRange){0, 1} slices:(NSRange){0, 1} swizzle:(MTLTextureSwizzleChannels){5, 4, 1, 2}], own = [device newTextureWithDescriptor:d];
    if (!v || !own) { CLAIM("supportsTextureSwizzle swizzled_views", 0, "a swizzled view: none"); return; }
    [own replaceRegion:region(4, 4) mipmapLevel:0 withBytes:px bytesPerRow:16];
    const float *o = run(K ", texture2d<float> a [[texture(0)]], texture2d<float> b [[texture(1)]]) { device float4 *p = (device float4 *)o; p[0] = a.read(uint2(1)); p[1] = b.read(uint2(2)); }\n", 1, ^(id e) { [e setTexture:v atIndex:0], [e setTexture:own atIndex:1]; }, "swizzles");
    CLAIM("supportsTextureSwizzle swizzled_views", near(o[0], .8, .001) && near(o[1], .6, .001) && o[2] == 1 && near(o[3], .2, .001) && !o[4] && near(o[5], .2, .001) && near(o[6], .2, .001) && o[7] == 1,
          "channels turned around: %g %g %g %g, %g %g %g %g (.8 .6 1 .2, 0 .2 .2 1)", o[0], o[1], o[2], o[3], o[4], o[5], o[6], o[7]);
}
static void views(void) {
    id t = grey(3, 55, 8, 4, 3), v = [t newTextureViewWithPixelFormat:53 textureType:2 levels:(NSRange){1, 2} slices:(NSRange){2, 1}], a = [t newTextureViewWithPixelFormat:55 textureType:3 levels:(NSRange){0, 1} slices:(NSRange){1, 2}];
    need(v && a ? v : nil, "views of a part", nil);
    const float *o = run(K ", texture2d<uint> v [[texture(0)]], texture2d_array<float> a [[texture(1)]]) { o[0] = as_type<float>(v.read(uint2(3, 1)).x); o[1] = as_type<float>(v.read(uint2(1, 0), 1).x); o[2] = v.get_num_mip_levels(); o[3] = a.read(uint2(7, 7), 1).x; o[4] = a.get_array_size(); }\n", 1,
                         ^(id e) { [e setTexture:v atIndex:0], [e setTexture:a atIndex:1]; }, "views");
    CHECK(o[0] == 217 && o[1] == 221 && o[2] == 2 && o[3] == 263 && o[4] == 2, "views of some levels and slices, in another format: %g %g %g %g %g (217 221 2 263 2)", o[0], o[1], o[2], o[3], o[4]);
}
static void stencil_view(void) {
    id t = texture(260, 16, 16), pass = object("MTLRenderPassDescriptor"), z = [pass depthAttachment], s = [pass stencilAttachment];
    [z setTexture:t], [z setLoadAction:2], [z setClearDepth:.25], [z setStoreAction:1], [s setTexture:t], [s setLoadAction:2], [s setClearStencil:0xa5], [s setStoreAction:1];
    [[begin() renderCommandEncoderWithDescriptor:pass] endEncoding];
    if (!finish("depth and stencil")) return;
    id v = [t newTextureViewWithPixelFormat:261]; /* X32_Stencil8 */
    if (!v) { CLAIM("views_of_the_stencil", 0, "a view of the stencil: none"); return; }
    const float *o = run(K ", texture2d<uint> s [[texture(0)]], depth2d<float> d [[texture(1)]]) { o[0] = s.read(uint2(9, 3)).x; o[1] = d.read(uint2(9, 3)); }\n", 1, ^(id e) { [e setTexture:v atIndex:0], [e setTexture:t atIndex:1]; }, "the stencil");
    CLAIM("views_of_the_stencil", o[0] == 0xa5 && o[1] == .25f, "depth and stencil of one texture, read in a shader: %g %g (165 0.25)", o[0], o[1]);
}
static void written(void) { /* read and written in one kernel; many at once, chosen by an index; another level than the first */
    id rw = grey(2, 55, 8, 1, 1), low = grey(2, 55, 8, 1, 2), t[3] = {texture(55, 4, 4), texture(55, 4, 4), texture(55, 4, 4)};
    const id *const three = t;
    const float *o = run(K ", texture2d<float, access::read_write> t [[texture(0)]], array<texture2d<float, access::write>, 3> w [[texture(1)]]) {\n"
        "  float v = t.read(uint2(2, 3)).x; t.write(float4(v * 2), uint2(2, 3)); t.fence(); o[0] = t.read(uint2(2, 3)).x; o[1] = t.read(uint2(8, 3)).x; o[2] = t.read(uint2(2, 70000)).x; for (uint n = 0; n < 3; n++) w[n].write(float4(n + 5), uint2(n, 1)); }\n", 1,
        ^(id e) { [e setTexture:rw atIndex:0], [e setTextures:three withRange:(NSRange){1, 3}]; }, "written textures");
    CLAIM("supportsReadWriteTextureArguments", o[0] == 52 && !o[1] && !o[2], "read, written and read again in a kernel: %g (52), outside of it: %g %g (0 0)", o[0], o[1], o[2]);
    float got[3], level = 0;
    for (NSUInteger n = 0; n < 3; n++) one_texel(t[n], n, 1, &got[n], 4);
    CLAIM("supportsWritableArrayOfTextures", got[0] == 5 && got[1] == 6 && got[2] == 7, "an array of textures, written by index: %g %g %g (5 6 7)", got[0], got[1], got[2]);
    run(K ", texture2d<float, access::write> l [[texture(4)]]) { o[0] = 0; l.write(float4(99), uint2(3, 2), 1); }\n", 1, ^(id e) { [e setTexture:low atIndex:4]; }, "another level");
    [low getBytes:&level bytesPerRow:4 fromRegion:(MTLRegion){{3, 2, 0}, {1, 1, 1}} mipmapLevel:1];
    CLAIM("supportsNonZeroTextureWriteLOD", level == 99, "level 1 written in a kernel: %g (99)", level);
}
static void pointed_to(void) { /* textures and samplers in memory, by their IDs, each thread another one */
    static id t[32];
    id ids = buffer(32 * 8), sids = buffer(16), w = texture(55, 32, 1);
    for (int i = 0; i < 32; i++) {
        float v[16];
        for (int q = 0; q < 16; q++) v[q] = (float)(1000 + i);
        t[i] = texture(55, 4, 4), [t[i] replaceRegion:region(4, 4) mipmapLevel:0 withBytes:v bytesPerRow:16];
        ((MTLResourceID *)[ids contents])[i] = [t[i] gpuResourceID];
    }
    for (int i = 0; i < 2; i++) { /* the second one gives 0 outside */
        id d = a_sampler(0, i ? 4 : 0);
        [d setSupportArgumentBuffers:1], ((MTLResourceID *)[sids contents])[i] = [state(d) gpuResourceID];
    }
    const MTLResourceID to = [w gpuResourceID];
    const float *o = run(HEAD "struct tex { texture2d<float> t; };\nstruct smp { sampler s; };\nstruct wr { texture2d<float, access::write> w; };\nkernel void k(device float *o [[buffer(0)]], constant tex *t [[buffer(1)]], constant smp *s [[buffer(2)]], constant wr &w [[buffer(3)]], uint i [[thread_position_in_grid]]) {\n"
        "  uint n = (i * 7) % 32; o[i] = t[n].t.sample(s[i & 1].s, float2(i & 2 ? 1.5 : .5), level(0)).x; w.w.write(float4(i * 3), uint2(i, 0)); }\n", 32,
        ^(id e) { [e setBuffer:ids offset:0 atIndex:1], [e setBuffer:sids offset:0 atIndex:2], [e setBytes:&to length:8 atIndex:3], [e useResources:t count:32 usage:1], [e useResource:w usage:2]; }, "textures by ID");
    int off = 0, samplers = 0, writes = 0;
    float line[32];
    [w getBytes:line bytesPerRow:128 fromRegion:region(32, 1) mipmapLevel:0];
    for (int i = 0; i < 32; i++) {
        const float want = (i & 3) == 3 ? 0 : 1000 + i * 7 % 32;
        if ((i & 2) == 0) off += o[i] != want; else samplers += o[i] != want;
        writes += line[i] != i * 3;
    }
    CLAIM("supportsArrayOfTextures supportsIndirectTextures supportsArgumentBuffers supportsArgumentBuffersTier2 argument_buffers", !off, "32 textures by their IDs in memory, each thread another: %d of 16 wrong", off);
    CLAIM("supportsArrayOfSamplers", !samplers, "two samplers by their IDs, each thread another: %d of 16 wrong", samplers);
    CLAIM("supportsIndirectWritableTextures", !writes, "a texture to write to, by its ID: %d wrong", writes);
}
static void argument_changes(void) { /* an argument encoder whose buffer changes between two uses */
    id lib = library(HEAD "struct args { constant float *in [[id(0)]]; };\nkernel void k(constant args &a [[buffer(0)]], device float *o [[buffer(1)]], constant uint &n [[buffer(2)]]) { o[n] = a.in[0]; }\n"), p = kernel_of(lib, "k"), enc = [[lib newFunctionWithName:string("k")] newArgumentEncoderWithBufferIndex:0], out = buffer(64), c = begin();
    need(enc, "argument encoder", nil);
    for (uint32_t i = 0; i < 2; i++) {
        id bytes = buffer([enc encodedLength]), in = buffer(64), e = [c computeCommandEncoder];
        *(float *)[in contents] = 3 + (float)i;
        [enc setArgumentBuffer:bytes offset:0], [enc setBuffer:in offset:0 atIndex:0];
        [e setComputePipelineState:p], [e setBuffer:bytes offset:0 atIndex:0], [e setBuffer:out offset:0 atIndex:1], [e setBytes:&i length:4 atIndex:2], [e useResource:in usage:1];
        [e dispatchThreadgroups:size3(1, 1, 1) threadsPerThreadgroup:size3(1, 1, 1)], [e endEncoding];
    }
    if (!finish("changed arguments")) return;
    const float *o = [out contents];
    CLAIM("supportsMutableTier1ArgumentBuffers", o[0] == 3 && o[1] == 4, "one encoder, two argument buffers: %g %g (3 4)", o[0], o[1]);
}

/* ---- samplers ---- */

static void filtered(void) { /* between texels of 32 bits, and the limits of the level */
    id t = grey(2, 55, 8, 1, 4), d = a_sampler(1, 0), plain = state(d), low;
    [d setLodMinClamp:1], [d setLodMaxClamp:2], low = state(d);
    const float *o = run(K ", texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]], sampler c [[sampler(1)]]) { o[0] = t.sample(s, float2(.25, .0625), level(0)).x; o[1] = t.sample(c, float2(0), level(0)).x; o[2] = t.sample(c, float2(0), level(9)).x; o[3] = t.sample(s, float2(0), level(3)).x; }\n", 1,
                         ^(id e) { [e setTexture:t atIndex:0], [e setSamplerState:plain atIndex:0], [e setSamplerState:low atIndex:1]; }, "filtered");
    CLAIM("supports32BitFloatFiltering isFloat32FilteringSupported", near(o[0], 1.5, .01), "between two texels of 32 bits: %g (1.5)", o[0]);
    CLAIM("limits_for_a_sampler's_level", near(o[1], 10, .01) && near(o[2], 20, .01) && near(o[3], 30, .01), "a sampler for levels 1 to 2: %g %g (10 20), one without limits: %g (30)", o[1], o[2], o[3]);
}
static void least_level(void) { /* each level in a colour of its own; the picture as large as the texture, so that level 0 would be taken */
    id t = texture_with(2, 55, 8, 8, 1, 1, 4, 1, nil), lib = library(HEAD FULL "fragment float4 fs(full i [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) { return float4(t.sample(s, i.c, min_lod_clamp(2.0)).x, t.sample(s, i.c).x, t.sample(s, i.c, gradient2d(float2(.125, 0), float2(0, .125)), min_lod_clamp(2.0)).x, t.sample(s, i.c, gradient2d(float2(.25, 0), float2(0, .25)), min_lod_clamp(.5)).x); }\n"), sk = sketch(lib, "whole", "fs"), to = texture(125, 8, 8);
    for (NSUInteger l = 0; l < 4; l++) {
        float v[64];
        for (int i = 0; i < 64; i++) v[i] = (float)l + 5;
        [t replaceRegion:region(8 >> l, 8 >> l) mipmapLevel:l withBytes:v bytesPerRow:(8 >> l) * 4];
    }
    [attachment(sk, 0) setPixelFormat:125];
    id e = plain_pass(to);
    [e setRenderPipelineState:pipeline_of(sk)], [e setFragmentTexture:t atIndex:0], [e setFragmentSamplerState:state(a_sampler(0, 0)) atIndex:0], [e drawPrimitives:3 vertexStart:0 vertexCount:3], [e endEncoding];
    if (!finish("the least level")) return;
    float v[4];
    one_texel(to, 3, 3, v, 16);
    CLAIM("supportsShaderMinLODClamp", v[0] == 7 && v[1] == 5 && v[2] == 7 && v[3] == 6, "level 2 at least, asked for in the shader: %g (7), without: %g (5), with a gradient: %g and %g (7 6)", v[0], v[1], v[2], v[3]);
}
static void anisotropic(void) { /* lines that run away from the eye: isotropic they are grey, with 16 samples they stay lines */
    id t = texture_with(2, 10, 256, 256, 1, 1, 9, 1, nil), c = begin(), e, out[2];
    static uint8_t px[256 * 256];
    for (int i = 0; i < 65536; i++) px[i] = i % 256 / 8 % 2 ? 255 : 0; /* grey from level 4 on, which is what 16 texels a pixel need */
    [t replaceRegion:region(256, 256) mipmapLevel:0 withBytes:px bytesPerRow:256];
    e = [c blitCommandEncoder], [e generateMipmapsForTexture:t], [e endEncoding];
    id lib = library(HEAD FULL "fragment float4 fs(full i [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) { return t.sample(s, i.c * float2(.25, 4)).xxxx; }\n"), sk = sketch(lib, "whole", "fs");
    [attachment(sk, 0) setPixelFormat:10];
    id p = pipeline_of(sk);
    for (int a = 0; a < 2; a++) {
        id d = a_sampler(1, 2), pass = object("MTLRenderPassDescriptor");
        [d setMipFilter:2], [d setMaxAnisotropy:a ? 16 : 1];
        target(pass, 0, out[a] = texture(10, 64, 64), 2, 1, 0, 0, 0, 0);
        e = [c renderCommandEncoderWithDescriptor:pass];
        [e setRenderPipelineState:p], [e setFragmentTexture:t atIndex:0], [e setFragmentSamplerState:state(d) atIndex:0], [e drawPrimitives:3 vertexStart:0 vertexCount:3], [e endEncoding];
    }
    if (!finish("anisotropy")) return;
    int range[2];
    for (int a = 0; a < 2; a++) {
        uint8_t row[64];
        int least = 255, most = 0;
        [out[a] getBytes:row bytesPerRow:64 fromRegion:(MTLRegion){{0, 32, 0}, {64, 1, 1}} mipmapLevel:0];
        for (int x = 0; x < 64; x++) least = row[x] < least ? row[x] : least, most = row[x] > most ? row[x] : most;
        range[a] = most - least;
    }
    CLAIM("anisotropy_up_to_16", range[0] < 128 && range[1] > 200, "the difference between lines seen from the side: %d without (below 128), %d with anisotropy (above 200)", range[0], range[1]);
}
static void borders(void) {
    id t = texture(70, 4, 4);
    static id s[3];
    uint8_t px[64];
    memset(px, 128, 64), [t replaceRegion:region(4, 4) mipmapLevel:0 withBytes:px bytesPerRow:16];
    for (NSUInteger i = 0; i < 3; i++) { id d = a_sampler(0, 5); [d setBorderColor:i], s[i] = state(d); }
    const float *o = run(K ", texture2d<float> t [[texture(0)]], sampler a [[sampler(0)]], sampler b [[sampler(1)]], sampler c [[sampler(2)]]) { device float4 *p = (device float4 *)o; p[0] = t.sample(a, float2(2, .5), level(0)); p[1] = t.sample(b, float2(2, .5), level(0)); p[2] = t.sample(c, float2(2, .5), level(0)); p[3] = t.sample(c, float2(.5), level(0)); }\n", 1,
                         ^(id e) { [e setTexture:t atIndex:0]; for (NSUInteger i = 0; i < 3; i++) [e setSamplerState:s[i] atIndex:i]; }, "borders");
    CLAIM("supportsBlackOrWhiteSamplerBorderColors", !o[0] && !o[3] && !o[4] && o[7] == 1 && o[8] == 1 && o[11] == 1 && near(o[12], .502, .001), "see-through, black and white outside: %g %g, %g %g, %g %g, inside %g", o[0], o[3], o[4], o[7], o[8], o[11], o[12]);
}
static void depth_compared(void) { /* each level has another depth: .2 .4 .6 .8. The gradient asks for level 2 */
    id t = texture_with(2, 252, 16, 16, 1, 1, 4, 1, nil), d = a_sampler(0, 0);
    [d setCompareFunction:1];
    id s = state(d);
    for (NSUInteger l = 0; l < 4; l++) {
        float v[256];
        for (int i = 0; i < 256; i++) v[i] = .2f * (float)(l + 1);
        [t replaceRegion:region(16 >> l, 16 >> l) mipmapLevel:l withBytes:v bytesPerRow:(16 >> l) * 4];
    }
    const float *o = run(K ", depth2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) { gradient2d g(float2(.25, 0), float2(0, .25)); o[0] = t.sample_compare(s, float2(.5), .3, level(0)); o[1] = t.sample_compare(s, float2(.5), .3, level(1)); o[2] = t.sample_compare(s, float2(.5), .7, g); o[3] = t.sample_compare(s, float2(.5), .5, g); }\n", 1,
                         ^(id e) { [e setTexture:t atIndex:0], [e setSamplerState:s atIndex:0]; }, "compared");
    CLAIM("supportsSamplerCompareFunction", !o[0] && o[1] == 1, "a depth compared on a level: %g %g (0 1)", o[0], o[1]);
    /* the bias needs a fragment: without it level 0 */
    id lib = library(HEAD FULL "fragment float4 fs(full i [[stage_in]], depth2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) { return float4(t.sample_compare(s, i.c, .3), t.sample_compare(s, i.c, .3, bias(1)), t.sample_compare(s, i.c, .5, bias(1)), 1); }\n"), to = texture(70, 16, 16), e = plain_pass(to);
    [e setRenderPipelineState:pipeline_of(sketch(lib, "whole", "fs"))], [e setFragmentTexture:t atIndex:0], [e setFragmentSamplerState:s atIndex:0], [e drawPrimitives:3 vertexStart:0 vertexCount:3], [e endEncoding];
    if (!finish("compared with a bias")) return;
    uint8_t p[4];
    one_texel(to, 7, 7, p, 4);
    CLAIM("bias_and_gradient_for_a_depth_comparison", !o[2] && o[3] == 1 && !p[0] && p[1] == 255 && !p[2], "by a gradient: %g %g (0 1), by a bias: %d %d %d (0 255 0)", o[2], o[3], p[0], p[1], p[2]);
}

/* ---- formats ---- */

static void wide_colours(void) { /* BGRA10_XR and BGR10_XR: 384 is 0, 894 is 1 */
    static const NSUInteger formats[] = {552, 554};
    int off = 0;
    for (unsigned i = 0; i < 2; i++) {
        id d = texture_sketch(2, formats[i], 4, 4, 1, 1, 1, 1);
        [d setUsage:5];
        id t = [device newTextureWithDescriptor:d];
        if (!t) { CLAIM("supportsPublicXR10Formats wide_colour_formats", 0, "format %lu: none", formats[i]); return; }
        uint64_t px[16];
        for (int q = 0; q < 16; q++) if (i) ((uint32_t *)px)[q] = 384 | 894u << 10 | 639u << 20; else px[q] = (384ull | 894ull << 16 | 639ull << 32 | 894ull << 48) << 6;
        [t replaceRegion:region(4, 4) mipmapLevel:0 withBytes:px bytesPerRow:i ? 16 : 32];
        const float *o = run(K ", texture2d<float> t [[texture(0)]]) { *(device float4 *)o = t.read(uint2(1)); }\n", 1, ^(id e) { [e setTexture:t atIndex:0]; }, "wide colours");
        off += !near(o[2], 0, .002) || !near(o[1], 1, .002) || !near(o[0], .5, .002);
    }
    CLAIM("supportsPublicXR10Formats wide_colour_formats", !off, "colours below 0 and above 1 in 10 bits: %d of 2 formats wrong", off);
}
static void more_compressed(void) { /* EAC, and ASTC in depth */
    id d = texture_sketch(2, 170, 4, 4, 1, 1, 1, 1); /* EAC R11 */
    [d setUsage:1];
    id t = [device newTextureWithDescriptor:d];
    if (!t) { CLAIM("ETC2_and_EAC", 0, "EAC: none"); return; }
    const uint8_t block[8] = {128, 0x10, 0x92, 0x49, 0x24, 0x92, 0x49, 0x24}; /* middle 128, times 1, table 0, every texel index 4: + 2 */
    [t replaceRegion:region(4, 4) mipmapLevel:0 withBytes:block bytesPerRow:8];
    const float *o = run(K ", texture2d<float> t [[texture(0)]]) { o[0] = t.read(uint2(1, 2)).x; o[1] = t.read(uint2(3, 3)).x; }\n", 1, ^(id e) { [e setTexture:t atIndex:0]; }, "EAC");
    CLAIM("ETC2_and_EAC", near(o[0], (128 * 8 + 4 + 2 * 8) / 2047., .001) && o[0] == o[1], "EAC with 11 bits: %g %g (%g)", o[0], o[1], (128 * 8 + 4 + 2 * 8) / 2047.);
    d = texture_sketch(7, 204, 8, 8, 3, 1, 1, 1), [d setUsage:1];
    id deep = [device newTextureWithDescriptor:d];
    if (!deep) { CLAIM("supports3DASTCTextures", 0, "ASTC in depth: none"); return; }
    for (NSUInteger z = 0; z < 3; z++) {
        uint8_t px[4 * 16];
        for (int b = 0; b < 4; b++) memcpy(px + 16 * b, &(const uint64_t){0xFFFFFFFFFFFFFDFC}, 8), memset(px + 16 * b + 8, 0, 8), px[16 * b + 8] = px[16 * b + 9] = (uint8_t)(60 * (int)z + 10 * b), px[16 * b + 14] = px[16 * b + 15] = 255;
        [deep replaceRegion:(MTLRegion){{0, 0, z}, {8, 8, 1}} mipmapLevel:0 slice:0 withBytes:px bytesPerRow:32 bytesPerImage:64];
    }
    o = run(K ", texture3d<float> t [[texture(0)]]) { o[0] = t.read(uint3(5, 1, 0)).x; o[1] = t.read(uint3(1, 6, 1)).x; o[2] = t.read(uint3(7, 7, 2)).x; }\n", 1, ^(id e) { [e setTexture:deep atIndex:0]; }, "ASTC in depth");
    CLAIM("supports3DASTCTextures", near(o[0] * 255, 10, 1) && near(o[1] * 255, 80, 1) && near(o[2] * 255, 150, 1), "ASTC in depth: %g %g %g (10 80 150)", o[0] * 255, o[1] * 255, o[2] * 255);
}

/* ---- drawing ---- */

static void vertices(void) { /* what a vertex function is told, and attributes at odd places */
    id lib = library(HEAD "struct at { uchar3 a [[attribute(0)]]; ushort b [[attribute(1)]]; float c [[attribute(2)]]; };\n"
        "vertex void vs(at v [[stage_in]], uint i [[vertex_id]], uint n [[instance_id]], uint bv [[base_vertex]], uint bi [[base_instance]], device uint *o [[buffer(1)]]) { device uint *p = o + 8 * ((n - bi) * 4 + i - bv); p[0] = i; p[1] = n; p[2] = bv; p[3] = bi; p[4] = v.a.x | uint(v.a.y) << 8 | uint(v.a.z) << 16; p[5] = v.b; p[6] = as_type<uint>(v.c); p[7] = 1; }\n");
    id s = sketch(lib, "vs", NULL), d = object("MTLVertexDescriptor"), b = buffer(4096), out = buffer(4096), index = buffer(64), args = buffer(64), t = texture(70, 16, 16);
    static const struct { NSUInteger format, offset; } at[] = {{2 /* uchar3 */, 1}, {49 /* ushort */, 5}, {28 /* float */, 9}};
    for (unsigned i = 0; i < 3; i++) { id a = [[d attributes] objectAtIndexedSubscript:i]; [a setFormat:at[i].format], [a setOffset:at[i].offset], [a setBufferIndex:0]; }
    [[[d layouts] objectAtIndexedSubscript:0] setStride:13];
    [s setVertexDescriptor:d], [s setRasterizationEnabled:0];
    uint8_t *const v = [b contents];
    for (int i = 0; i < 4096; i++) v[i] = (uint8_t)(i * 37 + i / 256);
    for (int i = 0; i < 6; i++) ((uint16_t *)[index contents])[i] = (uint16_t)i;
    memcpy([args contents], (const uint32_t[9]){4, 2, 10, 3, 4, 2, 0, 10, 3}, 36);
    id p = pipeline_of(s);
    int off[4] = {0}, odd = 0;
    for (int way = 0; way < 4; way++) {
        memset([out contents], 0, 4096);
        id e = plain_pass(t);
        [e setRenderPipelineState:p], [e setVertexBuffer:b offset:0 atIndex:0], [e setVertexBuffer:out offset:0 atIndex:1];
        if (way == 0) [e drawPrimitives:0 vertexStart:10 vertexCount:4 instanceCount:2 baseInstance:3];
        if (way == 1) [e drawIndexedPrimitives:0 indexCount:4 indexType:0 indexBuffer:index indexBufferOffset:0 instanceCount:2 baseVertex:10 baseInstance:3];
        if (way == 2) [e drawPrimitives:0 indirectBuffer:args indirectBufferOffset:0];
        if (way == 3) [e drawIndexedPrimitives:0 indexType:0 indexBuffer:index indexBufferOffset:0 indirectBuffer:args indirectBufferOffset:16];
        [e endEncoding];
        if (!finish((const char *const[]){"what a vertex is told", "the same with indices", "the same, indirect", "the same, indirect with indices"}[way])) return;
        for (uint32_t n = 0; n < 8; n++) {
            const uint32_t *const o = (const uint32_t *)[out contents] + 8 * n, i = 10 + n % 4;
            const uint8_t *const from = v + 13 * i;
            uint32_t c;
            memcpy(&c, from + 9, 4);
            off[way] += o[7] != 1 || o[0] != i || o[1] != 3 + n / 4 || o[2] != 10 || o[3] != 3;
            odd += o[4] != (from[1] | (uint32_t)from[2] << 8 | (uint32_t)from[3] << 16) || o[5] != (from[5] | (uint32_t)from[6] << 8) || o[6] != c;
        }
    }
    CLAIM("supportsBaseVertexInstanceDrawing", !off[0] && !off[1], "vertex, instance and their first numbers: %d and with indices %d of 8 wrong", off[0], off[1]);
    CLAIM("supportsIndirectDrawAndDispatch", !off[2] && !off[3], "and out of a buffer: %d and %d of 8 wrong", off[2], off[3]);
    CLAIM("supportsUnalignedVertexFetch", !odd, "attributes at odd places, 13 bytes a vertex: %d of 32 wrong", odd);
}
/* The GPU also runs vertices next to those of the draw. They must not count, not write, and not read behind the end of a buffer, where there is nothing */
static void only_these_vertices(void) {
    enum { STRIDE = 48, LENGTH = 1 << 20, LAST = LENGTH / STRIDE - 1 };
    id lib = library(HEAD "vertex void vs(uint i [[vertex_id]], constant packed_uint3 *from [[buffer(0)]], device atomic_uint *n [[buffer(1)]], device uint *o [[buffer(2)]]) {\n"
        "  uint k = atomic_fetch_add_explicit(n, 1, memory_order_relaxed); uint3 v = from[i * 4 + 3]; o[k] = i + v.x + v.y + v.z; }\n");
    id s = sketch(lib, "vs", NULL), b = buffer(LENGTH), n = buffer(64), out = buffer(4096), t = texture(70, 16, 16), index = buffer(64);
    [s setRasterizationEnabled:0];
    id p = pipeline_of(s);
    for (uint32_t i = 0; i < 3; i++) ((uint32_t *)[index contents])[i] = LAST - 2 + i;
    for (int way = 0; way < 3; way++) {
        memset([out contents], 0, 4096), memset([n contents], 0, 64);
        id e = plain_pass(t);
        [e setRenderPipelineState:p], [e setVertexBuffer:b offset:0 atIndex:0], [e setVertexBuffer:n offset:0 atIndex:1], [e setVertexBuffer:out offset:0 atIndex:2];
        if (way == 0) [e drawPrimitives:3 vertexStart:(NSUInteger)LAST - 2 vertexCount:3];
        if (way == 1) [e drawPrimitives:0 vertexStart:5 vertexCount:1 instanceCount:3 baseInstance:0];
        if (way == 2) [e drawIndexedPrimitives:3 indexCount:3 indexType:1 indexBuffer:index indexBufferOffset:0 instanceCount:1 baseVertex:0 baseInstance:0];
        [e endEncoding];
        if (!finish((const char *const[]){"the last vertices of a buffer", "one vertex, three times", "the last vertices of a buffer, with indices"}[way])) return;
        const uint32_t times = *(uint32_t *)[n contents], *const o = [out contents];
        unsigned found = 0;
        for (uint32_t v = 0; v < 3; v++) for (uint32_t k = 0; k < times && k < 1024; k++) if (o[k] == (way == 1 ? 5 : LAST - 2 + v)) { found++; break; }
        if (way < 2) CHECK(times == 3 && found == 3, "%s: %u vertices ran (3), %u of 3 found", way ? "one vertex, three times" : "the last three of a buffer", times, found);
        else CHECK(times >= 3 && found == 3, "the last three of a buffer, with indices: %u vertices ran (3 or more), %u of 3 found", times, found);
    }
}
static void all_attributes(void) { /* as many as there may be, each with a value of its own, from three buffers and in two orders: one that reads as 0 or as its neighbour is seen */
    enum { N = 31, VERTICES = 3 };
    char text[6000];
    int n = snprintf(text, sizeof(text), HEAD "struct at {");
    for (int i = 0; i < N; i++) n += snprintf(text + n, sizeof(text) - (size_t)n, " float4 a%d [[attribute(%d)]];", i, i);
    n += snprintf(text + n, sizeof(text) - (size_t)n, " };\nvertex void vs(at v [[stage_in]], uint i [[vertex_id]], device float4 *o [[buffer(9)]]) {");
    for (int i = 0; i < N; i++) n += snprintf(text + n, sizeof(text) - (size_t)n, " o[i * %d + %d] = v.a%d;", N, i, i);
    snprintf(text + n, sizeof(text) - (size_t)n, " }\n");
    id s = sketch(library(text), "vs", NULL), d = object("MTLVertexDescriptor"), b[3], out = buffer(N * VERTICES * 16), t = texture(70, 16, 16);
    for (int k = 0; k < 3; k++) {
        b[k] = buffer(N * VERTICES * 16), [[[d layouts] objectAtIndexedSubscript:(NSUInteger)k] setStride:N * 16];
        for (int q = 0; q < N * VERTICES * 4; q++) ((float *)[b[k] contents])[q] = (float)(10000 * (k + 1) + q);
    }
    for (int i = 0; i < N; i++) { id a = [[d attributes] objectAtIndexedSubscript:(NSUInteger)i]; [a setFormat:31], [a setOffset:(NSUInteger)(N - 1 - i) * 16], [a setBufferIndex:(NSUInteger)i % 3]; }
    [s setVertexDescriptor:d], [s setRasterizationEnabled:0];
    id p = pipeline_of(s), e = plain_pass(t);
    [e setRenderPipelineState:p], [e setVertexBuffer:out offset:0 atIndex:9];
    for (NSUInteger k = 0; k < 3; k++) [e setVertexBuffer:b[k] offset:0 atIndex:k];
    [e drawPrimitives:0 vertexStart:0 vertexCount:VERTICES], [e endEncoding];
    if (!finish("31 attributes")) return;
    const float *const o = [out contents];
    int off = 0, first = -1;
    for (int v = 0; v < VERTICES; v++) for (int i = 0; i < N; i++) for (int c = 0; c < 4; c++)
        if (o[(v * N + i) * 4 + c] != 10000 * (i % 3 + 1) + (v * N + N - 1 - i) * 4 + c) off++, first = first < 0 ? i : first;
    CHECK(!off, "31 attributes, each with values of its own: %d of %d numbers wrong, the first in attribute %d", off, N * VERTICES * 4, first);
}
static void clamped_depth(void) {
    id s = sketch(library(DRAWING), "vs", "fs"), t = texture(70, 16, 16), z = texture(252, 16, 16);
    [s setDepthAttachmentPixelFormat:252];
    id p = pipeline_of(s);
    for (NSUInteger clamp = 0; clamp < 2; clamp++) {
        id pass = object("MTLRenderPassDescriptor"), za = [pass depthAttachment];
        target(pass, 0, t, 2, 1, 0, 0, 0, 1), [za setTexture:z], [za setLoadAction:2], [za setClearDepth:.5], [za setStoreAction:1];
        id e = [begin() renderCommandEncoderWithDescriptor:pass];
        float v[32], deep;
        uint8_t px[4];
        square(v, -1, -1, 1, 1, 1.5f, 1, 1, 1, 1);
        [e setRenderPipelineState:p], [e setDepthStencilState:depth_state(7, 1, 7, 0)], [e setDepthClipMode:clamp], [e setVertexBytes:v length:128 atIndex:0], [e drawPrimitives:4 vertexStart:0 vertexCount:4], [e endEncoding];
        if (!finish("behind the end")) return;
        one_texel(z, 5, 5, &deep, 4), one_texel(t, 5, 5, px, 4);
        CLAIM("supportsDepthClipMode", clamp ? px[0] == 255 && deep == 1 : !px[0] && deep == .5f, "a depth of 1.5 is %s: colour %d, depth %g", clamp ? "clamped" : "cut off", px[0], deep);
    }
}
static void invariant_place(void) { /* two functions that do different things beside it have to hit the same depth */
    id lib = library(HEAD "struct v { float4 p [[position, invariant]]; float4 c; };\nstatic float4 corner(uint i) { return float4(i == 1 ? 3.0 : -1.0, i == 2 ? 3.0 : -1.0, .3, 1); }\n"
        "vertex v a(uint i [[vertex_id]], constant float4x4 &m [[buffer(0)]]) { v o; o.p = m * corner(i); o.c = float4(1, 0, 0, 1); return o; }\n"
        "vertex v b(uint i [[vertex_id]], constant float4x4 &m [[buffer(0)]]) { float4 q = corner(i); v o; o.p = m * q; o.c = float4(0, 1, 0, 1) + m[2] * q.z * 1e-9; return o; }\nfragment float4 fs(v i [[stage_in]]) { return i.c; }\n"), t = texture(70, 64, 64), pass = object("MTLRenderPassDescriptor"), za = [pass depthAttachment], p[2];
    for (int i = 0; i < 2; i++) { id s = sketch(lib, i ? "b" : "a", "fs"); [s setDepthAttachmentPixelFormat:252], p[i] = pipeline_of(s); }
    target(pass, 0, t, 2, 1, 0, 0, 1, 1), [za setTexture:texture(252, 64, 64)], [za setLoadAction:2], [za setClearDepth:1];
    id e = [begin() renderCommandEncoderWithDescriptor:pass];
    static const float m[16] = {1.1f, .01f, .03f, 0, -.02f, 1.07f, .013f, 0, .1f, .2f, .7f, .05f, 0, 0, .1f, 1};
    [e setVertexBytes:m length:64 atIndex:0], [e setRenderPipelineState:p[0]], [e setDepthStencilState:depth_state(1, 1, 7, 0)], [e drawPrimitives:3 vertexStart:0 vertexCount:3];
    [e setRenderPipelineState:p[1]], [e setDepthStencilState:depth_state(2, 0, 7, 0)], [e drawPrimitives:3 vertexStart:0 vertexCount:3], [e endEncoding]; /* only where it is equal */
    if (!finish("the same place")) return;
    static uint8_t px[64 * 64 * 4];
    int red = 0, green = 0;
    [t getBytes:px bytesPerRow:256 fromRegion:region(64, 64) mipmapLevel:0];
    for (int i = 0; i < 4096; i++) red += px[4 * i] == 255, green += px[4 * i + 1] == 255;
    CLAIM("supportsInvariantVertexPosition", !red && green > 3000, "the same depth from two vertex functions: %d pixels hit, %d missed", green, red);
}
static void fragment_writes(void) {
    id lib = library(HEAD FULL "fragment float4 f(full i [[stage_in]], texture2d<float, access::write> w [[texture(0)]]) { uint2 q = uint2(i.p.xy); w.write(float4(q.y * 16 + q.x), q); return float4(1); }\n"), w = texture(55, 16, 16), e = plain_pass(texture(70, 16, 16));
    [e setRenderPipelineState:pipeline_of(sketch(lib, "whole", "f"))], [e setFragmentTexture:w atIndex:0], [e drawPrimitives:3 vertexStart:0 vertexCount:3], [e endEncoding];
    if (!finish("written by a fragment")) return;
    float v[256];
    int off = 0;
    [w getBytes:v bytesPerRow:64 fromRegion:region(16, 16) mipmapLevel:0];
    for (int i = 0; i < 256; i++) off += v[i] != i;
    CLAIM("supportsRenderTextureWrites", !off, "a texture written by fragments: %d of 256 texels wrong", off);
}
static void region_of_inputs(void) { /* stage_in only from one place on, which a buffer names */
    id lib = library(HEAD "struct in { float v [[attribute(0)]]; };\nkernel void k(in a [[stage_in]], uint i [[thread_position_in_grid]], device float *o [[buffer(0)]]) { o[i] = a.v; }\n"), d = object("MTLComputePipelineDescriptor"), s = [(id)objc_getClass("MTLStageInputOutputDescriptor") stageInputOutputDescriptor], error = nil;
    id at = [[s attributes] objectAtIndexedSubscript:0], l = [[s layouts] objectAtIndexedSubscript:1];
    [at setFormat:28], [at setBufferIndex:1], [l setStride:4], [l setStepFunction:5];
    [d setComputeFunction:[lib newFunctionWithName:string("k")]], [d setStageInputDescriptor:s];
    id p = [device newComputePipelineStateWithDescriptor:d options:0 reflection:NULL error:&error], in = buffer(256), out = buffer(256), where = buffer(64), e = [begin() computeCommandEncoder];
    need(p, "a pipeline with inputs", error);
    for (int i = 0; i < 64; i++) ((float *)[in contents])[i] = (float)i;
    memcpy([where contents], (const uint32_t[6]){20, 0, 0, 16, 1, 1}, 24);
    [e setComputePipelineState:p], [e setBuffer:out offset:0 atIndex:0], [e setBuffer:in offset:0 atIndex:1];
    [e setStageInRegionWithIndirectBuffer:where indirectBufferOffset:0], [e dispatchThreads:size3(16, 1, 1) threadsPerThreadgroup:size3(16, 1, 1)], [e endEncoding];
    if (!finish("inputs from a place on")) return;
    int off = 0;
    for (int i = 0; i < 16; i++) off += ((float *)[out contents])[i] != 20 + i;
    CLAIM("supportsIndirectStageInRegion", !off, "inputs from element 20 on, as a buffer says: %d of 16 wrong, the first is %g", off, ((float *)[out contents])[0]);
}
static void waits_in_a_pass(void) { /* what fragments wrote is read by later ones behind a barrier */
    id lib = library(HEAD FULL "fragment float4 w(full i [[stage_in]], device uint *b [[buffer(0)]]) { uint2 q = uint2(i.p.xy); b[q.y * 16 + q.x] = 5; return float4(0); }\n"
        "fragment float4 r(full i [[stage_in]], device uint *b [[buffer(0)]]) { uint2 q = uint2(i.p.xy); return float4(b[255 - q.y * 16 - q.x] == 5 ? 1 : 0); }\n"), t = texture(70, 16, 16), e = plain_pass(t);
    [e setRenderPipelineState:pipeline_of(sketch(lib, "whole", "w"))], [e setFragmentBuffer:buffer(1024) offset:0 atIndex:0], [e drawPrimitives:3 vertexStart:0 vertexCount:3];
    [e memoryBarrierWithScope:1 afterStages:2 beforeStages:2];
    [e setRenderPipelineState:pipeline_of(sketch(lib, "whole", "r"))], [e drawPrimitives:3 vertexStart:0 vertexCount:3], [e endEncoding];
    if (!finish("a barrier in a pass")) return;
    uint8_t px[1024];
    int off = 0;
    [t getBytes:px bytesPerRow:64 fromRegion:region(16, 16) mipmapLevel:0];
    for (int i = 0; i < 256; i++) off += px[4 * i] != 255;
    CLAIM("supportsRenderMemoryBarrier", !off, "fragments behind a barrier read what those before it wrote: %d of 256 wrong", off);
}
static void odd_grids(void) { /* the last groups are smaller, in every direction */
    id p = kernel_of(library(HEAD "kernel void k(device uint *o [[buffer(0)]], uint3 p [[thread_position_in_grid]], uint3 n [[threads_per_grid]], uint3 t [[thread_position_in_threadgroup]], uint3 g [[threadgroup_position_in_grid]], uint3 s [[threads_per_threadgroup]], uint3 d [[dispatch_threads_per_threadgroup]], uint3 gs [[threadgroups_per_grid]]) {\n"
        "  bool right = all(p == g * d + t) && all(t < s) && all(s == min(d, n - g * d)) && all(gs == (n + d - 1) / d); o[p.z * n.x * n.y + p.y * n.x + p.x] += right ? 1 : 100; }\n"), "k"), b = buffer(65536);
    static const unsigned char grids[][6] = {{1, 1, 1, 1, 1, 1}, {3, 1, 1, 8, 1, 1}, {17, 1, 1, 16, 1, 1}, {5, 7, 3, 4, 4, 2}, {37, 19, 1, 8, 8, 1}, {31, 2, 9, 32, 1, 4}, {100, 3, 1, 7, 2, 1}, {64, 4, 4, 8, 4, 2}};
    int off = 0;
    for (unsigned i = 0; i < COUNT(grids); i++) {
        const unsigned char *const g = grids[i];
        memset([b contents], 0, 65536);
        id e = [begin() computeCommandEncoder];
        [e setComputePipelineState:p], [e setBuffer:b offset:0 atIndex:0], [e dispatchThreads:size3(g[0], g[1], g[2]) threadsPerThreadgroup:size3(g[3], g[4], g[5])], [e endEncoding];
        if (!finish("odd grids")) return;
        const int n = g[0] * g[1] * g[2];
        int wrong = 0;
        for (int q = 0; q < 16384; q++) wrong += ((uint32_t *)[b contents])[q] != (q < n);
        if (wrong) CHECK(0, "%d x %d x %d threads in groups of %d x %d x %d: %d wrong", g[0], g[1], g[2], g[3], g[4], g[5], wrong);
        off += wrong;
    }
    CLAIM("supportsNonUniformThreadgroupSize supportsReadWriteBufferArguments", !off, "8 grids that don't end where a group does: %d threads wrong", off);
}
static void sixteen_bits_deep(void) {
    id s = sketch(library(DRAWING), "vs", "fs"), z = texture(250, 16, 16), pass = object("MTLRenderPassDescriptor"), za = [pass depthAttachment];
    [s setDepthAttachmentPixelFormat:250], target(pass, 0, texture(70, 16, 16), 2, 1, 0, 0, 0, 1), [za setTexture:z], [za setLoadAction:2], [za setClearDepth:1], [za setStoreAction:1];
    id e = [begin() renderCommandEncoderWithDescriptor:pass];
    float v[32];
    uint16_t deep;
    square(v, -1, -1, 1, 1, .25f, 1, 1, 1, 1);
    [e setRenderPipelineState:pipeline_of(s)], [e setDepthStencilState:depth_state(1, 1, 7, 0)], [e setVertexBytes:v length:128 atIndex:0], [e drawPrimitives:4 vertexStart:0 vertexCount:4], [e endEncoding];
    if (!finish("16 bits of depth")) return;
    one_texel(z, 5, 5, &deep, 2);
    CLAIM("16-bit_depth", near(deep, 16383.75, 1), "a depth of .25 in 16 bits: %d (16384)", deep);
}

/* ---- pipelines and libraries ---- */

static void described(void) { /* the arguments of a pipeline, as the source has them */
    id lib = library(HEAD "struct s { float4 a; float b[3]; };\nkernel void k(constant s &first [[buffer(2)]], device float *out [[buffer(7)]], texture2d<float> pic [[texture(3)]], sampler smp [[sampler(1)]], threadgroup float *mem [[threadgroup(0)]], uint i [[thread_position_in_grid]]) {\n"
        "  mem[0] = first.b[1]; threadgroup_barrier(mem_flags::mem_threadgroup); out[i] = pic.sample(smp, float2(.5), level(0)).x + mem[0]; }\n");
    id r = nil, error = nil, p = [device newComputePipelineStateWithFunction:[lib newFunctionWithName:string("k")] options:3 reflection:&r error:&error];
    need(p, "a pipeline with its description", error), need(r, "the description", nil);
    static const struct { const char *name; NSUInteger type, index; } want[] = {{"first", 0, 2}, {"out", 0, 7}, {"pic", 2, 3}, {"smp", 3, 1}, {"mem", 1, 0}};
    id all_ = [r bindings];
    int found = 0;
    for (NSUInteger i = 0; i < [all_ count]; i++) for (unsigned w = 0; w < COUNT(want); w++) {
        id b = [all_ objectAtIndex:i];
        if (!strcmp([[b name] UTF8String], want[w].name)) found += [b type] == want[w].type && [b index] == want[w].index && [b isUsed];
    }
    CHECK(found == 5, "%d of 5 arguments with the right name, kind and index, of %lu", found, [all_ count]);
}
static void not_compiled(void) { /* what is wrong gives nil and a reason */
    id error = nil, l = [device newLibraryWithSource:string("this is no program") options:nil error:&error];
    CHECK(!l && error, "no Metal: library %d, error %d", l != nil, error != nil);
    l = library(HEAD "kernel void k(device uint *o [[buffer(0)]], uint i [[thread_index_in_threadgroup]]) { threadgroup uint t[20000]; t[i] = i; threadgroup_barrier(mem_flags::mem_threadgroup); o[i] = t[i ^ 1]; }\nconstant int c [[function_constant(1)]];\nkernel void n(device int *o [[buffer(0)]]) { o[0] = c; }\n");
    error = nil;
    id p = [device newComputePipelineStateWithFunction:[l newFunctionWithName:string("k")] error:&error];
    CHECK(!p && error, "a kernel that needs more memory for its group than there is: pipeline %d, error %d", p != nil, error != nil);
    CHECK(![l newFunctionWithName:string("nobody")], "a function that isn't there is nil");
    /* A constant without a value: Metal itself makes the function, and nothing in there says so any more. So it is a pipeline like any other, and only has to be one */
    error = nil;
    id f = [l newFunctionWithName:string("n") constantValues:object("MTLFunctionConstantValues") error:&error];
    id q = f ? [device newComputePipelineStateWithFunction:f error:&error] : nil;
    CHECK(q || error, "a function whose constant has no value: function %d, pipeline %d, %s", f != nil, q != nil, why(error));
    const int seven = 7;
    id v = object("MTLFunctionConstantValues"), out = buffer(16);
    [v setConstantValue:&seven type:29 atIndex:1];
    f = [l newFunctionWithName:string("n") constantValues:v error:&error], need(f, "a function with its constant", error);
    static id made; /* by another thread, while we wait */
    static int done;
    [device newComputePipelineStateWithFunction:f completionHandler:^(id q, id x) { made = [q retain], __atomic_store_n(&done, 1, __ATOMIC_RELEASE); }];
    for (int i = 0; i < 10000 && !__atomic_load_n(&done, __ATOMIC_ACQUIRE); i++) sleep_ms(1);
    need(made, "a pipeline made by another thread", nil);
    id e = [begin() computeCommandEncoder];
    [e setBuffer:out offset:0 atIndex:0];
    if (run_kernel(made, e, size3(1, 1, 1), size3(1, 1, 1), "made by another thread")) CLAIM("function_constants", *(int *)[out contents] == 7, "a pipeline with a constant, made by another thread: %d (7)", *(int *)[out contents]);
}

/* A function that only reads, with indices: the GPU runs the vertices next to these three, too, and they read behind the buffer */
static void behind_the_end(void) {
    enum { STRIDE = 48, LENGTH = 1 << 20, LAST = LENGTH / STRIDE - 1 };
    id lib = library(HEAD "struct v { float4 at [[position]]; float c; };\nstruct from { packed_float4 at; packed_float4 more[2]; };\n"
        "vertex v vs(uint i [[vertex_id]], device const from *p [[buffer(0)]]) { v o; o.at = float4(p[i].at); o.c = p[i].more[1].w; return o; }\nfragment float4 fs(v i [[stage_in]]) { return float4(i.c); }\n");
    id b = buffer(LENGTH), index = buffer(64), t = texture(70, 16, 16), e = plain_pass(t);
    float *const v = [b contents];
    for (uint32_t i = 0; i < 3; i++) {
        const float at[4] = {i == 1 ? 3 : -1, i == 2 ? 3 : -1, 0, 1};
        memcpy(v + STRIDE / 4 * (LAST - 2 + i), at, 16), v[STRIDE / 4 * (LAST - 2 + i) + 11] = 1, ((uint32_t *)[index contents])[i] = LAST - 2 + i;
    }
    [e setRenderPipelineState:pipeline_of(sketch(lib, "vs", "fs"))], [e setVertexBuffer:b offset:0 atIndex:0];
    [e drawIndexedPrimitives:3 indexCount:3 indexType:1 indexBuffer:index indexBufferOffset:0 instanceCount:1 baseVertex:0 baseInstance:0], [e endEncoding];
    if (!finish("the last three of a buffer, only read, with indices")) return;
    uint8_t px[4];
    one_texel(t, 9, 9, px, 4);
    CHECK(px[0] == 255, "the last three of a buffer, only read, with indices: %d (255)", px[0]);
}
static void (*const all[])(void) = {int64, bits, halves, bfloat16, not_a_number, simd, simd_fill, quads, simd_wait, uniforms, texture_kinds, swizzled, views, stencil_view, written, pointed_to, argument_changes, filtered, least_level, anisotropic, borders, depth_compared,
    wide_colours, more_compressed, vertices, only_these_vertices, behind_the_end, all_attributes, clamped_depth, invariant_place, fragment_writes, region_of_inputs, waits_in_a_pass, odd_grids, sixteen_bits_deep, described, not_compiled};
static void test_features(void) { all[part](); }
const struct test feature_tests[] = {{"features", test_features, COUNT(all)}, {NULL}};
