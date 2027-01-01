/* SPDX-License-Identifier: MIT */
/* The bundle of `build.sh fake` on the real Metal, in Recovery under QEMU (device_bundle.sh): loads it as Metal does, compares every answer of the device with our
 * table, asks for what is refused, and sends empty command buffers. The bundle lies in argv[1]; its Info.plist is a section of this program */
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wcast-function-type-mismatch"
#include "check.h"
#include "g57_calls.h"
#include "g57_claims.h"
#include "metal_spi.h"
#include "program.h"

@interface NSBundle : NSObject
+ (id)bundleWithPath:(NSString *)path;
- (BOOL)loadAndReturnError:(NSError **)e;
- (Class)principalClass;
- (NSString *)bundleIdentifier;
@end
@interface NSObject (Bundle)
- (id)initWithAcceleratorPort:(uint32_t)port;
- (NSString *)label;
- (void)setLabel:(NSString *)l;
- (BOOL)supportsFamily:(NSInteger)f;
- (MTLSize)maxThreadsPerThreadgroup;
@end
const char *object_getClassName(id o);
Class object_getClass(id o), class_getSuperclass(Class c), objc_getClass(const char *name);
const char *class_getName(Class c);
SEL sel_registerName(const char *name);
BOOL class_conformsToProtocol(Class c, Protocol *p);
void *class_getInstanceMethod(Class c, SEL s);
Protocol *objc_getProtocol(const char *name);
struct objc_method_description { SEL name; char *types; } protocol_getMethodDescription(Protocol *p, SEL s, BOOL required, BOOL instance);
void *objc_autoreleasePoolPush(void);
void objc_autoreleasePoolPop(void *pool);
id objc_storeWeak(id *at, id o), objc_loadWeak(id *at);
id objc_msgSend(id o, SEL s, ...);
struct mach_header_64 { uint32_t magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved; };
extern const struct mach_header_64 _mh_execute_header;
uint8_t *getsectiondata(const struct mach_header_64 *of, const char *segment, const char *section, unsigned long *size);

static const char *class_of(id o) { return object_getClassName(o); }
static uint64_t number(id o, const char *name) { return ((uint64_t (*)(id, SEL))objc_msgSend)(o, sel_registerName(name)); }
static uint32_t number32(id o, const char *name) { return ((uint32_t (*)(id, SEL))objc_msgSend)(o, sel_registerName(name)); }
static BOOL yes(id o, const char *name) { return ((BOOL (*)(id, SEL))objc_msgSend)(o, sel_registerName(name)); }

/* A name that Metal has nowhere would be a question that nobody asks */
static bool metal_knows(const char *name) {
    const SEL s = sel_registerName(name);
    if (class_getInstanceMethod(objc_getClass("_MTLDevice"), s)) return true;
    static const char *const protocols[] = {"MTLDevice", "MTLDeviceSPI"};
    for (int i = 0; i < 4; i++) if (protocol_getMethodDescription(objc_getProtocol(protocols[i & 1]), s, i < 2, YES).name) return true;
    return false;
}

static void flags(id d) {
    static const struct { const char *name; bool is; } all[] = {
#pragma push_macro("YES")
#pragma push_macro("NO")
#undef YES
#undef NO
#define FACT(name) {#name, true},
#define YES(name, test) {#name, true},
#define LATER(name, test) {#name, false},
#define NO(name) {#name, false},
#include "g57_flags.def"
#undef FACT
#undef LATER
#pragma pop_macro("YES")
#pragma pop_macro("NO")
    };
    unsigned true_ones = 0;
    for (unsigned i = 0; i < sizeof(all) / sizeof(*all); i++) {
        CHECK(yes(d, all[i].name) == all[i].is, "%s", all[i].name);
        CHECK(metal_knows(all[i].name), "Metal has no %s", all[i].name);
        true_ones += yes(d, all[i].name);
    }
    printf("BUNDLE %zu answers by name, %u yes\n", sizeof(all) / sizeof(*all), true_ones);
}

static void limits(id d) {
    const struct g57_info info = {.largest_memory = number(d, "maxBufferLength")};
    const struct g57_limits l = g57_limits(&info);
#define SAME(name, field) CHECK(number32(d, name) == l.field, "%s: %u, not %u", name, number32(d, name), l.field)
    SAME("maxColorAttachments", targets); SAME("maxVertexAttributes", vertex_attributes); SAME("maxVertexBuffers", vertex_buffers); SAME("maxVertexTextures", vertex_textures);
    SAME("maxVertexSamplers", vertex_samplers); SAME("maxFragmentBuffers", fragment_buffers); SAME("maxFragmentTextures", fragment_textures);
    SAME("maxFragmentSamplers", fragment_samplers); SAME("maxComputeBuffers", compute_buffers); SAME("maxComputeTextures", compute_textures); SAME("maxComputeSamplers", compute_samplers);
    SAME("maxComputeThreadgroupMemory", group_memory); SAME("maxTotalComputeThreadsPerThreadgroup", group_threads); SAME("maxTextureWidth2D", width_2d);
    SAME("maxTextureHeight2D", height_2d); SAME("maxTextureDepth3D", depth_3d); SAME("maxTextureLayers", layers); SAME("maxTextureDimensionCube", cube);
    SAME("linearTextureAlignmentBytes", linear_align); SAME("iosurfaceTextureAlignmentBytes", surface_align); SAME("maxTileBuffers", tile_buffers);
    const MTLSize g = [d maxThreadsPerThreadgroup];
    CHECK(g.width == 1024 && g.height == 1024 && g.depth == 1024, "%lu %lu %lu", g.width, g.height, g.depth);
    for (long f = 1000; f < 6000; f++) CHECK([d supportsFamily:f] == g57_family(f), "family %ld", f);
    CHECK(number(d, "featureProfile") == 10001);
    CHECK(number(d, "maxBufferLength") > 0 && number(d, "recommendedMaxWorkingSetSize") >= number(d, "maxBufferLength"));
}

static void refusals(id d) {
    static const char *const with_error[] = {"newCounterSampleBufferWithDescriptor:error:", "newBinaryArchiveWithDescriptor:error:", "newLogStateWithDescriptor:error:", "newDynamicLibrary:error:",
        "newDynamicLibraryWithURL:error:", "newRenderPipelineStateWithMeshDescriptor:error:", "newCommandAllocatorWithDescriptor:error:", "newCompilerWithDescriptor:error:",
        "newMTL4CommandQueueWithDescriptor:error:", "newTensorWithDescriptor:error:", "newArgumentTableWithDescriptor:error:", "newTextureViewPoolWithDescriptor:error:"};
    for (unsigned i = 0; i < sizeof(with_error) / sizeof(*with_error); i++) {
        NSError *e = nil;
        const id o = ((id (*)(id, SEL, id, NSError **))objc_msgSend)(d, sel_registerName(with_error[i]), nil, &e);
        CHECK(!o && e && [[e localizedDescription] length], "%s: %p, error %p", with_error[i], (void *)o, (void *)e);
        ((id (*)(id, SEL, id, NSError **))objc_msgSend)(d, sel_registerName(with_error[i]), nil, NULL);
    }
    CHECK(!((id (*)(id, SEL, NSUInteger))objc_msgSend)(d, sel_registerName("newAccelerationStructureWithSize:"), 4096));
    CHECK(!number(d, "counterSets"));
    /* A command buffer that wanted it fails, and says why; its handler runs */
    __block unsigned called = 0;
    const id q = [d newCommandQueue], b = [q commandBuffer];
    [b addCompletedHandler:^(id c) { called++; }];
    CHECK(!((id (*)(id, SEL))objc_msgSend)(b, sel_registerName("accelerationStructureCommandEncoder")));
    [b commit], [b waitUntilCompleted];
    CHECK([b status] == 5 && [b error], "status %lu", [b status]);
    if ([b error]) printf("BUNDLE refused: %s\n", [[[b error] localizedDescription] UTF8String]);
    CHECK(called == 1, "%u", called);
    [q release];
}

/* Objects of ours on Metal's own base classes, with its own descriptors. Nothing is left of them afterwards. Only if resources/ is in the bundle */
static void set(id o, const char *name, uint64_t v) { ((void (*)(id, SEL, uint64_t))objc_msgSend)(o, sel_registerName(name), v); }
static void objects(id d) {
    if (!class_getInstanceMethod(object_getClass(d), sel_registerName("newBufferWithLength:options:"))) return;
    id weak[6] = {nil};
    void *const pool = objc_autoreleasePoolPush();
    const id b = [d newBufferWithLength:5000 options:0];
    CHECK(b && [b contents] && number(b, "length") == 5000 && [b gpuAddress], "length %lu", (unsigned long)(b ? number(b, "length") : 0));
    if (b) memset([b contents], 7, 5000), [b setLabel:@"seven"], CHECK([[b label] length] == 5);
    const id td = [[objc_getClass("MTLTextureDescriptor") alloc] init];
    set(td, "setPixelFormat:", 70), set(td, "setWidth:", 100), set(td, "setHeight:", 50), set(td, "setUsage:", 1);
    const id t = [d newTextureWithDescriptor:td], view = t ? [t newTextureViewWithPixelFormat:70] : nil;
    CHECK(t && number(t, "width") == 100 && number(t, "height") == 50 && number(t, "pixelFormat") == 70);
    CHECK(view && number(view, "width") == 100);
    const id sd = [[objc_getClass("MTLSamplerDescriptor") alloc] init], s = [d newSamplerStateWithDescriptor:sd];
    CHECK(s != nil);
    const id hd = [[objc_getClass("MTLHeapDescriptor") alloc] init];
    set(hd, "setSize:", 1 << 20);
    const id h = [d newHeapWithDescriptor:hd], inside = h ? ((id (*)(id, SEL, NSUInteger, NSUInteger))objc_msgSend)(h, sel_registerName("newBufferWithLength:options:"), 256, number(h, "resourceOptions")) : nil;
    CHECK(h && inside && number(h, "size") >= 1 << 20);
    const id made[] = {b, t, view, s, h, inside};
    for (int i = 0; i < 6; i++) objc_storeWeak(&weak[i], made[i]), [made[i] release];
    [td release], [sd release], [hd release];
    objc_autoreleasePoolPop(pool);
    usleep(100000);
    for (int i = 0; i < 6; i++) CHECK(!objc_loadWeak(&weak[i]), "object %d is still there", i);
    printf("BUNDLE buffer, texture, view, sampler, heap\n");
}

enum { MANY = 10000 };
static atomic_uint scheduled[MANY], completed[MANY];
static void empty_buffers(id d) {
    const id q = [d newCommandQueue];
    CHECK(q != nil);
    id last = nil;
    struct timespec from, to;
    clock_gettime(CLOCK_MONOTONIC, &from);
    for (unsigned i = 0; i < MANY; i++) {
        void *const pool = objc_autoreleasePoolPush();
        const id b = [q commandBuffer];
        CHECK(b != nil);
        [b addScheduledHandler:^(id c) { atomic_fetch_add(&scheduled[i], 1); }];
        [b addCompletedHandler:^(id c) {
            CHECK([c status] == 4, "%u: status %lu", i, [c status]);
            CHECK(atomic_load(&scheduled[i]) == 1, "%u completed after %u times scheduled", i, atomic_load(&scheduled[i]));
            atomic_fetch_add(&completed[i], 1);
        }];
        [b commit];
        if (i % 100 == 0) [b waitUntilCompleted];
        if (i == MANY - 1) last = [b retain];
        objc_autoreleasePoolPop(pool);
    }
    [last waitUntilCompleted], [last release];
    clock_gettime(CLOCK_MONOTONIC, &to);
    usleep(200000); /* one that comes a second time may come late */
    unsigned once = 0;
    for (unsigned i = 0; i < MANY; i++) once += atomic_load(&scheduled[i]) == 1 && atomic_load(&completed[i]) == 1;
    CHECK(once == MANY, "%u of %u", once, MANY);
    printf("BUNDLE %u of %u empty command buffers with each handler once, %ld ms\n", once, MANY, (to.tv_sec - from.tv_sec) * 1000 + (to.tv_nsec - from.tv_nsec) / 1000000);
    [q release];
}

static void write_plist(const char *bundle) {
    char path[1024];
    unsigned long n = 0;
    const uint8_t *const text = getsectiondata(&_mh_execute_header, "__TEXT", "__plist", &n);
    snprintf(path, sizeof(path), "%s/Contents/Info.plist", bundle);
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(text && fd >= 0 && write(fd, text, n) == (ssize_t)n, "no Info.plist at %s", path);
    if (fd >= 0) close(fd);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IOLBF, 0);
    void *const pool = objc_autoreleasePoolPush();
    write_plist(argv[1]);
    NSError *e = nil;
    NSBundle *const bundle = [NSBundle bundleWithPath:[NSString stringWithUTF8String:argv[1]]];
    struct timespec from, to;
    clock_gettime(CLOCK_MONOTONIC, &from);
    const BOOL loaded = [bundle loadAndReturnError:&e];
    clock_gettime(CLOCK_MONOTONIC, &to);
    printf("BUNDLE %s: loaded in %ld us\n", _mh_execute_header.cpusubtype & 0xff ? "arm64e" : "arm64", (to.tv_sec - from.tv_sec) * 1000000 + (to.tv_nsec - from.tv_nsec) / 1000);
    CHECK(loaded, "%s", [[e localizedDescription] UTF8String]);
    const Class c = loaded ? [bundle principalClass] : Nil;
    CHECK(c && !strcmp(class_getName(c), "AstroG57Device"), "the class is %s", c ? class_getName(c) : "missing");
    if (!c) return check_end("BUNDLE end");
    /* What Metal asks of a class and its device before it takes them */
    bool below = false;
    for (Class s = c; s; s = class_getSuperclass(s)) below |= s == objc_getClass("_MTLDevice");
    CHECK(below);
    id weak = nil;
    for (int i = 0; i < 3; i++) {
        void *const inner = objc_autoreleasePoolPush();
        const id d = [[c alloc] initWithAcceleratorPort:0];
        CHECK(d != nil);
        if (!d) return check_end("BUNDLE end");
        objc_storeWeak(&weak, d);
        if (!i) {
            printf("BUNDLE device %s \"%s\"\n", class_of(d), [[d name] UTF8String]);
            static const char *const protocols[] = {"MTLDevice", "MTLDeviceSPI"};
            for (int p = 0; p < 2; p++) CHECK(objc_getProtocol(protocols[p]) && class_conformsToProtocol(c, objc_getProtocol(protocols[p])), "%s", protocols[p]);
            /* Metal's own door for a device. It ends the program if something is missing, asks for our limits, and keeps the device */
            NSArray *(*const all)(void) = dlsym(RTLD_DEFAULT, "MTLCopyAllDevices");
            void (*const add)(id) = dlsym(RTLD_DEFAULT, "MTLAddDevice");
            CHECK(all && add);
            [all() release], add(d);
            NSArray *const now = all();
            bool there = false;
            for (NSUInteger n = 0; n < [now count]; n++) there |= [now objectAtIndex:n] == d;
            CHECK(there, "%lu devices, and not ours", [now count]);
            [now release];
            flags(d), limits(d), refusals(d), objects(d), empty_buffers(d);
        }
        [d release];
        objc_autoreleasePoolPop(inner);
        if (!i) continue;
        for (int t = 0; t < 100 && objc_loadWeak(&weak); t++) usleep(10000);
        CHECK(!objc_loadWeak(&weak), "the device is still there");
    }
    objc_autoreleasePoolPop(pool);
    return check_end("BUNDLE end");
}
