/* SPDX-License-Identifier: MIT */
/* What metal_test needs from macOS, on Linux over ../../plugin/test/fake. The device is the plug-in's, or with METAL_DRY=FOLDER an object that takes every call, does nothing, says that all went well, and
 * writes each shader source to FOLDER: that way every line of the tests runs once before a phone sees them, though of course nothing is right. */
#include "../metal.h"
#include <errno.h>
#include <spawn.h>
#include <sys/mman.h>

extern void (*(*__objc_msg_forward2)(id, SEL))(void);
extern Class (*_objc_lookup_class)(const char *);
id class_createInstance(Class c, size_t extra);
Class object_getClass(id o);
extern const char *running;

__attribute__((objc_root_class)) @interface Dry { @public id isa; void *bytes; NSUInteger size; int more; _Bool mapped; }
@end
static Dry *dry(void) { return (Dry *)class_createInstance((Class)objc_getClass("Dry"), 0); }
static id any(id self, SEL s, ...) { return self; }
static void (*(*others_)(id, SEL))(void); /* the stand-in says what is called that isn't there */
static void (*forward(id self, SEL s))(void) { return object_getClass(self) == (Class)objc_getClass("Dry") ? (void (*)(void))any : others_(self, s); }
@implementation Dry
+ (id)alloc { return (id)dry(); }
+ (id)array { return (id)dry(); }
+ (id)arrayWithObjects:(const id *)o count:(NSUInteger)n { return (id)dry(); }
+ (id)functionConstantValues { return (id)dry(); }
+ (id)argumentDescriptor { return (id)dry(); }
- (_Bool)respondsToSelector:(SEL)s { return 1; }
- (const char *)UTF8String { return "dry"; }
- (NSUInteger)length { return size; }
- (NSUInteger)encodedLength { return 4096; }
- (NSUInteger)allocatedSize { return 4096; }
- (NSUInteger)count { return 0; }
- (NSUInteger)status { return 4; }
- (NSUInteger)gpuAddress { return (NSUInteger)bytes; }
- (id)error { return nil; }
- (void)waitUntilCompleted { usleep(300); } /* or the tests that go by time would fill the memory */
- (void *)contents { return bytes; }
- (void *)constantDataAtIndex:(NSUInteger)i { static char somewhere[4096]; return somewhere; }
- (id)retain { return __atomic_fetch_add(&more, 1, __ATOMIC_RELAXED), (id)self; }
- (void)release { if (!__atomic_fetch_sub(&more, 1, __ATOMIC_ACQ_REL) && mapped) munmap(bytes, size + 1), bytes = NULL; }
- (MTLSize)maxThreadsPerThreadgroup { return (MTLSize){1024, 1024, 1024}; }
- (MTLSizeAndAlign)heapTextureSizeAndAlignWithDescriptor:(id)d { return (MTLSizeAndAlign){65536, 65536}; }
- (MTLSizeAndAlign)heapBufferSizeAndAlignWithLength:(NSUInteger)n options:(NSUInteger)o { return (MTLSizeAndAlign){n, 256}; }
- (id)newBufferWithLength:(NSUInteger)n options:(NSUInteger)o {
    Dry *const b = dry();
    b->bytes = mmap(NULL, n + 1, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0), b->size = n, b->mapped = 1;
    return (id)b;
}
- (id)newBufferWithLength:(NSUInteger)n options:(NSUInteger)o offset:(NSUInteger)at { return [(id)self newBufferWithLength:n options:o]; }
- (id)newBufferWithBytes:(const void *)from length:(NSUInteger)n options:(NSUInteger)o {
    Dry *const b = (Dry *)[(id)self newBufferWithLength:n options:o];
    return memcpy(b->bytes, from, n), (id)b;
}
- (id)newBufferWithBytesNoCopy:(void *)at length:(NSUInteger)n options:(NSUInteger)o deallocator:(void (^)(void *, NSUInteger))f {
    Dry *const b = dry();
    return b->bytes = at, b->size = n, (id)b;
}
- (void)addCompletedHandler:(void (^)(id))f { f((id)self); }
- (void)addScheduledHandler:(void (^)(id))f { f((id)self); }
- (void)notifyListener:(id)l atValue:(uint64_t)v block:(void (^)(id, uint64_t))f { f((id)self, v); }
- (void)newComputePipelineStateWithFunction:(id)x completionHandler:(void (^)(id, id))f { f((id)self, nil); }
- (id)newLibraryWithSource:(id)source options:(id)o error:(id *)error {
    const char *const s = [source UTF8String];
    char path[1000];
    uint64_t h = 14695981039346656037ull;
    for (const char *p = s; *p; p++) h = (h ^ (uint8_t)*p) * 1099511628211ull;
    snprintf(path, sizeof(path), "%s/%s_%016llx.metal", getenv("METAL_DRY"), running, (unsigned long long)h);
    FILE *const f = fopen(path, "w");
    if (!f) { fprintf(stderr, "OFF %s: %s can't be written\n", running, path); exit(1); }
    fputs(s, f), fclose(f);
    return (id)self;
}
@end
static Class not_found(const char *name) { return strncmp(name, "MTL", 3) ? (Class)0 : (Class)objc_getClass("Dry"); } /* descriptors that the stand-in doesn't have */
__attribute__((constructor)) static void start(void) { _objc_lookup_class = not_found; }

static void names(void);
id MTLCreateSystemDefaultDevice(void) {
    names();
    if (__objc_msg_forward2 != forward) others_ = __objc_msg_forward2, __objc_msg_forward2 = forward;
    if (getenv("METAL_DRY")) return (id)dry();
    return [[(id)objc_getClass("AstroG57Device") alloc] initWithAcceleratorPort:0];
}
id MTLCopyAllDevices(void) { return nil; }
void MTLAddDevice(id d) { (void)d; }
unsigned CGMainDisplayID(void) { return 0; }
int _NSGetExecutablePath(char *to, unsigned *size) {
    const long n = readlink("/proc/self/exe", to, *size - 1);
    return n < 0 ? -1 : (to[n] = 0);
}
int posix_spawnattr_set_registered_ports_np(posix_spawnattr_t *a, const unsigned *ports, unsigned count) { return ENOTSUP; } /* no ports to hand over here */

struct fake_plane { uint32_t width, height, bytes_per_element, row_bytes, offset; };
void *fake_surface_make(uint32_t format, const struct fake_plane *plane, unsigned planes);
@interface NSObject (Values)
- (id)objectForKey:(id)k;
- (unsigned long long)unsignedLongLongValue;
@end

id width_ __asm__("kIOSurfaceWidth"), height_ __asm__("kIOSurfaceHeight"), element_ __asm__("kIOSurfaceBytesPerElement"), format_ __asm__("kIOSurfacePixelFormat"); /* the program sees constants */
static void names(void) { /* before main there are no classes */
    if (width_) return;
    id *const all[] = {&width_, &height_, &element_, &format_};
    for (unsigned i = 0; i < 4; i++) *all[i] = [[(id)objc_getClass("NSString") stringWithUTF8String:(const char *[]){"width", "height", "element", "format"}[i]] retain];
}
void *IOSurfaceCreate(const void *p) {
    id d = (id)(void *)p;
    const unsigned w = (unsigned)[[d objectForKey:kIOSurfaceWidth] unsignedLongLongValue], h = (unsigned)[[d objectForKey:kIOSurfaceHeight] unsignedLongLongValue], e = (unsigned)[[d objectForKey:kIOSurfaceBytesPerElement] unsignedLongLongValue];
    return fake_surface_make((uint32_t)[[d objectForKey:kIOSurfacePixelFormat] unsignedLongLongValue], &(struct fake_plane){w, h, e, 0, 0}, 1);
}
unsigned IOSurfaceCreateMachPort(void *surface) { return 0; }
void *IOSurfaceLookupFromMachPort(unsigned port) { return NULL; }
