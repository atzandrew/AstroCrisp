/* SPDX-License-Identifier: MIT */
/* encoders/compute.m as a program calls it, with the real commands/ and resources/. The kernels really run, see encoders_kernels.h, and of all that could begin the
 * GPU takes the newest first.   encoders_compute_test [NAME...] */
#include <stdlib.h>
#include <string.h>

#include "encoders_kernels.h"
#include "encoders/encoder.h"
#include "spi/encoders.h"
#include "spi/commands.h"
#include "fake.h"
#include "program.h"

__attribute__((weak)) void dispatch_set_target_queue(dispatch_queue_t q, dispatch_queue_t target) {}

@interface NSObject (Compute)
- (void)setComputePipelineState:(id)p;
- (void)setBuffer:(id)b offset:(NSUInteger)o atIndex:(NSUInteger)i;
- (void)setBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i;
- (void)setBuffers:(const id *)b offsets:(const NSUInteger *)o withRange:(NSRange)r;
- (void)setBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i;
- (void)setTexture:(id)t atIndex:(NSUInteger)i;
- (void)setTextures:(const id *)t withRange:(NSRange)r;
- (void)setSamplerState:(id)s atIndex:(NSUInteger)i;
- (void)setSamplerState:(id)s lodMinClamp:(float)low lodMaxClamp:(float)high atIndex:(NSUInteger)i;
- (void)setThreadgroupMemoryLength:(NSUInteger)n atIndex:(NSUInteger)i;
- (void)dispatchThreadgroups:(MTLSize)n threadsPerThreadgroup:(MTLSize)g;
- (void)dispatchThreads:(MTLSize)n threadsPerThreadgroup:(MTLSize)g;
- (void)dispatchThreadgroupsWithIndirectBuffer:(id)b indirectBufferOffset:(NSUInteger)o threadsPerThreadgroup:(MTLSize)g;
- (void)setStageInRegion:(MTLRegion)r;
- (void)setStageInRegionWithIndirectBuffer:(id)b indirectBufferOffset:(NSUInteger)o;
- (void)memoryBarrierWithScope:(NSUInteger)s;
- (void)memoryBarrierWithResources:(const id *)r count:(NSUInteger)n;
- (void)useResource:(id)r usage:(NSUInteger)u;
- (void)useHeap:(id)h;
- (void)addAllocation:(id)a;
+ (id)texture2DDescriptorWithPixelFormat:(NSUInteger)f width:(NSUInteger)w height:(NSUInteger)h mipmapped:(BOOL)m;
- (void)setSize:(NSUInteger)v;
- (void)setStorageMode:(NSUInteger)v;
- (void)setLodMaxClamp:(float)v;
- (void)setHazardTrackingMode:(NSUInteger)m;
@end

static id device, queue, step, next, through, handles, team;
static id encoder, commands;
enum { N = 256, UNTRACKED = MTLHazardTrackingModeUntracked << 8 };
#define SIZE(x, y, z) ((MTLSize){x, y, z})

static id buffer_as(NSUInteger words, NSUInteger options) {
    id b = [[device newBufferWithLength:words * 4 options:options] autorelease];
    if (!b) fprintf(stderr, "no buffer\n"), abort();
    return b;
}
static id buffer(NSUInteger words) { return buffer_as(words, 0); }
static uint32_t *in(id b) { return [b contents]; }
static void begin(void) { commands = [queue commandBuffer], encoder = [commands computeCommandEncoder], CHECK(encoder, "no encoder"); }
static void send(id c) { run_on_cpu([c astroCommands]), [c commit]; }
static void end(const char *what) {
    [encoder endEncoding], send(commands), [commands waitUntilCompleted];
    NSError *const e = [commands error];
    CHECK([commands status] == 4 && !e, "%s: status %lu, %s", what, (unsigned long)[commands status], e ? [[e localizedDescription] UTF8String] : "no error");
}
/* So many threads in one group of up to 64 */
static void threads(NSUInteger n) { [encoder dispatchThreads:SIZE(n, 1, 1) threadsPerThreadgroup:SIZE(64, 1, 1)]; }
static uint32_t bad_words(id b, NSUInteger from, NSUInteger n, uint32_t want) {
    uint32_t wrong = 0;
    for (NSUInteger i = 0; i < n; i++) wrong += in(b)[from + i] != want;
    return wrong;
}

static void bindings(void) {
    id a = buffer(4 * N), seed = buffer(64);
    uint32_t five = 5;
    for (unsigned i = 0; i < 64; i++) in(seed)[i] = i;
    begin();
    [encoder setComputePipelineState:step];
    [encoder setBuffer:a offset:0 atIndex:0], [encoder setBytes:&five length:4 atIndex:1], five = 6, threads(N); /* setBytes copies */
    [encoder setBufferOffset:N * 4 atIndex:0], [encoder setBytes:&five length:4 atIndex:1], five = 0, threads(N);
    [encoder setBuffer:seed offset:7 * 4 atIndex:1], [encoder setBufferOffset:2 * N * 4 atIndex:0], threads(N);
    [encoder setBuffers:(const id[]){a, seed} offsets:(const NSUInteger[]){3 * N * 4, 8 * 4} withRange:(NSRange){0, 2}], threads(N);
    end("bindings");
    for (unsigned i = 0; i < 4; i++) CHECK(!bad_words(a, i * N, N, 5 + i), "part %u: %u words are wrong, the first is %u", i, bad_words(a, i * N, N, 5 + i), in(a)[i * N]);

    /* nothing bound, too far, past the end: no crash, and nothing of anybody's is touched */
    begin();
    [encoder setComputePipelineState:step], [encoder setBuffer:a offset:0 atIndex:0], [encoder setBufferOffset:64 atIndex:31], threads(4); /* no buffer 1: 0 */
    [encoder setBuffer:seed offset:0 atIndex:31], [encoder setBuffer:seed offset:0 atIndex:1u << 31], [encoder setBytes:&five length:4 atIndex:500];
    [encoder setTexture:nil atIndex:128], [encoder setSamplerState:nil atIndex:16], [encoder setBufferOffset:4 atIndex:9], [encoder setThreadgroupMemoryLength:16 atIndex:31];
    [encoder setTextures:(const id[]){nil, nil} withRange:(NSRange){127, 2}];
    [encoder setBuffer:seed offset:1 << 20 atIndex:0], threads(4);
    [encoder setBuffer:nil offset:0 atIndex:0], threads(4);
    end("nothing bound");
    CHECK(in(a)[0] == 15 && in(a)[4] == 5, "%u and %u", in(a)[0], in(a)[4]);
    for (unsigned i = 0; i < 64; i++) CHECK(in(seed)[i] == i, "number %u is %u", i, in(seed)[i]);
}

/* What was named with one offset or for one function has to be named again for another */
static void named(void) {
    id a = buffer(1 << 16), b = buffer(1 << 16);
    for (unsigned i = 0; i < 1 << 16; i++) in(a)[i] = 10, in(b)[i] = 20;
    begin();
    [encoder setComputePipelineState:next], [encoder setBuffer:a offset:0 atIndex:0], [encoder setBuffer:b offset:200000 atIndex:1], threads(N); /* reads a, writes the end of b */
    [encoder setBufferOffset:0 atIndex:1], threads(N);                                                                                         /* and its beginning */
    [encoder setComputePipelineState:step], threads(N);                                                                                         /* a is written now, b read */
    end("the same buffers for another function");
    CHECK(!bad_words(b, 50000, N, 11), "%u", in(b)[50000]);
    CHECK(!bad_words(b, 0, N, 11), "%u", in(b)[0]);
    CHECK(!bad_words(a, 0, N, 41), "%u", in(a)[0]);
    CHECK(in(b)[N] == 20 && in(a)[N] == 10, "more than that was written");

    /* more of them than the first table has room for */
    id many[200];
    for (unsigned i = 0; i < 200; i++) many[i] = buffer(N), in(many[i])[0] = i;
    begin(), [encoder setComputePipelineState:next];
    for (unsigned i = 0; i + 1 < 200; i++) [encoder setBuffer:many[i] offset:0 atIndex:0], [encoder setBuffer:many[i + 1] offset:0 atIndex:1], threads(1);
    end("200 buffers");
    for (unsigned i = 0; i < 200; i++) CHECK(in(many[i])[0] == i, "number %u is %u", i, in(many[i])[0]); /* each from the one before */
}

/* Each resource is listed once, however often it is named */
static void listed(void) {
    enum { MANY = 1000 };
    static struct g57m_resource all[MANY];
    struct g57e_encoder e;
    id c = [queue commandBuffer];
    g57e_begin(&e, [c astroCommands], 0, false);
    for (unsigned round = 0; round < 3; round++) for (unsigned i = 0; i < MANY; i++) g57e_use(&e, &all[i], round ? G57_READS : G57_WRITES, 100 - 10 * round, round == 2 ? 200 : 20, i % 7 == 0);
    CHECK(e.uses.count == MANY, "%u", e.uses.count);
    for (unsigned i = 0; i < MANY; i++) {
        const struct g57m_use *const u = &e.uses.use[i];
        CHECK(u->resource == &all[i] && u->access == (G57_READS | G57_WRITES) && u->offset == 80 && u->bytes == 200 && u->residency == (i % 7 == 0), "number %u: %u, %llu and %llu bytes", i, u->access,
              (unsigned long long)u->offset, (unsigned long long)u->bytes);
    }
    g57e_use(&e, &all[5], G57_READS, 90, 0, false), CHECK(e.uses.use[5].bytes == 0 && e.uses.use[5].offset == 80); /* to the end */
    g57e_use(&e, &all[5], G57_READS, 0, 0, true), CHECK(e.uses.count == MANY + 1, "%u", e.uses.count); /* from a residency set it is another kind */
    e.uses.count = 0, g57e_end(&e);
}

static void order(void) {
    const uint32_t one = 1, two = 2;
    for (unsigned untracked = 0; untracked < 2; untracked++) { /* ours to order, or the program's by fences */
        id a = buffer_as(N, untracked ? UNTRACKED : 0), fence = [[device newFence] autorelease];
        uint32_t want = 0;
        commands = [queue commandBuffer];
        for (uint32_t i = 0; i < 12; i++) {
            encoder = [commands computeCommandEncoder];
            if (untracked && i) [encoder waitForFence:fence];
            [encoder setComputePipelineState:step], [encoder setBuffer:a offset:0 atIndex:0], [encoder setBytes:&i length:4 atIndex:1], threads(N);
            if (untracked) [encoder updateFence:fence];
            [encoder endEncoding], want = 3 * want + i;
        }
        encoder = nil, end(untracked ? "12 encoders with a fence" : "12 encoders");
        CHECK(!bad_words(a, 0, N, want), "%s: %u and not %u", untracked ? "by fences" : "tracked", in(a)[0], want);
    }
    /* an encoder that only hands a fence on */
    id a = buffer_as(N, UNTRACKED), f = [[device newFence] autorelease], g = [[device newFence] autorelease];
    commands = [queue commandBuffer];
    encoder = [commands computeCommandEncoder], [encoder setComputePipelineState:step], [encoder setBuffer:a offset:0 atIndex:0], [encoder setBytes:&one length:4 atIndex:1], threads(N);
    [encoder updateFence:f], [encoder endEncoding];
    encoder = [commands computeCommandEncoder], [encoder waitForFence:f], [encoder updateFence:g], [encoder endEncoding];
    encoder = [commands computeCommandEncoder], [encoder waitForFence:g], [encoder setComputePipelineState:step], [encoder setBuffer:a offset:0 atIndex:0], [encoder setBytes:&two length:4 atIndex:1], threads(N);
    end("a fence handed on");
    CHECK(!bad_words(a, 0, N, 5), "%u", in(a)[0]);

    for (unsigned concurrent = 0; concurrent < 2; concurrent++) {
        uint32_t want = 0;
        a = buffer(4 * N), commands = [queue commandBuffer];
        encoder = [commands computeCommandEncoderWithDispatchType:concurrent ? MTLDispatchTypeConcurrent : MTLDispatchTypeSerial];
        [encoder setComputePipelineState:step];
        for (uint32_t i = 0; i < 20; i++) {
            [encoder setBytes:&i length:4 atIndex:1], want = 3 * want + i;
            for (unsigned k = 0; k < 4; k++) [encoder setBuffer:a offset:k * N * 4 atIndex:0], threads(N - 9);
            if (i % 2) [encoder memoryBarrierWithScope:1]; else [encoder memoryBarrierWithResources:&a count:1];
        }
        end(concurrent ? "barriers" : "serial");
        for (unsigned k = 0; k < 4; k++) CHECK(!bad_words(a, k * N, N - 9, want), "%s, part %u: %u and not %u", concurrent ? "barriers" : "serial", k, in(a)[k * N], want);
    }
}

static void sizes(void) {
    const uint32_t one = 1;
    id a = buffer(4096), args = buffer(8);
    begin(), [encoder setComputePipelineState:step], [encoder setBuffer:a offset:0 atIndex:0], [encoder setBytes:&one length:4 atIndex:1];
    threads(1000); /* uneven, and a full one on the same */
    [encoder dispatchThreadgroups:SIZE(20, 1, 1) threadsPerThreadgroup:SIZE(50, 1, 1)];
    [encoder dispatchThreadgroups:SIZE(0, 1, 1) threadsPerThreadgroup:SIZE(50, 1, 1)], [encoder dispatchThreads:SIZE(9, 0, 1) threadsPerThreadgroup:SIZE(50, 1, 1)];
    end("sizes");
    CHECK(!bad_words(a, 0, 1000, 4) && !in(a)[1000], "%u, %u", in(a)[0], in(a)[1000]);

    memcpy(in(args), (uint32_t[8]){9, 10, 0, 0, 0, 1, 1, 1}, 32); /* a kernel makes it 11, 1, 1 from 10, 0, 0 */
    a = buffer(4096);
    begin(), [encoder setComputePipelineState:next], [encoder setBuffer:args offset:4 atIndex:0], [encoder setBuffer:args offset:16 atIndex:1], threads(3);
    [encoder setComputePipelineState:step], [encoder setBuffer:a offset:0 atIndex:0], [encoder setBytes:&one length:4 atIndex:1];
    [encoder dispatchThreadgroupsWithIndirectBuffer:args indirectBufferOffset:16 threadsPerThreadgroup:SIZE(32, 1, 1)];
    [encoder dispatchThreadgroupsWithIndirectBuffer:args indirectBufferOffset:8 threadsPerThreadgroup:SIZE(32, 1, 1)]; /* 0 groups */
    end("sizes from a buffer");
    CHECK(!bad_words(a, 0, 352, 1) && !in(a)[352], "%u, %u", in(a)[0], in(a)[352]);

    a = buffer(4096); /* threadgroup arguments, one after the other and grown */
    begin(), [encoder setComputePipelineState:team], [encoder setBuffer:a offset:0 atIndex:0], [encoder setThreadgroupMemoryLength:64 atIndex:0], [encoder setThreadgroupMemoryLength:64 atIndex:30];
    [encoder dispatchThreadgroups:SIZE(10, 1, 1) threadsPerThreadgroup:SIZE(16, 1, 1)];
    [encoder setBufferOffset:4096 atIndex:0], [encoder setThreadgroupMemoryLength:512 atIndex:0], [encoder setThreadgroupMemoryLength:512 atIndex:30];
    [encoder dispatchThreadgroups:SIZE(10, 1, 1) threadsPerThreadgroup:SIZE(128, 1, 1)];
    end("threadgroup memory");
    for (unsigned i = 0; i < 160; i++) CHECK(in(a)[i] == 5 * (i % 16 == 15 ? i - 15 : i + 1), "thread %u: %u", i, in(a)[i]);
    for (unsigned i = 0; i < 1280; i++) CHECK(in(a)[1024 + i] == 5 * (i % 128 == 127 ? i - 127 : i + 1), "thread %u of the large ones: %u", i, in(a)[1024 + i]);
}

/* Buffers that only an argument buffer knows */
static void indirectly(void) {
    id d = [[objc_getClass("MTLHeapDescriptor") new] autorelease];
    [d setSize:1 << 20], [d setStorageMode:0];
    id heap = [[device newHeapWithDescriptor:d] autorelease], set = [[device newResidencySetWithDescriptor:nil error:NULL] autorelease];
    for (unsigned how = 0; how < 3; how++) {
        id a = how == 1 ? [[heap newBufferWithLength:N * 8 options:0] autorelease] : buffer(2 * N);
        CHECK(a, "no buffer"), CHECK(!how || [a contents], "no contents");
        for (unsigned i = 0; i < 2 * N; i++) in(a)[i] = i < N ? 100 : 7;
        const uint64_t at = [a gpuAddress];
        begin(), [encoder setComputePipelineState:through], [encoder setBytes:&at length:8 atIndex:0];
        if (how == 0) [encoder useResource:a usage:MTLResourceUsageRead | MTLResourceUsageWrite];
        else if (how == 1) [encoder useHeap:heap];
        else [set addAllocation:a], [set commit], [encoder useResidencySet:set];
        threads(N), end((const char *[]){"useResource", "useHeap", "useResidencySet"}[how]);
        CHECK(!bad_words(a, 0, N, 108), "way %u: %u", how, in(a)[0]);
    }
    /* and the order that useResource gives */
    id a = buffer(2 * N);
    const uint64_t at = [a gpuAddress];
    commands = [queue commandBuffer];
    for (unsigned i = 0; i < 8; i++) {
        encoder = [commands computeCommandEncoder], [encoder setComputePipelineState:i % 2 ? step : through];
        if (i % 2) [encoder setBuffer:a offset:0 atIndex:0], [encoder setBytes:&i length:4 atIndex:1];
        else [encoder setBytes:&at length:8 atIndex:0], [encoder useResource:a usage:MTLResourceUsageRead | MTLResourceUsageWrite];
        threads(N), [encoder endEncoding];
    }
    encoder = nil, end("in turn");
    uint32_t want = 0;
    for (unsigned i = 0; i < 8; i++) want = i % 2 ? 3 * want + i : want + 1;
    CHECK(!bad_words(a, 0, N, want), "%u and not %u", in(a)[0], want);
}

static void textures(void) {
    id t[2], s[2], a = buffer(12);
    for (unsigned i = 0; i < 2; i++) {
        t[i] = [[device newTextureWithDescriptor:[objc_getClass("MTLTextureDescriptor") texture2DDescriptorWithPixelFormat:80 width:16 + i height:16 mipmapped:NO]] autorelease];
        id d = [[objc_getClass("MTLSamplerDescriptor") new] autorelease];
        [d setLodMaxClamp:5 + i], s[i] = [[device newSamplerStateWithDescriptor:d] autorelease];
        CHECK(t[i] && s[i], "no texture or sampler");
    }
    begin(), [encoder setComputePipelineState:handles], [encoder setBuffer:a offset:0 atIndex:0];
    [encoder setTexture:t[0] atIndex:0], [encoder setTexture:t[1] atIndex:127], [encoder setSamplerState:s[0] atIndex:0], [encoder setSamplerState:s[1] atIndex:15], threads(1);
    [encoder setBufferOffset:24 atIndex:0], [encoder setTextures:(const id[]){t[1]} withRange:(NSRange){0, 1}], [encoder setTexture:nil atIndex:127];
    [encoder setSamplerState:s[0] lodMinClamp:1 lodMaxClamp:2 atIndex:0], [encoder setSamplerState:s[1] lodMinClamp:0 lodMaxClamp:1000 atIndex:15], threads(1);
    end("textures and samplers");
    const uint32_t T0 = astro_texture(t[0])->handle, T1 = astro_texture(t[1])->handle, S0 = [s[0] astroSampler]->handle, S1 = [s[1] astroSampler]->handle;
    CHECK(T0 && T1 && T0 != T1 && S0 && S1 && S0 != S1, "%u %u %u %u", T0, T1, S0, S1);
    const uint32_t *const w = in(a);
    CHECK(w[0] == T0 && w[1] == S0 && w[2] == T1 && w[3] == S1 && w[4] == T0 && w[5] == 77, "%u %u, %u %u, %u %u", w[0], w[1], w[2], w[3], w[4], w[5]);
    CHECK(w[6] == T1 && w[7] && w[7] != S0 && w[7] != S1 && !w[8] && w[9] && w[9] != S0 && w[9] != S1 && w[9] != w[7] && w[10] == T1 && w[11] == 77, "later: %u %u, %u %u, %u %u", w[6], w[7], w[8], w[9], w[10], w[11]);
}

static void errors(void) {
    static const char *const WHAT[] = {"no pipeline", "a large group", "an indirect size at 2", "an indirect size past the end", "no indirect buffer", "too much threadgroup memory", "a stage input region", "one in a buffer, past the end", "more than 32 bits of groups"};
    id a = buffer(N);
    const uint32_t one = 1;
    for (unsigned i = 0; i < ARRAY_SIZE(WHAT); i++) {
        memset(in(a), 0, N * 4), begin();
        if (i) [encoder setComputePipelineState:step];
        [encoder setBuffer:a offset:0 atIndex:0], [encoder setBytes:&one length:4 atIndex:1];
        if (i) threads(N);
        switch (i) {
        case 0: threads(N); break;
        case 1: [encoder dispatchThreadgroups:SIZE(1, 1, 1) threadsPerThreadgroup:SIZE(513, 1, 1)]; break;
        case 2: [encoder dispatchThreadgroupsWithIndirectBuffer:a indirectBufferOffset:2 threadsPerThreadgroup:SIZE(8, 1, 1)]; break;
        case 3: [encoder dispatchThreadgroupsWithIndirectBuffer:a indirectBufferOffset:1 << 20 threadsPerThreadgroup:SIZE(8, 1, 1)]; break;
        case 4: [encoder dispatchThreadgroupsWithIndirectBuffer:nil indirectBufferOffset:0 threadsPerThreadgroup:SIZE(8, 1, 1)]; break;
        case 5: [encoder setThreadgroupMemoryLength:1 << 24 atIndex:0]; break;
        case 6: [encoder setStageInRegion:(MTLRegion){{1ull << 32, 0, 0}, {1, 1, 1}}]; break;
        case 7: [encoder setStageInRegionWithIndirectBuffer:a indirectBufferOffset:[a length] - 20]; break;
        default: [encoder dispatchThreadgroups:SIZE(1ull << 32, 1, 1) threadsPerThreadgroup:SIZE(8, 1, 1)];
        }
        [encoder setComputePipelineState:step], threads(N); /* it is swallowed, as all of it */
        [encoder endEncoding], send(commands), [commands waitUntilCompleted];
        CHECK([commands status] == 5 && [commands error], "%s: status %lu", WHAT[i], (unsigned long)[commands status]);
        CHECK([[commands error] code] != MTLCommandBufferErrorOutOfMemory, "%s: it says %s", WHAT[i], [[[commands error] localizedDescription] UTF8String]);
        CHECK(!bad_words(a, 0, N, 0), "%s: something has run", WHAT[i]);
    }
    begin(), [encoder setComputePipelineState:step], [encoder setBuffer:a offset:0 atIndex:0], [encoder setBytes:&one length:4 atIndex:1], threads(N), end("afterwards");
    CHECK(!bad_words(a, 0, N, 1), "%u", in(a)[0]);
}

/* More than numbers of jobs: further units of the same encoder */
static void many(void) {
    enum { MANY = 70000 };
    const uint32_t one = 1;
    id a = buffer_as(64, UNTRACKED), b = buffer_as(64, UNTRACKED), f = [[device newFence] autorelease];
    begin(), [encoder setComputePipelineState:step], [encoder setBuffer:a offset:0 atIndex:0], [encoder setBytes:&one length:4 atIndex:1];
    [encoder updateFence:f];
    for (unsigned i = 0; i < MANY; i++) [encoder dispatchThreadgroups:SIZE(1, 1, 1) threadsPerThreadgroup:SIZE(1, 1, 1)];
    [encoder endEncoding];
    const uint32_t units = [commands astroCommands]->unit.count;
    encoder = [commands computeCommandEncoder], [encoder waitForFence:f], [encoder setComputePipelineState:next], [encoder setBuffer:a offset:0 atIndex:0], [encoder setBuffer:b offset:0 atIndex:1], threads(1);
    end("70,000 dispatches");
    uint32_t want = 0;
    for (unsigned i = 0; i < MANY; i++) want = 3 * want + 1;
    CHECK(units == 2, "%u units", units);
    CHECK(in(a)[0] == want && in(b)[0] == want + 1, "%u, %u and not %u", in(a)[0], in(b)[0], want);
}

/* The program lets go of everything as soon as it may */
static void lives(void) {
    const uint32_t one = 1;
    for (unsigned retained = 0; retained < 2; retained++) {
        id a, out = buffer(N), c;
        void *const pool = objc_autoreleasePoolPush();
        a = [device newBufferWithLength:N * 4 options:0];
        for (unsigned i = 0; i < N; i++) in(a)[i] = 50;
        id own = pipeline_object(device, k_next()), fence = [device newFence];
        c = [retained ? [queue commandBuffer] : [queue commandBufferWithUnretainedReferences] retain];
        encoder = [c computeCommandEncoder], [encoder setComputePipelineState:own], [encoder setBuffer:a offset:0 atIndex:0], [encoder setBuffer:out offset:0 atIndex:1], threads(N);
        [encoder updateFence:fence], [encoder setBytes:&one length:4 atIndex:1], [encoder setBuffer:nil offset:0 atIndex:0], [encoder endEncoding];
        if (retained) [a release], [own release];
        [fence release];
        objc_autoreleasePoolPop(pool);
        id others[4]; /* what was given back is somebody else's at once */
        for (unsigned i = 0; i < 4; i++) { others[i] = [device newBufferWithLength:N * 4 options:0]; for (unsigned k = 0; k < N; k++) in(others[i])[k] = 9; }
        send(c), [c waitUntilCompleted];
        for (unsigned i = 0; i < 4; i++) [others[i] release];
        CHECK([c status] == 4, "status %lu", (unsigned long)[c status]);
        if (!retained) [a release], [own release];
        [c release];
        CHECK(!bad_words(out, 0, N, 51), "%s: %u", retained ? "retained" : "unretained", in(out)[0]);
    }
}

static void *one_thread(void *argument) {
    for (unsigned round = 0; round < 6; round++) {
        void *const pool = objc_autoreleasePoolPush();
        id a = [[device newBufferWithLength:N * 4 options:0] autorelease], args = [[device newBufferWithLength:12 options:0] autorelease], c = [queue commandBuffer];
        memcpy([args contents], (uint32_t[3]){4, 1, 1}, 12);
        uint32_t want = 0;
        for (unsigned e = 0; e < 3; e++) {
            id my = [c computeCommandEncoderWithDispatchType:e % 2];
            [my setComputePipelineState:step], [my setBuffer:a offset:0 atIndex:0];
            for (uint32_t i = 1; i < 5; i++) {
                [my setBytes:&i length:4 atIndex:1], want = 3 * want + i;
                if (i % 2) [my dispatchThreads:SIZE(N, 1, 1) threadsPerThreadgroup:SIZE(60, 1, 1)];
                else [my dispatchThreadgroupsWithIndirectBuffer:args indirectBufferOffset:0 threadsPerThreadgroup:SIZE(64, 1, 1)];
                [my memoryBarrierWithScope:1];
            }
            [my endEncoding];
        }
        send(c), [c waitUntilCompleted];
        CHECK([c status] == 4 && !bad_words(a, 0, N, want), "round %u: status %lu, %u and not %u", round, (unsigned long)[c status], in(a)[0], want);
        objc_autoreleasePoolPop(pool);
    }
    return NULL;
}
static void parallel(void) {
    pthread_t t[4];
    for (unsigned i = 0; i < 4; i++) pthread_create(&t[i], NULL, one_thread, NULL);
    for (unsigned i = 0; i < 4; i++) pthread_join(t[i], NULL);
}

int main(int argc, char **argv) {
    static const struct { const char *name; void (*run)(void); } ALL[] = {{"bindings", bindings}, {"named", named}, {"listed", listed}, {"order", order}, {"sizes", sizes}, {"indirectly", indirectly}, {"textures", textures},
                                                                         {"errors", errors}, {"many", many}, {"lives", lives}, {"parallel", parallel}};
    void *const pool = objc_autoreleasePoolPush();
    fake_g57_set(&(struct fake_g57_settings){.newest_first = true});
    device = [[AstroG57Device alloc] initWithAcceleratorPort:0];
    if (!device) return fprintf(stderr, "no device\n"), 1;
    queue = [device newCommandQueue];
    step = pipeline_object(device, k_step()), next = pipeline_object(device, k_next()), through = pipeline_object(device, k_through());
    handles = pipeline_object(device, k_handles()), team = pipeline_object(device, k_team());
    ((EncodersTestPipeline *)handles)->p->inline_samplers = 4, ((EncodersTestPipeline *)handles)->p->sampler[2] = 77;
    for (unsigned i = 0; i < ARRAY_SIZE(ALL); i++) {
        bool wanted = argc < 2;
        for (int k = 1; k < argc; k++) wanted |= !strcmp(argv[k], ALL[i].name);
        if (!wanted) continue;
        void *const inner = objc_autoreleasePoolPush();
        const unsigned before = atomic_load(&checks_failed);
        ALL[i].run();
        if (atomic_load(&checks_failed) != before) fprintf(stderr, "in %s\n", ALL[i].name);
        objc_autoreleasePoolPop(inner);
    }
    encoder = commands = nil;
    [step release], [next release], [through release], [handles release], [team release], [queue release];
    objc_autoreleasePoolPop(pool);
    fake_idle();
    CHECK(fake_living("AstroG57ComputeEncoder") == 0, "%u encoders are left", fake_living("AstroG57ComputeEncoder"));
    [device release];
    printf("%u chains run, ", atomic_load(&chains_run));
    return check_end("the compute encoder") || fake_wrongs();
}
