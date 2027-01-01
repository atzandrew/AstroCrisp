/* SPDX-License-Identifier: MIT */
/* What Metal's base classes do by themselves, seen from a driver of a few lines below them: the same program on the stand-in in fake/ and on macOS's own classes
 * (bases.sh), so that a test here means something there. It judges little: it says what it sees, a line for each thing, and bases.sh compares the lines. */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "dispatch.h"
#include "program.h"

Class object_getClass(id o), objc_getClass(const char *name);
SEL sel_registerName(const char *name);
void (*class_getMethodImplementation(Class c, SEL s))(void);
void *class_getInstanceMethod(Class c, SEL s);
void *objc_autoreleasePoolPush(void);
void objc_autoreleasePoolPop(void *pool);
@interface NSObject (Bases)
- (id)copy;
- (NSUInteger)retainCount;
- (BOOL)isEqual:(id)o;
- (void)setLabel:(NSString *)l;
- (NSString *)label;
- (void)_addRetainedObject:(id)o;
- (id)initWithCommandBuffer:(id)b renderPassDescriptor:(id)d;
- (void)commandBufferDidComplete:(id)b startTime:(uint64_t)from completionTime:(uint64_t)to error:(NSError *)e;
@end
@interface NSError (Bases)
+ (id)errorWithDomain:(NSString *)d code:(NSInteger)c userInfo:(id)i;
- (NSInteger)code;
@end

/* One write for each line: threads say something at the same time, and what is asked for a line may say something itself */
__attribute__((format(printf, 1, 2))) static void seen(const char *format, ...) {
    char line[400];
    va_list a;
    va_start(a, format);
    const int n = vsnprintf(line, sizeof(line) - 1, format, a);
    va_end(a);
    line[n < (int)sizeof(line) - 2 ? n : (int)sizeof(line) - 2] = '\n';
    write(1, line, (size_t)(n < (int)sizeof(line) - 2 ? n : (int)sizeof(line) - 2) + 1);
}
#define SEEN(...) seen("SEEN " __VA_ARGS__)

/* ---- a driver ---- */

static pthread_t program;
static __thread const char *where;
static const char *thread(void) { return pthread_equal(pthread_self(), program) ? "the program's thread" : where ? where : "another thread"; }
static const char *now = "";    /* the case */
static bool hold, quiet;        /* nothing completes until it is false */
static NSError *fails[2];       /* of scheduling, of completing */
static uint64_t times[4] = {13000000, 26000000, 39000000, 52000000};
@interface SmallBuffer : _MTLCommandBuffer
@end
@implementation SmallBuffer
- (id)device { /* neither base class has one */
    SEEN("%s: a command buffer is asked for its device", now);
    return [[self commandQueue] device];
}
- (void)dealloc {
    if (!quiet) SEEN("%s: the command buffer goes, on %s", now, thread());
    [super dealloc];
}
@end
@interface SmallEncoder : _MTLCommandEncoder
@end
@implementation SmallEncoder
- (void)dealloc {
    if (!quiet) SEEN("%s: the encoder goes", now);
    [super dealloc];
}
@end
@interface SmallQueue : _MTLCommandQueue {
    id owner;
}
@end
static dispatch_queue_t gpu;
@implementation SmallQueue
- (id)initWithDevice:(id)d descriptor:(id)e { return (self = [super initWithDevice:d descriptor:e]) ? owner = d, self : nil; }
- (id)device { return owner; }
- (id)commandBuffer { return [[[SmallBuffer alloc] initWithQueue:self retainedReferences:YES] autorelease]; }
- (id)commandBufferWithUnretainedReferences { return [[[SmallBuffer alloc] initWithQueue:self retainedReferences:NO] autorelease]; }
- (void)submitCommandBuffers:(id *)b count:(NSUInteger)n {
    if (!quiet) SEEN("%s: %lu submitted on %s, the first has status %lu", now, n, thread(), [b[0] status]);
    for (NSUInteger i = 0; i < n; i++) {
        _MTLCommandBuffer *const x = [b[i] retain];
        [self retain];
        dispatch_async(gpu, ^{
            where = "the driver's thread";
            [x didScheduleWithStartTime:times[0] endTime:times[1] error:fails[0]];
            while (__atomic_load_n(&hold, __ATOMIC_ACQUIRE)) usleep(1000);
            [self commandBufferDidComplete:x startTime:times[2] completionTime:times[3] error:fails[1]];
            where = NULL;
            [x release], [self release];
        });
    }
}
@end
@interface SmallDevice : _MTLDevice
@end
@implementation SmallDevice
- (id)newCommandQueueWithDescriptor:(id)d {
    SEEN("a queue by a descriptor for %lu", (NSUInteger)[d maxCommandBufferCount]);
    return [[SmallQueue alloc] initWithDevice:self descriptor:d];
}
- (BOOL)supportsSampleCount:(NSUInteger)n { return n == 1 || n == 4 || n == 7; } /* 7: no real device says so, so the base class has asked */
@end

static void settle(void) { dispatch_sync(gpu, ^{}), usleep(50000); }
static SmallDevice *device;

/* ---- cases ---- */

static void one(id q) {
    now = "one";
    void *const pool = objc_autoreleasePoolPush();
    id b = [q commandBuffer];
    SEEN("one: status %lu, retains %d, label %s, error %d", [b status], [b retainedReferences], [b label] ? [[b label] UTF8String] : "none", [b error] != nil);
    SEEN("one: its queue is the queue %d", [b commandQueue] == q);
    for (int i = 0; i < 2; i++) [b addScheduledHandler:^(id x) { usleep(30000), SEEN("one: scheduled handler %d, status %lu, on %s", i, [x status], thread()); }];
    for (int i = 0; i < 2; i++) [b addCompletedHandler:^(id x) { usleep(30000), SEEN("one: completed handler %d, status %lu, on %s", i, [x status], thread()); }];
    [b enqueue], SEEN("one: enqueued, status %lu", [b status]);
    hold = true;
    [b commit], usleep(15000), SEEN("one: committed, status 2 or later %d", [b status] >= 2);
    [b waitUntilScheduled], SEEN("one: waitUntilScheduled is back, status %lu", [b status]);
    __atomic_store_n(&hold, false, __ATOMIC_RELEASE);
    [b waitUntilCompleted], SEEN("one: waitUntilCompleted is back, status %lu", [b status]);
    settle();
    SEEN("one: times %.3f %.3f %.3f %.3f", [b kernelStartTime], [b kernelEndTime], [b GPUStartTime], [b GPUEndTime]);
    objc_autoreleasePoolPop(pool);
    settle();
}
static void orders(id q) {
    now = "order";
    void *const pool = objc_autoreleasePoolPush();
    id b[6];
    for (int i = 0; i < 6; i++) b[i] = [q commandBuffer];
    for (int i = 0; i < 6; i++) [b[i] enqueue];
    for (int i = 0; i < 6; i++) [b[i] addCompletedHandler:^(id x) { SEEN("order: %d completes", i); }];
    for (int i = 5; i; i--) [b[i] commit];
    settle(), SEEN("order: the last has status %lu", [b[5] status]);
    [b[0] commit], [b[5] waitUntilCompleted], settle();
    quiet = true, objc_autoreleasePoolPop(pool), quiet = false;
}
static void gone_early(id q) { /* the program lets go at once */
    now = "let go";
    hold = true;
    void *const pool = objc_autoreleasePoolPush();
    id b = [q commandBuffer], kept = [[NSObject alloc] init];
    [b _addRetainedObject:kept], SEEN("let go: an object it keeps has %lu references", [kept retainCount]);
    [b addCompletedHandler:^(id x) { SEEN("let go: in a completed handler the object has %lu references", [kept retainCount]); }];
    [b commit];
    objc_autoreleasePoolPop(pool);
    usleep(50000), __atomic_store_n(&hold, false, __ATOMIC_RELEASE), settle();
    SEEN("let go: at the end %lu", [kept retainCount]), [kept release];
}
static void errors(id q) {
    static const char *const names[] = {"scheduling fails", "completing fails", "both fail"};
    for (int i = 1; i < 4; i++) {
        now = names[i - 1];
        void *const pool = objc_autoreleasePoolPush();
        fails[0] = i & 1 ? [NSError errorWithDomain:@"a" code:11 userInfo:nil] : nil, fails[1] = i & 2 ? [NSError errorWithDomain:@"b" code:22 userInfo:nil] : nil;
        id b = [q commandBuffer];
        [b addScheduledHandler:^(id x) { SEEN("%s: scheduled handler, status %lu, error %ld", now, [x status], [[x error] code]); }];
        [b addCompletedHandler:^(id x) { SEEN("%s: completed handler, status %lu, error %ld", now, [x status], [[x error] code]); }];
        [b commit], [b waitUntilCompleted], settle();
        SEEN("%s: status %lu, error %ld", now, [b status], [[b error] code]);
        fails[0] = fails[1] = nil;
        quiet = true, objc_autoreleasePoolPop(pool), quiet = false;
    }
}
static atomic_bool got;
static void *wants(void *q) {
    void *const pool = objc_autoreleasePoolPush();
    [(id)q commandBuffer], atomic_store(&got, true);
    objc_autoreleasePoolPop(pool);
    return NULL;
}
/* When does a queue with one place have it again? */
static void places(void) {
    now = "places", quiet = true;
    for (int i = 0; i < 4; i++) {
        static const char *const names[] = {"not committed", "committed", "in its completed handler", "completed, not let go"};
        void *const pool = objc_autoreleasePoolPush();
        id q = [[device newCommandQueueWithMaxCommandBufferCount:1] autorelease], b = [q commandBuffer];
        pthread_t t;
        atomic_store(&got, false), hold = true;
        __block atomic_bool inside = false, leave = false;
        [b addCompletedHandler:^(id x) { atomic_store(&inside, true); while (i == 2 && !atomic_load(&leave)) usleep(1000); }];
        if (i) [b commit];
        if (i > 1) __atomic_store_n(&hold, false, __ATOMIC_RELEASE);
        while (i > 1 && !atomic_load(&inside)) usleep(1000);
        if (i == 3) [b waitUntilCompleted];
        pthread_create(&t, NULL, wants, q), usleep(200000);
        SEEN("places: another command buffer while one is %s: %d", names[i], atomic_load(&got));
        __atomic_store_n(&hold, false, __ATOMIC_RELEASE), atomic_store(&leave, true);
        if (!i) [b commit];
        pthread_join(t, NULL), [b waitUntilCompleted], settle();
        objc_autoreleasePoolPop(pool);
    }
    settle(), quiet = false;
}
static void encoders(id q) {
    now = "encoder";
    void *const pool = objc_autoreleasePoolPush();
    id b = [q commandBuffer];
    const NSUInteger before = [b retainCount];
    SmallEncoder *const e = [[SmallEncoder alloc] initWithCommandBuffer:b];
    SEEN("encoder: keeps the command buffer %d, its command buffer %d, its device %d, label %d", [b retainCount] > before, [e commandBuffer] == b, [e device] == device, [e label] != nil);
    [e setLabel:@"name"], SEEN("encoder: label %s", [[e label] UTF8String]);
    [e endEncoding], [e release];
    [b commit], [b waitUntilCompleted], settle();
    quiet = true, objc_autoreleasePoolPop(pool), quiet = false;
}
static void events(void) {
    now = "event";
    void *const pool = objc_autoreleasePoolPush();
    id e = [device newSharedEvent], l = [[objc_getClass("MTLSharedEventListener") new] autorelease];
    SEEN("event: there %d, value %lu, label %d", e != nil, (NSUInteger)[(_MTLSharedEvent *)e signaledValue], [e label] != nil);
    [e notifyListener:l atValue:3 block:^(id x, uint64_t v) { SEEN("event: told for 3: %lu, the same event %d, on %s", (NSUInteger)v, x == e, thread()); }];
    [e notifyListener:l atValue:9 block:^(id x, uint64_t v) { SEEN("event: told for 9: %lu", (NSUInteger)v); }];
    SEEN("event: waits for 3: %d", [e waitUntilSignaledValue:3 timeoutMS:20]);
    [e setSignaledValue:5], usleep(100000);
    SEEN("event: waits for 3: %d, value %lu", [e waitUntilSignaledValue:3 timeoutMS:20], (NSUInteger)[(_MTLSharedEvent *)e signaledValue]);
    [e notifyListener:l atValue:4 block:^(id x, uint64_t v) { SEEN("event: told for 4, which was there: %lu", (NSUInteger)v); }], usleep(100000);
    [e setSignaledValue:2], usleep(20000), SEEN("event: set to less: %lu", (NSUInteger)[(_MTLSharedEvent *)e signaledValue]);
    id h = [e newSharedEventHandle];
    SEEN("event: a handle %d", h != nil), [h release];
    [e setSignaledValue:10], usleep(100000);
    [e release];
    objc_autoreleasePoolPop(pool);
}

/* ---- arguments and small states ---- */

/* A layout behind a pointer, in a struct in an array: 3 of them, from argument 2 on, each of 4 arguments with the pointer in the second */
@interface SmallType : NSObject {
@public
    NSUInteger dataType, elementType, argumentIndex, arrayLength, argumentIndexStride;
    NSArray *members;
    id type;
}
@end
@implementation SmallType
- (void)dealloc { [members release], [type release], [super dealloc]; }
- (NSUInteger)dataType { return dataType; }
- (NSUInteger)elementType { return elementType; }
- (NSUInteger)argumentIndex { return argumentIndex; }
- (NSUInteger)arrayLength { return arrayLength; }
- (NSUInteger)argumentIndexStride { return argumentIndexStride; }
- (NSArray *)members { return members; }
- (id)structType { return type; }
- (id)arrayType { return type; }
- (id)pointerType { return type; }
- (id)elementStructType { return type; }
- (BOOL)elementIsArgumentBuffer { return YES; }
- (NSUInteger)indirectArgumentIndex { return argumentIndex; } /* these three are what Apple's class goes by */
- (id)dataTypeDescription { return type; }
- (id)elementTypeDescription { return type; }
@end
@interface NSObject (TestArguments)
- (void)setStructType:(id)t withDevice:(id)d;
- (id)bufferLayoutForResourceAtIndex:(NSUInteger)i;
- (id)initWithLayout:(id)l device:(id)d;
- (id)newArgumentEncoderForBufferAtIndex:(NSUInteger)i;
- (void)setArgumentBuffer:(id)b startOffset:(NSUInteger)o arrayElement:(NSUInteger)e;
- (id)initWithDevice:(id)d samplerDescriptor:(id)e;
- (id)newResidencySetWithDescriptor:(id)d error:(NSError **)e;
- (void)setDeallocator:(void (^)(void *, NSUInteger))d;
- (void (^)(void *, NSUInteger))deallocator;
- (id)copy;
@end
static NSUInteger bound_at;
@interface _MTLIndirectArgumentBufferLayout : NSObject
@end
@interface SmallLayout : _MTLIndirectArgumentBufferLayout
@end
@implementation SmallLayout
@end
@interface _MTLIndirectArgumentEncoder : _MTLObjectWithLabel
@end
@interface SmallArguments : _MTLIndirectArgumentEncoder
@end
@implementation SmallArguments
- (NSUInteger)encodedLength { return 48; }
- (void)setArgumentBuffer:(id)b offset:(NSUInteger)o { bound_at = o; }
@end
@interface ArgumentDevice : SmallDevice
@end
@implementation ArgumentDevice
- (id)newIndirectArgumentBufferLayoutWithStructType:(id)t { return [SmallLayout new]; }
- (id)newArgumentEncoderWithLayout:(id)l { return [[SmallArguments alloc] initWithLayout:l device:self]; }
@end
static SmallType *type_of(NSUInteger data, SmallType *inner) { SmallType *t = [SmallType new]; return t->dataType = data, t->type = inner, t; }
/* The encoders of a parallel one are ordinary ones, made while it is open */
static void parallel(id q) {
    now = "parallel";
    void *const pool = objc_autoreleasePoolPush();
    id b = [q commandBuffer], p = [[objc_getClass("_MTLParallelRenderCommandEncoder") alloc] initWithCommandBuffer:b renderPassDescriptor:[[objc_getClass("MTLRenderPassDescriptor") new] autorelease]];
    SEEN("parallel: its command buffer %d, its device %d", [p commandBuffer] == b, [p device] == device);
    [p endEncoding], [p release], [b commit], [b waitUntilCompleted], settle();
    SEEN("parallel: status %lu", [b status]);
    quiet = true, objc_autoreleasePoolPop(pool), quiet = false;
}
static void arguments(void) {
    void *const pool = objc_autoreleasePoolPush();
    SEEN("arguments");
    SmallType *const far = [SmallType new];
    SEEN("arguments: a type");
    SmallType *const inner_type = type_of(0, far), *const pointer = type_of(60, inner_type);
    SEEN("arguments: types of types");
    SmallType *const in = [SmallType new], *const array = type_of(0, in), *const member = type_of(2, array), *const top = [SmallType new];
    pointer->argumentIndex = 1;
    SmallType *const number = [SmallType new];
    number->dataType = 3, number->argumentIndex = 3; /* a float, the last of the 4 */
    id one = [NSArray arrayWithObjects:(const id[]){pointer, number} count:2];
    SEEN("arguments: a list of %lu", [one count]);
    in->members = [one retain], [pointer release], [number release];
    array->elementType = 1, array->arrayLength = 3, array->argumentIndexStride = 4;
    member->argumentIndex = 2, top->members = [[NSArray arrayWithObjects:(const id[]){member} count:1] retain], [member release];
    SEEN("arguments: types");
    ArgumentDevice *const d = [ArgumentDevice new];
    SEEN("arguments: a device");
    id l = [d newIndirectArgumentBufferLayoutWithStructType:top];
    SEEN("arguments: a layout %d", l != nil);
    [l setStructType:top withDevice:d];
    SEEN("arguments: it has its struct");
    for (NSUInteger i = 0; i < 16; i++) if ([l bufferLayoutForResourceAtIndex:i]) SEEN("arguments: a layout behind argument %lu", i);
    for (NSUInteger i = 0; i < 16; i++) CHECK(([l bufferLayoutForResourceAtIndex:i] != nil) == (i == 3 || i == 7 || i == 11), "%lu", i);
    SEEN("arguments: its inner layouts are found");
    id e = [d newArgumentEncoderWithLayout:l], inner = [e newArgumentEncoderForBufferAtIndex:7];
    CHECK(inner && inner != e && ![e newArgumentEncoderForBufferAtIndex:2]);
    [e setArgumentBuffer:nil startOffset:100 arrayElement:3];
    CHECK(bound_at == 244, "%lu", bound_at);
    SEEN("arguments: an encoder inside another");
    [inner release], [e release], [l release], [top release];

    id s = [objc_getClass("MTLSamplerDescriptor") new];
    [s setLabel:@"name"];
    id state = [[objc_getClass("_MTLSamplerState") alloc] initWithDevice:d samplerDescriptor:s];
    CHECK([[state label] isEqual:@"name"] && [state device] == d);
    [state release], [s release];
    NSError *error = (NSError *)d;
    CHECK(![d newResidencySetWithDescriptor:nil error:&error] && !error);
    __block NSUInteger freed = 0;
    id b = [objc_getClass("MTLBufferDescriptor") new];
    [b setDeallocator:^(void *p, NSUInteger n) { freed = n; }];
    id b2 = [b copy];
    [b release], [b2 deallocator](NULL, 7), [b2 release];
    CHECK(freed == 7), [d release];
    objc_autoreleasePoolPop(pool);
}

/* ---- descriptors: what a new one says ---- */

/* B, Q, i, f, d, @ (there or not), R (range), S (swizzle), C (clear color), 3 (size). name[n: of its element n */
static const struct { const char *class, *values; } described[] = {
    {"MTLTextureDescriptor", "Q textureType Q pixelFormat Q width Q height Q depth Q mipmapLevelCount Q sampleCount Q arrayLength Q resourceOptions Q cpuCacheMode Q storageMode "
     "Q hazardTrackingMode Q usage B allowGPUOptimizedContents S swizzle Q compressionType Q protectionOptions Q placementSparsePageSize"},
    {"MTLTextureViewDescriptor", "Q pixelFormat Q textureType R levelRange R sliceRange R levels R slices S swizzle f minLOD Q resourceIndex Q writeAccessPattern"},
    {"MTLBufferDescriptor", "Q length Q contents B noCopy @ deallocator Q iosurface Q alignment Q resourceOptions Q storageMode Q cpuCacheMode Q hazardTrackingMode Q placementSparsePageSize "
     "@ addressRanges Q pinnedGPUAddress Q parentGPUAddress Q parentGPUSize Q pointerTag"},
    {"MTLHeapDescriptor", "Q size Q storageMode Q cpuCacheMode Q hazardTrackingMode Q resourceOptions Q type Q sparsePageSize Q maxCompatiblePlacementSparsePageSize"},
    {"MTLSamplerDescriptor", "@ label Q minFilter Q magFilter Q mipFilter Q maxAnisotropy Q sAddressMode Q tAddressMode Q rAddressMode Q borderColor Q reductionMode B normalizedCoordinates "
     "f lodMinClamp f lodMaxClamp B lodAverage f lodBias Q compareFunction B supportArgumentBuffers"},
    {"MTLStencilDescriptor", "Q stencilCompareFunction Q stencilFailureOperation Q depthFailureOperation Q depthStencilPassOperation i readMask i writeMask"},
    {"MTLDepthStencilDescriptor", "@ label Q depthCompareFunction B isDepthWriteEnabled @ frontFaceStencil @ backFaceStencil"},
    {"MTLRenderPassDescriptor", "@ colorAttachments @ depthAttachment @ stencilAttachment @ visibilityResultBuffer Q renderTargetArrayLength Q imageblockSampleLength Q threadgroupMemoryLength "
     "Q tileWidth Q tileHeight Q defaultRasterSampleCount Q renderTargetWidth Q renderTargetHeight @ rasterizationRateMap @ sampleBufferAttachments Q visibilityResultType "
     "B supportColorAttachmentMapping"},
    {"MTLRenderPassColorAttachmentDescriptor", "@ texture Q level Q slice Q depthPlane @ resolveTexture Q resolveLevel Q resolveSlice Q resolveDepthPlane Q loadAction Q storeAction "
     "Q storeActionOptions C clearColor"},
    {"MTLRenderPassDepthAttachmentDescriptor", "@ texture Q loadAction Q storeAction Q storeActionOptions d clearDepth Q depthResolveFilter"},
    {"MTLRenderPassStencilAttachmentDescriptor", "@ texture Q loadAction Q storeAction Q storeActionOptions i clearStencil Q stencilResolveFilter"},
    {"MTLComputePassDescriptor", "Q dispatchType @ sampleBufferAttachments"},
    {"MTLBlitPassDescriptor", "@ sampleBufferAttachments"},
    {"MTLCommandQueueDescriptor", "Q maxCommandBufferCount @ logState Q qosLevel @ commitQueue @ completionQueue B commitSynchronously B disableCrossQueueHazardTracking"},
    {"MTLCommandBufferDescriptor", "B retainedReferences Q errorOptions @ logState"},
    {"MTLResidencySetDescriptor", "@ label Q initialCapacity"},
    {"MTLVertexDescriptor", "@ attributes @ layouts"},
    {"MTLVertexAttributeDescriptor", "Q format Q offset Q bufferIndex"},
    {"MTLVertexBufferLayoutDescriptor", "Q stride Q stepFunction Q stepRate"},
    {"MTLAttributeDescriptor", "Q format Q offset Q bufferIndex"},
    {"MTLBufferLayoutDescriptor", "Q stride Q stepFunction Q stepRate"},
    {"MTLStageInputOutputDescriptor", "@ attributes @ layouts Q indexType Q indexBufferIndex"},
    {"MTLPipelineBufferDescriptor", "Q mutability"},
    {"MTLRenderPipelineColorAttachmentDescriptor", "Q pixelFormat B isBlendingEnabled Q sourceRGBBlendFactor Q destinationRGBBlendFactor Q rgbBlendOperation Q sourceAlphaBlendFactor "
     "Q destinationAlphaBlendFactor Q alphaBlendOperation Q writeMask"},
    {"MTLRenderPipelineDescriptor", "@ label @ vertexFunction @ fragmentFunction @ vertexDescriptor Q rasterSampleCount Q sampleCount B isAlphaToCoverageEnabled B isAlphaToOneEnabled "
     "B isRasterizationEnabled Q maxVertexAmplificationCount @ colorAttachments Q depthAttachmentPixelFormat Q stencilAttachmentPixelFormat Q inputPrimitiveTopology @ vertexBuffers "
     "@ fragmentBuffers B supportIndirectCommandBuffers @ binaryArchives @ vertexLinkedFunctions @ fragmentLinkedFunctions Q maxVertexCallStackDepth Q maxFragmentCallStackDepth Q shaderValidation"},
    {"MTLComputePipelineDescriptor", "@ label @ computeFunction B threadGroupSizeIsMultipleOfThreadExecutionWidth Q maxTotalThreadsPerThreadgroup 3 requiredThreadsPerThreadgroup "
     "@ stageInputDescriptor @ buffers B supportIndirectCommandBuffers @ binaryArchives @ preloadedLibraries @ linkedFunctions B supportAddingBinaryFunctions Q maxCallStackDepth Q shaderValidation"},
};
static void value(id o, const char *class, char type, const char *name) {
    const SEL s = sel_registerName(name);
    const Class c = object_getClass(o);
    if (!class_getInstanceMethod(c, s)) { SEEN("new %s.%s: no such thing", class, name); return; }
    void (*const f)(void) = class_getMethodImplementation(c, s);
#define GET(t) (((t (*)(id, SEL))f)(o, s))
    switch (type) {
    case 'B': SEEN("new %s.%s: %d", class, name, GET(BOOL)); break;
    case 'Q': SEEN("new %s.%s: %lu", class, name, GET(NSUInteger)); break;
    case 'i': SEEN("new %s.%s: %#x", class, name, GET(uint32_t)); break;
    case 'f': SEEN("new %s.%s: %g", class, name, GET(float)); break;
    case 'd': SEEN("new %s.%s: %g", class, name, GET(double)); break;
    case '@': SEEN("new %s.%s: %s", class, name, GET(id) ? "an object" : "nothing"); break;
    case 'R': { const NSRange r = GET(NSRange); SEEN("new %s.%s: %lu, %lu", class, name, r.location, r.length); break; }
    case 'S': { const MTLTextureSwizzleChannels w = GET(MTLTextureSwizzleChannels); SEEN("new %s.%s: %d %d %d %d", class, name, w.red, w.green, w.blue, w.alpha); break; }
    case 'C': { const MTLClearColor v = GET(MTLClearColor); SEEN("new %s.%s: %g %g %g %g", class, name, v.red, v.green, v.blue, v.alpha); break; }
    case '3': { const MTLSize v = GET(MTLSize); SEEN("new %s.%s: %lu %lu %lu", class, name, v.width, v.height, v.depth); break; }
    }
}
static void descriptors(void) {
    for (unsigned i = 0; i < sizeof(described) / sizeof(*described); i++) {
        void *const pool = objc_autoreleasePoolPush();
        id o = [[objc_getClass(described[i].class) new] autorelease];
        SEEN("new %s: %d, a copy is equal %d and another object %d", described[i].class, o != nil, [[[o copy] autorelease] isEqual:o], [[o copy] autorelease] != o);
        char text[1024], *at = text;
        strlcpy(text, described[i].values, sizeof(text));
        for (char *type, *name; o && (type = strsep(&at, " ")) && (name = strsep(&at, " "));) value(o, described[i].class, *type, name);
        objc_autoreleasePoolPop(pool);
    }
}

@interface NSObject (Samples)
- (BOOL)supportsTextureSampleCount:(NSUInteger)n;
@end
static const char *samples(void) {
    static char to[80];
    int n = 0;
    for (NSUInteger i = 0; i <= 16; i++) if ([device supportsTextureSampleCount:i]) n += snprintf(to + n, sizeof(to) - (size_t)n, " %lu", i);
    return to;
}
int main(void) {
    void *const pool = objc_autoreleasePoolPush();
    program = pthread_self(), gpu = dispatch_queue_create("gpu", DISPATCH_QUEUE_SERIAL), device = [SmallDevice new];
    CHECK(device != nil, "no device");
    descriptors();
    SEEN("what the device's base class says to samples: %s", samples());
    id q = [device newCommandQueue];
    SEEN("queue: %d, its device %d, label %d, places %lu", q != nil, [q device] == device, [q label] != nil, [q maxCommandBufferCount]);
    one(q), orders(q), gone_early(q), errors(q), encoders(q), events(), places(), parallel(q), arguments();
    [q release], settle();
    objc_autoreleasePoolPop(pool);
    return check_end("bases");
}
