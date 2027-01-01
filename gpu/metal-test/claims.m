/* SPDX-License-Identifier: MIT */
/* What the device says of itself, against claims.def and what the other tests have shown in this round. And what it says NO to: it has to be refused with nil, and with a reason where there is a place for it. */
#include "test.h"

static int shown(const char *name) { /* 1 by a check, -1 a check has failed, 0 none has run */
    for (char **p = proof; p && *p; p++) {
        const char *const n = strchr(*p, ' ') + 1;
        if (!strcmp(n, name)) return **p == 'o' ? 1 : -1;
    }
    return 0;
}
static int says(const char *name) { /* -1: it doesn't know the question */
    const SEL s = sel_registerName(name);
    return [device respondsToSelector:s] ? ((_Bool (*)(id, SEL))objc_msgSend)(device, s) : -1;
}
static uint32_t hash = 2166136261u;
static void remember(uint64_t v) { for (int i = 0; i < 8; i++) hash = (hash ^ (v >> 8 * i & 255)) * 16777619; }

enum kind { NEVER_, SHOWN_, ALWAYS_ };
static const struct { const char *name; enum kind kind; } answers[] = {
#define ALWAYS(n) {#n, ALWAYS_},
#define SHOWN(n) {#n, SHOWN_},
#define NEVER(n) {#n, NEVER_},
#define NEED(n, families)
#include "claims.def"
#undef ALWAYS
#undef SHOWN
#undef NEVER
#undef NEED
};
static const struct { const char *name; int families; } needs[] = {
#define ALWAYS(n)
#define SHOWN(n)
#define NEVER(n)
#define NEED(n, families) {n, families},
#include "claims.def"
};

static void test_claims(void) {
    int yes = 0, wrong = 0, not_asked = 0;
    for (unsigned i = 0; i < COUNT(answers); i++) {
        const int is = says(answers[i].name), check = shown(answers[i].name);
        remember((uint64_t)is), yes += is > 0;
        if (is < 0) { CHECK(0, "the device doesn't know the question %s", answers[i].name), wrong++; continue; }
        if (answers[i].kind != SHOWN_) { if (is != (answers[i].kind == ALWAYS_)) CHECK(0, "%s is %d, and never should be", answers[i].name, is), wrong++; continue; }
        if (!proof) not_asked += is;
        else if (is && check <= 0) CHECK(0, "%s is YES, and %s", answers[i].name, check ? "its check has failed" : "no check of it has run"), wrong++;
        else if (!is && check > 0) printf("    could become YES: %s\n", answers[i].name);
    }
    CHECK(!wrong, "%lu answers by name, %d of them YES, %d wrong", COUNT(answers), yes, wrong);
    if (not_asked) printf("    %d of them rest on checks that did not run now: only without names of tests\n", not_asked);

    static const struct { NSInteger family; int bit; } families[] = {{1001, 2}, {1002, 4}, {3001, 1}};
    for (NSInteger f = 1000; f < 5100; f++) {
        const int is = [device supportsFamily:f];
        int bit = 0, missing = 0;
        for (unsigned i = 0; i < COUNT(families); i++) if (families[i].family == f) bit = families[i].bit;
        remember((uint64_t)is);
        if (is && !bit) CHECK(0, "family %ld is YES", f);
        for (unsigned i = 0; bit && proof && i < COUNT(needs); i++) if (needs[i].families & bit && shown(needs[i].name) <= 0) {
            missing++;
            if (is) CHECK(0, "family %ld is YES, and not shown: %s", f, needs[i].name);
            else printf("    missing for family %ld: %s\n", f, needs[i].name);
        }
        if (bit && proof) CHECK(!is || !missing, "family %ld: %d, %d of its parts not shown", f, is, missing);
    }
    CHECK(strstr([[device name] UTF8String], "Mali-G57") != NULL, "its name is %s", [[device name] UTF8String]);
    const MTLSize t = [device maxThreadsPerThreadgroup];
    const NSUInteger numbers[] = {[device argumentBuffersSupport], [device readWriteTextureSupport], t.width, t.height, t.depth, [device maxThreadgroupMemoryLength], [device maxBufferLength], [device recommendedMaxWorkingSetSize]};
    for (unsigned i = 0; i < COUNT(numbers); i++) remember(numbers[i]);
    CHECK(numbers[0] == 1 && numbers[1] <= 1 && t.width == 1024 && t.height == 1024 && t.depth == 1024 && numbers[5] == 32768, "argument buffers of tier %lu (2), read-write textures %lu (at most 1), %lu x %lu x %lu threads (1024 each), %lu bytes for a group (32768)",
          numbers[0] + 1, numbers[1], t.width, t.height, t.depth, numbers[5]);
    CHECK(numbers[6] >= 256 << 20 && numbers[7] >= numbers[6], "the largest buffer %lu MB, memory to work with %lu MB", numbers[6] >> 20, numbers[7] >> 20);
    for (NSUInteger n = 1; n <= 32; n++) {
        const int is = [device supportsTextureSampleCount:n];
        remember((uint64_t)is);
        if (is != (n == 1 || n == 4)) CHECK(0, "%lu samples: %d", n, is);
    }
    /* the largest works, one more doesn't */
    static const struct { NSUInteger type, w, h, d, layers; const char *name; } sizes[] = {{2, 16384, 1, 1, 1, "2D"}, {0, 16384, 1, 1, 1, "1D"}, {7, 2048, 1, 1, 1, "3D"}, {3, 4, 4, 1, 2048, "array"}};
    for (unsigned i = 0; i < COUNT(sizes); i++) {
        const int grows = sizes[i].type == 3;
        id most = [device newTextureWithDescriptor:texture_sketch(sizes[i].type, 10, sizes[i].w, sizes[i].h, sizes[i].d, sizes[i].layers, 1, 1)], more = [device newTextureWithDescriptor:texture_sketch(sizes[i].type, 10, sizes[i].w + !grows, sizes[i].h, sizes[i].d, sizes[i].layers + (NSUInteger)grows, 1, 1)];
        CHECK(most && !more, "%s: the largest %d (1), one more %d (0)", sizes[i].name, most != nil, more != nil);
    }
    printf("    all answers together: %08x\n", hash); /* the same for every program and user: run.sh compares it */
}

/* ---- what is refused ---- */

static id ask(const char *selector, id a, id *error) { /* ... newX:error: */
    const SEL s = sel_registerName(selector);
    if (![device respondsToSelector:s]) { CHECK(0, "%s: a program that calls it ends", selector); return nil; }
    return ((id (*)(id, SEL, id, id *))objc_msgSend)(device, s, a, error);
}
static void refused(const char *what, id got, id error, int has_error) { CHECK(!got && (!has_error || error), "%s: %s%s%s", what, got ? "there is one" : "nil", error ? ", " : "", error ? why(error) : ""); }
static void format(NSUInteger f, const char *name) {
    id d = texture_sketch(2, f, 16, 16, 1, 1, 1, 1);
    [d setUsage:1];
    refused(name, [device newTextureWithDescriptor:d], nil, 0);
}
static void test_refusals(void) { /* each in a process of its own: what Metal ends the program for must not hide the next */
    id error = nil, got = nil;
    switch (part) {
    case 0: format(130, "BC1"); break;
    case 1: format(152, "BC7"); break;
    case 2: format(255, "24 bits of depth with a stencil"); break;
    case 3: format(160, "PVRTC"); break;
    case 4: { id d = texture_sketch(4, 70, 16, 16, 1, 1, 1, 2); refused("2 samples", [device newTextureWithDescriptor:d], nil, 0); break; }
    case 5: { id d = texture_sketch(4, 70, 16, 16, 1, 1, 1, 8); refused("8 samples", [device newTextureWithDescriptor:d], nil, 0); break; }
    case 6: { id d = object("MTLHeapDescriptor"); [d setSize:1 << 20], [d setType:2], [d setStorageMode:2]; refused("a sparse heap", [device newHeapWithDescriptor:d], nil, 0); break; }
    case 7: got = ask("newBinaryArchiveWithDescriptor:error:", object("MTLBinaryArchiveDescriptor"), &error), refused("a binary archive", got, error, 1); break;
    case 8: got = ask("newCounterSampleBufferWithDescriptor:error:", object("MTLCounterSampleBufferDescriptor"), &error), refused("a buffer for counters", got, error, 1); break;
    case 9: got = ask("newMTL4CommandQueueWithDescriptor:error:", nil, &error), refused("a queue of Metal 4", got, error, 1); break;
    case 10: {
        const SEL s = sel_registerName("newIndirectCommandBufferWithDescriptor:maxCommandCount:options:");
        got = ((id (*)(id, SEL, id, NSUInteger, NSUInteger))objc_msgSend)(device, s, object("MTLIndirectCommandBufferDescriptor"), 16, 0), refused("commands that the GPU writes", got, nil, 0);
        break;
    }
    case 11: {
        const SEL s = sel_registerName("newAccelerationStructureWithSize:");
        got = ((id (*)(id, SEL, NSUInteger))objc_msgSend)(device, s, 4096), refused("a structure for rays", got, nil, 0);
        break;
    }
    case 12: CHECK(![device supportsTessellation], "tessellation: NO"); break; /* Metal itself ends a program that asks for it all the same */
    case 13: { /* a fault of the program's that has to fail its command buffer, not the program */
        id c = [queue commandBuffer], e = ((id (*)(id, SEL))objc_msgSend)(c, sel_registerName("accelerationStructureCommandEncoder"));
        if (e) [e endEncoding];
        [c commit], [c waitUntilCompleted];
        CHECK([c status] == 5 && [c error], "an encoder for rays: status %lu (5), %s", [c status], why([c error]));
        break;
    }
    case 14: {
        id pass = object("MTLRenderPassDescriptor"), c = [queue commandBuffer], e;
        target(pass, 0, texture_with(3, 70, 16, 16, 1, 4, 1, 1, nil), 2, 1, 0, 0, 0, 1), [pass setRenderTargetArrayLength:4];
        e = [c renderCommandEncoderWithDescriptor:pass];
        if (e) [e endEncoding];
        [c commit], [c waitUntilCompleted];
        CHECK([c status] == 5 && [c error], "a pass over 4 layers at once: status %lu (5), %s", [c status], why([c error]));
        break;
    }
    }
}

const struct test claim_tests[] = {{"claims", test_claims}, {"refusals", test_refusals, 15}, {NULL}};
