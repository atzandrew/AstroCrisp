/* SPDX-License-Identifier: MIT */
/* What runs when, and what happens if it goes wrong: handlers, threads, encoders side by side, hazards, queues, events between programs, errors, objects that go early. */
#include "test.h"

#include <mach/mach.h>
#include <signal.h>

#define KERNELS HEAD \
    "kernel void add(device uint *b [[buffer(0)]], constant uint &k [[buffer(1)]], uint i [[thread_position_in_grid]]) { b[i] += k; }\n" \
    "kernel void mix3(device uint *b [[buffer(0)]], device const uint *c [[buffer(1)]], constant uint &k [[buffer(2)]], uint i [[thread_position_in_grid]]) { b[i] = b[i] * 3 + c[i] + k; }\n" \
    "kernel void slow(device uint *b [[buffer(0)]], constant uint &k [[buffer(1)]], uint i [[thread_position_in_grid]]) { uint x = b[i]; for (uint n = 0; n < 2000; n++) x = x * 1664525 + 1013904223; b[i] = k + (x == 1 ? 1 : 0); }\n"
enum { WORDS = 256 };

static void dispatch(id encoder, id pipeline, NSUInteger threads) {
    [encoder setComputePipelineState:pipeline];
    [encoder dispatchThreads:size3(threads, 1, 1) threadsPerThreadgroup:size3(threads < 64 ? threads : 64, 1, 1)];
}
static void add(id command_buffer, id pipeline, id b, uint32_t k) { /* an encoder of its own */
    id e = [command_buffer computeCommandEncoder];
    [e setBuffer:b offset:0 atIndex:0];
    [e setBytes:&k length:4 atIndex:1];
    dispatch(e, pipeline, WORDS);
    [e endEncoding];
}
static int wrong_words(id b, uint32_t want) {
    const uint32_t *w = [b contents];
    int off = 0;
    for (int i = 0; i < WORDS; i++) off += w[i] != want;
    return off;
}
static int wait_until(const int *what, int is, unsigned ms) {
    for (unsigned t = 0; t < ms && __atomic_load_n(what, __ATOMIC_ACQUIRE) != is; t++) sleep_ms(1);
    return __atomic_load_n(what, __ATOMIC_ACQUIRE) == is;
}

/* ---- handlers ---- */

static void test_handlers(void) {
    id p = kernel_of(library(KERNELS), "add"), b = buffer(WORDS * 4);
    static int scheduled, completed, off;
    id c = [queue commandBuffer];
    CHECK([c status] == 0, "a new command buffer has status %lu (0)", [c status]);
    for (int i = 0; i < 4; i++) {
        [c addScheduledHandler:^(id x) { const NSUInteger s = [x status]; off += scheduled++ != i || completed || s < 3 || s > 4; }];
        [c addCompletedHandler:^(id x) { off += completed++ != i || scheduled != 4 || [x status] != 4 || [x error]; }];
    }
    add(c, p, b, 1);
    [c enqueue];
    CHECK([c status] == 1, "enqueued: status %lu (1)", [c status]);
    [c commit];
    [c waitUntilScheduled];
    [c waitUntilCompleted];
    CHECK(!off && scheduled == 4 && completed == 4 && !wrong_words(b, 1), "four handlers of each kind, before those who wait go on: %d and %d ran, %d out of order", scheduled, completed, off);
    const double s = [c GPUStartTime], e = [c GPUEndTime], k = [c kernelStartTime];
    CHECK(s > 0 && e > s && e - s < 1 && k > 0 && k <= e, "the GPU worked for %.0f us", (e - s) * 1e6);

    /* a handler that commits, and one that waits for another queue */
    static int chained;
    id second = [[device newCommandQueue] autorelease];
    c = [queue commandBuffer];
    add(c, p, b, 1);
    [c addCompletedHandler:^(id x) {
        id n = [second commandBuffer];
        add(n, p, b, 1);
        [n addCompletedHandler:^(id y) { __atomic_store_n(&chained, 2, __ATOMIC_RELEASE); }];
        [n commit], [n waitUntilCompleted];
        chained += chained == 2;
    }];
    [c commit];
    [c waitUntilCompleted];
    CHECK(chained == 3 && !wrong_words(b, 3), "a handler commits to another queue and waits for it: %d (3), %d words wrong", chained, wrong_words(b, 3));

    /* ten thousand with nothing in them, each with a handler, in order */
    static int count, mixed;
    void *pool = objc_autoreleasePoolPush();
    const uint64_t from = now_ns();
    for (int i = 0; i < 10000; i++) {
        c = [queue commandBuffer];
        [c addCompletedHandler:^(id x) { mixed += count != i, __atomic_store_n(&count, count + 1, __ATOMIC_RELEASE); }];
        [c commit];
        if (i % 100 == 99) objc_autoreleasePoolPop(pool), pool = objc_autoreleasePoolPush();
    }
    CHECK(wait_until(&count, 10000, 20000) && !mixed, "10,000 empty command buffers: %d handlers, %d out of order, %lu us each", count, mixed, (unsigned long)((now_ns() - from) / 10000000));
    objc_autoreleasePoolPop(pool);

    /* a queue with two places, and enqueue that says the order while commit turns it around */
    id narrow = [[device newCommandQueueWithMaxCommandBufferCount:2] autorelease], all[2];
    memset([b contents], 0, WORDS * 4);
    id m = kernel_of(library(KERNELS), "mix3"), zero = buffer(WORDS * 4);
    for (int round = 0; round < 50; round++) {
        pool = objc_autoreleasePoolPush();
        for (uint32_t i = 0; i < 2; i++) {
            all[i] = [narrow commandBuffer];
            [all[i] enqueue];
            id x = [all[i] computeCommandEncoder];
            const uint32_t k2 = i ? 5 : 7;
            [x setBuffer:b offset:0 atIndex:0];
            [x setBuffer:zero offset:0 atIndex:1];
            [x setBytes:&k2 length:4 atIndex:2];
            dispatch(x, m, WORDS);
            [x endEncoding];
        }
        [all[1] commit], [all[0] commit], [all[1] waitUntilCompleted];
        objc_autoreleasePoolPop(pool);
    }
    uint32_t want = 0;
    for (int i = 0; i < 50; i++) want = (want * 3 + 7) * 3 + 5;
    CHECK(!wrong_words(b, want), "50 pairs in a queue with two places, committed backwards: %d words wrong", wrong_words(b, want));
}

/* ---- many threads ---- */

static struct { id library, queues[4]; uint64_t until; int off, rounds; } many;
static void *one_of_many(void *number) {
    const uint32_t me = (uint32_t)(uintptr_t)number;
    uint32_t seed = 1234567 * (me + 1);
    void *outer = objc_autoreleasePoolPush();
    id add_ = kernel_of(many.library, "add"), mix_ = kernel_of(many.library, "mix3"), a = buffer(WORDS * 4), b = private_buffer(WORDS * 4), draw = pipeline_of(sketch(many.library, "vs", "fs"));
    for (uint32_t round = 0; now_ns() < many.until; round++) {
        void *pool = objc_autoreleasePoolPush();
        id c = [many.queues[chance(&seed) % 4] commandBuffer], e = [c blitCommandEncoder], image = texture(70, 64, 64);
        uint32_t want = 0x01010101u * (round & 255);
        [e fillBuffer:a range:(NSRange){0, WORDS * 4} value:(uint8_t)round];
        [e fillBuffer:b range:(NSRange){0, WORDS * 4} value:0];
        [e endEncoding];
        if (round % 16 == 7) { [add_ release], [mix_ release], add_ = kernel_of(many.library, "add"), mix_ = kernel_of(many.library, "mix3"); } /* made while others draw */
        for (uint32_t i = 0; i < 1 + chance(&seed) % 6; i++) {
            const uint32_t k = chance(&seed);
            if (k & 1) add(c, add_, a, k), want += k;
            else {
                e = [c computeCommandEncoder];
                [e setBuffer:a offset:0 atIndex:0], [e setBuffer:b offset:0 atIndex:1], [e setBytes:&k length:4 atIndex:2];
                dispatch(e, mix_, WORDS), [e endEncoding], want = want * 3 + k;
            }
        }
        id pass = object("MTLRenderPassDescriptor");
        target(pass, 0, image, 2, 1, 0, 0, 0, 1);
        e = [c renderCommandEncoderWithDescriptor:pass];
        float v[32];
        square(v, -1, -1, 1, 1, .5f, (float)(round % 256) / 255, (float)me / 255, 1, 1);
        [e setRenderPipelineState:draw];
        [e setVertexBytes:v length:128 atIndex:0];
        [e drawPrimitives:4 vertexStart:0 vertexCount:4];
        [e endEncoding];
        [c commit], [c waitUntilCompleted];
        uint8_t last[4];
        [image getBytes:last bytesPerRow:4 fromRegion:(MTLRegion){{63, 63, 0}, {1, 1, 1}} mipmapLevel:0];
        if ([c status] != 4 || wrong_words(a, want) || last[0] != round % 256 || last[1] != me || last[2] != 255) __atomic_fetch_add(&many.off, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&many.rounds, 1, __ATOMIC_RELAXED);
        [image release], [pass release], objc_autoreleasePoolPop(pool);
    }
    [a release], [b release], objc_autoreleasePoolPop(outer);
    return NULL;
}
static void test_threads(void) {
    pthread_t t[8];
    many.library = library(KERNELS "struct v { float4 p [[position]]; float4 c; };\nstruct in { packed_float4 p; packed_float4 c; };\n"
        "vertex v vs(constant in *a [[buffer(0)]], uint i [[vertex_id]]) { v o; o.p = float4(a[i].p); o.c = float4(a[i].c); return o; }\nfragment float4 fs(v i [[stage_in]]) { return i.c; }\n");
    for (int i = 0; i < 4; i++) many.queues[i] = [device newCommandQueue];
    many.until = now_ns() + 60000000000ull;
    for (int i = 0; i < 8; i++) pthread_create(&t[i], NULL, one_of_many, (void *)(uintptr_t)i);
    for (int i = 0; i < 8; i++) pthread_join(t[i], NULL);
    CHECK(!many.off && many.rounds > 100, "8 threads with 4 queues for a minute: %d command buffers, %d wrong", many.rounds, many.off);
}

/* ---- a render encoder in parts ---- */

static struct { id encoder, pipeline; int turn; } slices[8];
static void *draw_slice(void *number) {
    const int me = (int)(uintptr_t)number;
    while (__atomic_load_n(&slices[0].turn, __ATOMIC_ACQUIRE) != 7 - me) usleep(50); /* the last one made ends first */
    float v[32];
    square(v, -1 + me * .25f, -1, 1, 1, .5f, (float)(me + 1) * 30 / 255, 0, 0, 1);
    id e = slices[me].encoder;
    [e setRenderPipelineState:slices[me].pipeline];
    [e setVertexBytes:v length:128 atIndex:0];
    for (int i = 0; i < 20; i++) [e drawPrimitives:4 vertexStart:0 vertexCount:4];
    [e endEncoding];
    __atomic_fetch_add(&slices[0].turn, 1, __ATOMIC_RELEASE);
    return NULL;
}
static void test_parallel(void) {
    id p = pipeline_of(sketch(library(DRAWING), "vs", "fs")), t = texture(70, 64, 16);
    int off = 0, done = 0;
    for (int round = 0; round < 20; round++) {
        void *pool = objc_autoreleasePoolPush();
        id pass = object("MTLRenderPassDescriptor"), c = begin(), whole;
        target(pass, 0, t, 2, 1, 0, 1, 0, 1);
        whole = [c parallelRenderCommandEncoderWithDescriptor:pass];
        need(whole, "parallel encoder", nil);
        pthread_t th[8];
        slices[0].turn = 0;
        for (int i = 0; i < 8; i++) slices[i].encoder = [whole renderCommandEncoder], slices[i].pipeline = p;
        for (int i = 0; i < 8; i++) pthread_create(&th[i], NULL, draw_slice, (void *)(uintptr_t)i);
        for (int i = 0; i < 8; i++) pthread_join(th[i], NULL);
        [whole endEncoding];
        if (finish("parallel")) {
            uint8_t px[64 * 16 * 4];
            [t getBytes:px bytesPerRow:256 fromRegion:region(64, 16) mipmapLevel:0];
            for (int i = 0; i < 64 * 16; i++) off += px[4 * i] != (i % 64 / 8 + 1) * 30 || px[4 * i + 1]; /* each over all before it */
            done++;
        }
        objc_autoreleasePoolPop(pool);
    }
    CHECK(!off && done == 20, "eight parts, ended backwards, drawn in the order in which they were made: %d of 20 passes, %d pixels wrong", done, off);
}

/* ---- random chains against a model on the CPU ---- */

static void test_hazards(void) { /* part: 0 tracked, 1 tracked with concurrent dispatches and barriers, 2 untracked with a fence, 3 tracked in a heap, 4 through textures, too */
    enum { BUFFERS = 5, ROUNDS = 40, STEPS = 24 };
    static const char *const names[] = {"tracked", "concurrent dispatches with barriers", "untracked, with a fence", "in a tracked heap", "with textures between"};
    id lib = library(KERNELS "fragment float4 pen(float4 p [[position]], device uint *b [[buffer(0)]], constant uint &k [[buffer(1)]]) { uint2 q = uint2(p.xy); b[q.y * 16 + q.x] ^= k; return 1; }\n"
        "struct full { float4 p [[position]]; };\nvertex full all(uint i [[vertex_id]]) { return {float4(i == 1 ? 3 : -1, i == 2 ? 3 : -1, .5, 1)}; }\n");
    id mix_ = kernel_of(lib, "mix3"), pen = pipeline_of(sketch(lib, "all", "pen")), b[BUFFERS], heap = nil, fence = [device newFence], paper = texture(70, 16, 16), image = texture(53, 16, 16);
    if (part == 3) {
        id d = object("MTLHeapDescriptor");
        [d setSize:1 << 20];
        [d setStorageMode:0];
        [d setHazardTrackingMode:2];
        heap = [device newHeapWithDescriptor:d];
        need(heap, "a tracked heap", nil);
    }
    for (int i = 0; i < BUFFERS; i++) {
        b[i] = heap ? [heap newBufferWithLength:WORDS * 4 options:0] : [device newBufferWithLength:WORDS * 4 options:part == 2 ? 0x100 : 0];
        need(b[i], "buffer", nil);
    }
    uint32_t seed = 99 + (uint32_t)part, model[BUFFERS][WORDS];
    int off = 0, first = -1;
    for (int round = 0; round < ROUNDS && !off; round++) {
        void *pool = objc_autoreleasePoolPush();
        for (int i = 0; i < BUFFERS; i++) for (int w = 0; w < WORDS; w++) ((uint32_t *)[b[i] contents])[w] = model[i][w] = chance(&seed);
        id c = [queue commandBuffer], open = nil;
        for (int step = 0; step < STEPS; step++) {
            const unsigned to = chance(&seed) % BUFFERS, from = (to + 1 + chance(&seed) % (BUFFERS - 1)) % BUFFERS, what = chance(&seed) % (part == 4 ? 5 : 4);
            const uint32_t k = chance(&seed);
            if (open && what != 2) [open endEncoding], open = nil;
#define ORDER_IN(e) do { if (part == 2) [e waitForFence:fence]; } while (0)
#define ORDER_OUT(e) do { if (part == 2) [e updateFence:fence]; [e endEncoding]; } while (0)
            if (what == 0 || what == 1 || what == 4) {
                id e = [c blitCommandEncoder];
                ORDER_IN(e);
                if (what == 0) { [e fillBuffer:b[to] range:(NSRange){64, WORDS * 4 - 128} value:(uint8_t)k]; for (int w = 16; w < WORDS - 16; w++) model[to][w] = 0x01010101u * (k & 255); }
                if (what == 1) { [e copyFromBuffer:b[from] sourceOffset:0 toBuffer:b[to] destinationOffset:128 * 4 size:128 * 4]; memcpy(model[to] + 128, model[from], 512); }
                if (what == 4) {
                    [e copyFromBuffer:b[from] sourceOffset:0 sourceBytesPerRow:64 sourceBytesPerImage:1024 sourceSize:size3(16, 16, 1) toTexture:image destinationSlice:0 destinationLevel:0 destinationOrigin:(MTLOrigin){0, 0, 0}];
                    [e copyFromTexture:image sourceSlice:0 sourceLevel:0 sourceOrigin:(MTLOrigin){0, 0, 0} sourceSize:size3(16, 16, 1) toBuffer:b[to] destinationOffset:0 destinationBytesPerRow:64 destinationBytesPerImage:1024];
                    memcpy(model[to], model[from], 1024);
                }
                ORDER_OUT(e);
            } else if (what == 2) {
                id e = open ? open : [c computeCommandEncoderWithDispatchType:part == 1];
                if (!open) ORDER_IN(e);
                if (open && part == 1) { if (k & 1) [e memoryBarrierWithScope:1]; else [e memoryBarrierWithResources:(const id[]){b[0], b[1], b[2], b[3], b[4]} count:BUFFERS]; }
                [e setBuffer:b[to] offset:0 atIndex:0], [e setBuffer:b[from] offset:0 atIndex:1], [e setBytes:&k length:4 atIndex:2];
                dispatch(e, mix_, WORDS);
                for (int w = 0; w < WORDS; w++) model[to][w] = model[to][w] * 3 + model[from][w] + k;
                if (part == 2) { ORDER_OUT(e); open = nil; } else open = e;
            } else {
                id pass = object("MTLRenderPassDescriptor");
                target(pass, 0, paper, 0, 0, 0, 0, 0, 0);
                id e = [c renderCommandEncoderWithDescriptor:pass];
                if (part == 2) [e waitForFence:fence beforeStages:1];
                [e setRenderPipelineState:pen];
                [e setFragmentBuffer:b[to] offset:0 atIndex:0], [e setFragmentBytes:&k length:4 atIndex:1];
                [e drawPrimitives:3 vertexStart:0 vertexCount:3];
                if (part == 2) [e updateFence:fence afterStages:2];
                [e endEncoding];
                for (int w = 0; w < WORDS; w++) model[to][w] ^= k;
            }
            if (chance(&seed) % 8 == 0) { if (open) [open endEncoding], open = nil; [c commit], c = [queue commandBuffer]; } /* goes on in another command buffer */
        }
        if (open) [open endEncoding];
        [c commit], [c waitUntilCompleted];
        if ([c status] != 4) CHECK(0, "%s: %s", names[part], why([c error]));
        for (int i = 0; i < BUFFERS; i++) for (int w = 0; w < WORDS; w++) if (((uint32_t *)[b[i] contents])[w] != model[i][w] && !off++) first = round * 10000 + i * 1000 + w;
        objc_autoreleasePoolPop(pool);
    }
    static const char *const claims[] = {"supportsFragmentBufferWrites", "supportsConcurrentComputeDispatch supportsComputeMemoryBarrier", "supportsFragmentBufferWrites", "supportsResourceHeaps supportsSharedStorageHeapResources heaps", "supportsFragmentBufferWrites"};
    CLAIM(claims[part], !off, "%s: %d chains of %d steps, %d words wrong (first %d)", names[part], ROUNDS, STEPS, off, first);
}

/* ---- between queues ---- */

static void test_queues(void) {
    id p = kernel_of(library(KERNELS), "mix3"), b = buffer(WORDS * 4), zero = buffer(WORDS * 4), q[3];
    for (int i = 0; i < 3; i++) q[i] = [device newCommandQueue];
    for (int shared = 0; shared < 2; shared++) { /* each command buffer waits for the one before it, which is in another queue; they are committed in any order */
        void *pool = objc_autoreleasePoolPush();
        id event = shared ? [device newSharedEvent] : [device newEvent], c[60];
        need(event, "event", nil);
        memset([b contents], 0, WORDS * 4);
        uint32_t want = 0;
        for (uint32_t i = 0; i < 60; i++) {
            c[i] = [q[i % 3] commandBuffer];
            if (i) [c[i] encodeWaitForEvent:event value:i];
            id e = [c[i] computeCommandEncoder];
            [e setBuffer:b offset:0 atIndex:0], [e setBuffer:zero offset:0 atIndex:1], [e setBytes:&i length:4 atIndex:2];
            dispatch(e, p, WORDS);
            [e endEncoding];
            [c[i] encodeSignalEvent:event value:i + 1];
            want = want * 3 + i;
        }
        for (int i = 0; i < 20; i++) for (int k = 2; k >= 0; k--) [c[3 * i + k] commit];
        for (int i = 0; i < 60; i++) [c[i] waitUntilCompleted];
        int failed = 0;
        for (int i = 0; i < 60; i++) failed += [c[i] status] != 4;
        CHECK(!failed && !wrong_words(b, want), "60 command buffers in turn in three queues, by a%s event: %d failed, %d words wrong", shared ? " shared" : "n", failed, wrong_words(b, want));
        [event release], objc_autoreleasePoolPop(pool);
    }
    /* an event in the middle of a command buffer: its first half has to run while its second one waits */
    void *pool = objc_autoreleasePoolPush();
    id event = [device newSharedEvent], add_ = kernel_of(library(KERNELS), "add"), c = [q[0] commandBuffer];
    memset([b contents], 0, WORDS * 4);
    add(c, add_, b, 1);
    [c encodeSignalEvent:event value:1];
    [c encodeWaitForEvent:event value:2];
    add(c, add_, b, 1);
    [c commit];
    const int half = [event waitUntilSignaledValue:1 timeoutMS:5000] && !wrong_words(b, 1) && [c status] < 4;
    sleep_ms(20);
    const int waits = [c status] < 4 && !wrong_words(b, 1);
    [event setSignaledValue:2];
    [c waitUntilCompleted];
    CHECK(half && waits && [c status] == 4 && !wrong_words(b, 2), "an event in the middle: the first half is done %d, the second waits %d, then %d words wrong", half, waits, wrong_words(b, 2));
    [event release], objc_autoreleasePoolPop(pool);
}

/* ---- shared events, also with another program ---- */

static void registered(mach_port_t *ports, unsigned want) { /* what the one who started us gave along */
    mach_port_array_t all = NULL;
    mach_msg_type_number_t n = 0;
    mach_ports_lookup(mach_task_self(), &all, &n);
    for (unsigned i = 0; i < want; i++) ports[i] = i < n ? all[i] : 0;
}
static void other_event(void) { /* answers each odd value with the next even one, from the GPU */
    mach_port_t port;
    registered(&port, 1);
    id event = [device newSharedEventWithMachPort:port], p = kernel_of(library(KERNELS), "add"), b = buffer(WORDS * 4);
    need(event, "the other program's event", nil);
    for (uint64_t i = 1; i < 200; i += 2) {
        void *pool = objc_autoreleasePoolPush();
        id c = [queue commandBuffer];
        [c encodeWaitForEvent:event value:i];
        add(c, p, b, 1);
        [c encodeSignalEvent:event value:i + 1];
        [c commit];
        if (i % 20 == 1) [c waitUntilCompleted];
        objc_autoreleasePoolPop(pool);
    }
    [event waitUntilSignaledValue:200 timeoutMS:20000];
    CHECK(!wrong_words(b, 100), "%d words wrong", wrong_words(b, 100));
}
static void other_waits(void) { /* has work that waits for what never comes, work that runs, and is killed */
    mach_port_t port;
    registered(&port, 1);
    id event = [device newSharedEventWithMachPort:port], p = kernel_of(library(KERNELS), "slow"), b = buffer(WORDS * 4), other = [device newCommandQueue], c = [queue commandBuffer];
    need(event, "the other program's event", nil);
    [c encodeWaitForEvent:event value:1u << 30];
    add(c, p, b, 1);
    [c encodeSignalEvent:event value:(1u << 30) + 1];
    [c commit];
    for (;;) {
        void *pool = objc_autoreleasePoolPush();
        c = [other commandBuffer], add(c, p, b, 1), [c commit];
        printf("works\n"), fflush(0);
        objc_autoreleasePoolPop(pool);
    }
}
static void test_shared_event(void) {
    id p = kernel_of(library(KERNELS), "add"), b = buffer(WORDS * 4), event = [device newSharedEvent], listener = object("MTLSharedEventListener");
    static int told, off;
    [event notifyListener:listener atValue:3 block:^(id e, uint64_t v) { off += v < 3, __atomic_fetch_add(&told, 1, __ATOMIC_RELEASE); }];
    id c = [queue commandBuffer];
    [c encodeWaitForEvent:event value:1];
    add(c, p, b, 1);
    [c encodeSignalEvent:event value:3];
    [c commit];
    sleep_ms(50);
    const int early = [c status] == 4 || [event signaledValue] || !wrong_words(b, 1);
    CHECK(!early && ![event waitUntilSignaledValue:3 timeoutMS:10], "the GPU waits for the CPU: %d (0)", early);
    [event setSignaledValue:1];
    CHECK([event waitUntilSignaledValue:3 timeoutMS:5000] && !wrong_words(b, 1), "the CPU waits for the GPU: event %lu (3), %d words wrong", (NSUInteger)[event signaledValue], wrong_words(b, 1));
    CHECK(wait_until(&told, 1, 2000) && !off, "a listener was told %d times (1)", told);

    unsigned port = [event eventPort];
    if (!port) { CHECK(0, "the event has no port for another program"); return; }
    id both = [device newSharedEvent];
    port = [both eventPort];
    int out, pid = spawn("event", &port, 1, &out);
    for (uint64_t i = 1; i < 200; i += 2) {
        void *pool = objc_autoreleasePoolPush();
        c = [queue commandBuffer];
        if (i > 1) [c encodeWaitForEvent:both value:i - 1];
        add(c, p, b, 1);
        [c encodeSignalEvent:both value:i];
        [c commit];
        objc_autoreleasePoolPop(pool);
    }
    const int reached = [both waitUntilSignaledValue:200 timeoutMS:20000], status = pid > 0 ? ended(pid, 20) : -1;
    CHECK(reached && !status && !wrong_words(b, 101), "two programs in turn, 100 times each: event %lu (200), the other ended with %d, %d words wrong", (NSUInteger)[both signaledValue], status, wrong_words(b, 101));
    close(out);

    int killed = 0, right = 0;
    for (int i = 0; i < 20; i++) { /* the event belongs to us, the one who is killed has signals and waits on it */
        id shared = [device newSharedEvent];
        port = [shared eventPort];
        char word[8];
        if ((pid = spawn("waits", &port, 1, &out)) <= 0) break;
        if (read(out, word, 1) == 1) usleep(1000 * (unsigned)i), killed++;
        kill_now(pid), ended(pid, 10), close(out);
        memset([b contents], 0, WORDS * 4);
        c = [queue commandBuffer];
        add(c, p, b, 1), [c encodeSignalEvent:shared value:1];
        [c commit], [c waitUntilCompleted];
        right += [c status] == 4 && !wrong_words(b, 1) && [shared waitUntilSignaledValue:1 timeoutMS:1000];
        [shared release];
    }
    CHECK(killed == 20 && right == 20, "a program killed while it waits and works: %d of 20 got that far, and %d times ours went on rightly", killed, right);
}

/* ---- errors ---- */

static void test_errors(void) { /* part 0 to 2: a fault in the first, middle and last encoder, and after that the same with an endless kernel */
    static const char *const places[] = {"first", "middle", "last"};
    id lib = library(KERNELS "struct far { device uint *p; };\nkernel void fault(constant far &a [[buffer(0)]], uint i [[thread_position_in_grid]]) { a.p[i] = 1; }\n"
        "kernel void endless(device atomic_uint *b [[buffer(0)]], uint i [[thread_position_in_grid]]) { while (atomic_load_explicit(b, memory_order_relaxed) != 77) atomic_fetch_add_explicit(b + 1, 1, memory_order_relaxed); }\n");
    id good = kernel_of(lib, "add"), fault = kernel_of(lib, "fault"), endless = kernel_of(lib, "endless"), spin = buffer(256);
    const int bad_one = part % 3, forever = part / 3;
    const uint64_t nowhere = 0x00000f0000000000ull; /* far from everything that is mapped */
    static int handlers, status_there;
    id b[3], c = [queue commandBuffer];
    [c addCompletedHandler:^(id x) { status_there = (int)[x status], __atomic_fetch_add(&handlers, 1, __ATOMIC_RELEASE); }];
    for (int i = 0; i < 3; i++) {
        b[i] = buffer(WORDS * 4);
        if (i != bad_one) { add(c, good, b[i], 1); continue; }
        id e = [c computeCommandEncoder];
        if (forever) [e setBuffer:spin offset:0 atIndex:0]; else [e setBytes:&nowhere length:8 atIndex:0];
        dispatch(e, forever ? endless : fault, 64);
        [e endEncoding];
    }
    id next = [queue commandBuffer], after = buffer(WORDS * 4);
    add(next, good, after, 1);
    const uint64_t from = now_ns();
    [c commit], [next commit];
    [c waitUntilCompleted], [next waitUntilCompleted];
    const int ms = (int)((now_ns() - from) / 1000000), code = (int)[[c error] code], want = forever ? 2 : 3;
    CHECK([c status] == 5 && code == want && handlers == 1 && status_there == 5, "%s in the %s of three encoders: status %lu (5), code %d (%d), %s; %d handler, after %d ms", forever ? "an endless kernel" : "a fault", places[bad_one], [c status], code, want, why([c error]), handlers, ms);
    int ran = 0;
    for (int i = bad_one + 1; i < 3; i++) ran += wrong_words(b[i], 0) != 0;
    CHECK(!ran, "nothing after it has run: %d encoders did", ran);
    CHECK([next status] == 4 && !wrong_words(after, 1), "the next command buffer is right: status %lu (4), %d words wrong", [next status], wrong_words(after, 1));
    if (part) return;
    /* what can't be had is nil, and no crash */
    id huge = [device newBufferWithLength:[device maxBufferLength] + 1 options:0], zero = [device newBufferWithLength:0 options:0];
    CHECK(!huge && !zero, "a buffer larger than the largest: %d, one of no bytes: %d (0 0)", huge != nil, zero != nil);
    id all[256];
    int n = 0;
    const NSUInteger much = [device maxBufferLength] / 4;
    while (n < 256 && (all[n] = [device newBufferWithLength:much options:32])) n++;
    for (int i = 0; i < n; i++) [all[i] release];
    id again = [device newBufferWithLength:much options:0];
    CHECK(n && n < 256 && again, "all memory, in pieces of %lu MB: %d, then nil; and afterwards there is some again: %d", much >> 20, n, again != nil);
}

/* ---- objects that go early ---- */

static void test_lifetime(void) {
    id p = kernel_of(library(KERNELS), "mix3"), result_ = buffer(WORDS * 4);
    uint32_t seed = 5;
    int off = 0;
    const NSUInteger before = [device currentAllocatedSize];
    for (int round = 0; round < 300; round++) { /* everything is let go right after commit, and something new takes its place */
        void *pool = objc_autoreleasePoolPush();
        id a = [device newBufferWithLength:WORDS * 4 options:0], t = texture(53, 16, 16), q = [device newCommandQueue], c = [q commandBuffer], e = [c blitCommandEncoder];
        const uint32_t k = chance(&seed), fill = k & 255;
        [e fillBuffer:a range:(NSRange){0, WORDS * 4} value:(uint8_t)fill];
        [e copyFromBuffer:a sourceOffset:0 sourceBytesPerRow:64 sourceBytesPerImage:1024 sourceSize:size3(16, 16, 1) toTexture:t destinationSlice:0 destinationLevel:0 destinationOrigin:(MTLOrigin){0, 0, 0}];
        [e copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:(MTLOrigin){0, 0, 0} sourceSize:size3(16, 16, 1) toBuffer:result_ destinationOffset:0 destinationBytesPerRow:64 destinationBytesPerImage:1024];
        [e endEncoding];
        e = [c computeCommandEncoder];
        [e setBuffer:result_ offset:0 atIndex:0], [e setBuffer:a offset:0 atIndex:1], [e setBytes:&k length:4 atIndex:2];
        dispatch(e, p, WORDS);
        [e endEncoding];
        [c commit];
        if (round & 1) [a release], [t release], [q release]; else [q release], [t release], [a release];
        for (int i = 0; i < 4; i++) { id x = [device newBufferWithLength:WORDS * 4 options:0]; memset([x contents], 0xee, WORDS * 4), [x release]; }
        [c waitUntilCompleted];
        off += [c status] != 4 || wrong_words(result_, 0x01010101u * fill * 4 + k);
        objc_autoreleasePoolPop(pool);
    }
    CHECK(!off, "buffer, texture and queue let go right after commit, 300 times: %d wrong", off);
    off = 0;
    for (int round = 0; round < 100; round++) { /* unretained: the program keeps them, and says so */
        void *pool = objc_autoreleasePoolPush();
        id a = [device newBufferWithLength:WORDS * 4 options:0], c = [queue commandBufferWithUnretainedReferences], e = [c blitCommandEncoder];
        [e fillBuffer:a range:(NSRange){0, WORDS * 4} value:3];
        [e endEncoding], [c commit], [c waitUntilCompleted];
        off += [c status] != 4 || wrong_words(a, 0x03030303), [a release];
        objc_autoreleasePoolPop(pool);
    }
    CHECK(!off, "without references: %d of 100 wrong", off);
    sleep_ms(200);
    const NSUInteger now = [device currentAllocatedSize];
    CHECK(now < before + (8 << 20), "memory of the device: %lu KB before, %lu KB after", before >> 10, now >> 10);
    /* a view keeps its texture, a texture its buffer */
    void *pool = objc_autoreleasePoolPush();
    id b = buffer(64 * 16), d = texture_sketch(2, 53, 16, 16, 1, 1, 1, 1), t = [b newTextureWithDescriptor:d offset:0 bytesPerRow:64], v = [t newTextureViewWithPixelFormat:55], back = buffer(64 * 16);
    need(v, "a view of a texture in a buffer", nil);
    for (int i = 0; i < 256; i++) ((uint32_t *)[b contents])[i] = (uint32_t)i * 7;
    [t release], [b release];
    id e = [begin() blitCommandEncoder];
    [e copyFromTexture:v sourceSlice:0 sourceLevel:0 sourceOrigin:(MTLOrigin){0, 0, 0} sourceSize:size3(16, 16, 1) toBuffer:back destinationOffset:0 destinationBytesPerRow:64 destinationBytesPerImage:1024];
    [e endEncoding], [v release];
    if (finish("a view that outlives all below it")) {
        off = 0;
        for (int i = 0; i < 256; i++) off += ((uint32_t *)[back contents])[i] != (uint32_t)i * 7;
        CLAIM("supportsLinearTextureFromSharedBuffer", !off, "a view that outlives its texture, which outlives its buffer: %d texels wrong", off);
    }
    objc_autoreleasePoolPop(pool);
}

const struct test order_tests[] = {
    {"handlers", test_handlers}, {"threads", test_threads, 0, 150}, {"parallel", test_parallel}, {"hazards", test_hazards, 5}, {"queues", test_queues}, {"shared_event", test_shared_event, 0, 120}, {"errors", test_errors, 6}, {"lifetime", test_lifetime}, {NULL},
};
const char *const other_names[] = {"event", "waits", "surface", NULL};
void other_surface(void);
void (*const others[])(void) = {other_event, other_waits, other_surface};
