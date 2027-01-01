/* SPDX-License-Identifier: MIT */
/* Metal's descriptors, with the defaults of its documentation. They only hold values; ../bases_test.m compares the defaults with the real ones. */
#include <stdlib.h>
#include <string.h>

#include "fake.h"

typedef struct objc_ivar *Ivar;
Ivar *class_copyIvarList(Class c, unsigned *n);
const char *ivar_getTypeEncoding(Ivar v);
ptrdiff_t ivar_getOffset(Ivar v);

#pragma clang diagnostic ignored "-Wobjc-missing-super-calls"
#pragma clang diagnostic ignored "-Wincomplete-implementation"
#pragma clang diagnostic ignored "-Wobjc-property-implementation"
@interface NSObject (Zone)
- (id)copyWithZone:(void *)z;
@end

/* Copies, compares and lets go of whatever a subclass holds */
@interface FakeDescriptor : NSObject
@end
@implementation FakeDescriptor
static void each(id self, void (^f)(size_t offset, size_t bytes, bool object)) {
    for (Class c = object_getClass(self); c != [FakeDescriptor class]; c = class_getSuperclass(c)) {
        unsigned n = 0;
        Ivar *const v = class_copyIvarList(c, &n);
        const size_t end = class_getInstanceSize(c);
        for (unsigned i = 0; i < n; i++) {
            const size_t from = (size_t)ivar_getOffset(v[i]);
            f(from, (i + 1 < n ? (size_t)ivar_getOffset(v[i + 1]) : end) - from, *ivar_getTypeEncoding(v[i]) == '@');
        }
        free(v);
    }
}
+ (id)descriptor { return [[self new] autorelease]; }
- (void)dealloc {
    char *const a = (char *)(void *)self;
    each(self, ^(size_t at, size_t bytes, bool object) { if (object) [*(id *)(void *)(a + at) release]; });
    [super dealloc];
}
- (id)copyWithZone:(void *)z {
    FakeDescriptor *const n = fake_allocate(object_getClass(self));
    const char *const a = (char *)(void *)self;
    char *const b = (char *)(void *)n;
    each(self, ^(size_t at, size_t bytes, bool object) {
        memcpy(b + at, a + at, bytes);
        id *const o = (id *)(void *)(b + at);
        if (object) *o = [*o isKindOfClass:[FakeDescriptor class]] ? [*o copy] : [*o retain];
    });
    return n;
}
- (BOOL)isEqual:(id)o {
    if (object_getClass(o) != object_getClass(self)) return NO;
    const char *const a = (char *)(void *)self, *const b = (char *)(void *)o;
    __block bool is = true;
    each(self, ^(size_t at, size_t bytes, bool object) {
        if (object) { id x = *(id *)(void *)(a + at), y = *(id *)(void *)(b + at); is &= x == y || [x isEqual:y]; } else is &= !memcmp(a + at, b + at, bytes);
    });
    return is;
}
@end

/* "attachments[3]": each is made when it is first asked for */
@interface FakeList : FakeDescriptor {
@public
    NSMutableArray *o;
}
@end
@interface NSObject (Lists)
+ (Class)element;
- (void)replaceObjectAtIndex:(NSUInteger)i withObject:(id)x;
@end
@implementation FakeList
+ (NSUInteger)limit { return 31; }
- (id)init {
    if (!(self = [super init])) return nil;
    o = [NSMutableArray new];
    for (NSUInteger i = 0; i < [object_getClass(self) limit]; i++) { id x = [[[self class] element] new]; [o addObject:x], [x release]; }
    return self;
}
- (id)copyWithZone:(void *)z {
    FakeList *const n = fake_allocate(object_getClass(self));
    n->o = [NSMutableArray new];
    for (NSUInteger i = 0; i < [o count]; i++) { id x = [[o objectAtIndex:i] copy]; [n->o addObject:x], [x release]; }
    return n;
}
- (id)objectAtIndexedSubscript:(NSUInteger)i { return [o objectAtIndex:i]; }
- (void)setObject:(id)x atIndexedSubscript:(NSUInteger)i {
    id n = x ? [x copy] : [[[self class] element] new];
    [(id)o replaceObjectAtIndex:i withObject:n], [n release];
}
@end
#define LIST(name, of, most) \
    @interface name : FakeList \
    @end \
    @implementation name \
    + (Class)element { return objc_getClass(#of); } \
    + (NSUInteger)limit { return most; } \
    @end
#define P(type, name) @property(nonatomic) type name;
#define O(name) @property(nonatomic, retain) id name;
#define C(name) @property(nonatomic, copy) id name;

/* Storage, cache and tracking, each of which shows in the other's way of saying it */
#define OPTIONS \
    - (NSUInteger)resourceOptions { return options; } \
    - (void)setResourceOptions:(NSUInteger)v { options = v; } \
    - (NSUInteger)storageMode { return ASTRO_STORAGE_MODE(options); } \
    - (void)setStorageMode:(NSUInteger)v { options = (options & ~0xf0ul) | v << 4; } \
    - (NSUInteger)cpuCacheMode { return ASTRO_CACHE_MODE(options); } \
    - (void)setCpuCacheMode:(NSUInteger)v { options = (options & ~0xful) | v; } \
    - (NSUInteger)hazardTrackingMode { return ASTRO_TRACKING(options); } \
    - (void)setHazardTrackingMode:(NSUInteger)v { options = (options & ~0x300ul) | v << 8; }

@interface MTLTextureDescriptor : FakeDescriptor { NSUInteger options; }
P(NSUInteger, textureType) P(NSUInteger, pixelFormat) P(NSUInteger, width) P(NSUInteger, height) P(NSUInteger, depth) P(NSUInteger, mipmapLevelCount) P(NSUInteger, sampleCount)
P(NSUInteger, arrayLength) P(NSUInteger, usage) P(BOOL, allowGPUOptimizedContents) P(MTLTextureSwizzleChannels, swizzle) P(NSInteger, compressionType)
P(NSUInteger, protectionOptions) P(NSInteger, placementSparsePageSize)
@end
@implementation MTLTextureDescriptor
OPTIONS
- (id)init {
    if ((self = [super init])) {
        _textureType = MTLTextureType2D, _pixelFormat = 70, _width = _height = _depth = _mipmapLevelCount = _sampleCount = _arrayLength = 1;
        options = MTLStorageModeManaged << 4, _usage = MTLTextureUsageShaderRead, _allowGPUOptimizedContents = YES, _swizzle = (MTLTextureSwizzleChannels){2, 3, 4, 5};
    }
    return self;
}
static NSUInteger levels_of(NSUInteger n) { NSUInteger l = 1; while (n >>= 1) l++; return l; }
+ (id)texture2DDescriptorWithPixelFormat:(NSUInteger)f width:(NSUInteger)w height:(NSUInteger)h mipmapped:(BOOL)m {
    MTLTextureDescriptor *const d = [self descriptor];
    d.pixelFormat = f, d.width = w, d.height = h;
    if (m) d.mipmapLevelCount = levels_of(w > h ? w : h);
    return d;
}
+ (id)textureCubeDescriptorWithPixelFormat:(NSUInteger)f size:(NSUInteger)s mipmapped:(BOOL)m {
    MTLTextureDescriptor *const d = [self texture2DDescriptorWithPixelFormat:f width:s height:s mipmapped:m];
    return d.textureType = MTLTextureTypeCube, d;
}
+ (id)textureBufferDescriptorWithPixelFormat:(NSUInteger)f width:(NSUInteger)w resourceOptions:(NSUInteger)o usage:(NSUInteger)u {
    MTLTextureDescriptor *const d = [self texture2DDescriptorWithPixelFormat:f width:w height:1 mipmapped:NO];
    return d.textureType = MTLTextureTypeTextureBuffer, [d setResourceOptions:o], d.usage = u, d;
}
@end

/* levels and slices are names for the same */
@interface MTLTextureViewDescriptor : FakeDescriptor
P(NSUInteger, pixelFormat) P(NSUInteger, textureType) P(NSRange, levelRange) P(NSRange, sliceRange) P(MTLTextureSwizzleChannels, swizzle) P(float, minLOD) P(NSUInteger, resourceIndex)
P(NSInteger, writeAccessPattern)
@end
@implementation MTLTextureViewDescriptor
- (id)init { return (self = [super init]) ? _pixelFormat = 70, _textureType = MTLTextureType2D, _levelRange.length = _sliceRange.length = 1, _swizzle = (MTLTextureSwizzleChannels){2, 3, 4, 5}, self : nil; }
- (NSRange)levels { return _levelRange; }
- (void)setLevels:(NSRange)r { _levelRange = r; }
- (NSRange)slices { return _sliceRange; }
- (void)setSlices:(NSRange)r { _sliceRange = r; }
@end

@interface MTLBufferDescriptor : FakeDescriptor { NSUInteger options; }
P(NSUInteger, length) P(void *, contents) P(BOOL, noCopy) C(deallocator) P(IOSurfaceRef, iosurface) P(NSUInteger, alignment) P(NSInteger, placementSparsePageSize) C(addressRanges)
P(NSUInteger, pinnedGPUAddress) P(NSUInteger, parentGPUAddress) P(NSUInteger, parentGPUSize) P(NSUInteger, pointerTag)
@end
@implementation MTLBufferDescriptor
OPTIONS
- (id)init { return (self = [super init]) ? _alignment = 1, self : nil; }
@end

@interface MTLHeapDescriptor : FakeDescriptor { NSUInteger options; }
P(NSUInteger, size) P(NSInteger, type) P(NSInteger, sparsePageSize) P(NSInteger, maxCompatiblePlacementSparsePageSize)
@end
@implementation MTLHeapDescriptor
OPTIONS
- (id)init { return (self = [super init]) ? options = MTLStorageModePrivate << 4, _sparsePageSize = 101 /* 16 KB */, self : nil; }
@end

@interface MTLSamplerDescriptor : FakeDescriptor
C(label) P(NSUInteger, minFilter) P(NSUInteger, magFilter) P(NSUInteger, mipFilter) P(NSUInteger, maxAnisotropy) P(NSUInteger, sAddressMode) P(NSUInteger, tAddressMode)
P(NSUInteger, rAddressMode) P(NSUInteger, borderColor) P(NSUInteger, reductionMode) P(BOOL, normalizedCoordinates) P(float, lodMinClamp) P(float, lodMaxClamp) P(BOOL, lodAverage)
P(float, lodBias) P(NSUInteger, compareFunction) P(BOOL, supportArgumentBuffers)
@end
@implementation MTLSamplerDescriptor
- (id)init { return (self = [super init]) ? _maxAnisotropy = 1, _normalizedCoordinates = YES, _lodMaxClamp = __FLT_MAX__, self : nil; }
@end

@interface MTLStencilDescriptor : FakeDescriptor
P(NSUInteger, stencilCompareFunction) P(NSUInteger, stencilFailureOperation) P(NSUInteger, depthFailureOperation) P(NSUInteger, depthStencilPassOperation) P(uint32_t, readMask) P(uint32_t, writeMask)
@end
@implementation MTLStencilDescriptor
- (id)init { return (self = [super init]) ? _stencilCompareFunction = 7, _readMask = _writeMask = ~0u, self : nil; }
@end
@interface MTLDepthStencilDescriptor : FakeDescriptor
C(label) P(NSUInteger, depthCompareFunction) @property(nonatomic, getter=isDepthWriteEnabled) BOOL depthWriteEnabled; C(frontFaceStencil) C(backFaceStencil)
@end
@implementation MTLDepthStencilDescriptor
- (id)init { return (self = [super init]) ? _depthCompareFunction = 7, _frontFaceStencil = [MTLStencilDescriptor new], _backFaceStencil = [MTLStencilDescriptor new], self : nil; }
@end

/* ---- passes ---- */

@interface MTLRenderPassAttachmentDescriptor : FakeDescriptor
O(texture) P(NSUInteger, level) P(NSUInteger, slice) P(NSUInteger, depthPlane) O(resolveTexture) P(NSUInteger, resolveLevel) P(NSUInteger, resolveSlice) P(NSUInteger, resolveDepthPlane)
P(NSUInteger, loadAction) P(NSUInteger, storeAction) P(NSUInteger, storeActionOptions)
@end
@implementation MTLRenderPassAttachmentDescriptor
@end
@interface MTLRenderPassColorAttachmentDescriptor : MTLRenderPassAttachmentDescriptor
P(MTLClearColor, clearColor)
@end
@implementation MTLRenderPassColorAttachmentDescriptor
- (id)init { return (self = [super init]) ? _clearColor.alpha = 1, self.storeAction = 1, self : nil; }
@end
@interface MTLRenderPassDepthAttachmentDescriptor : MTLRenderPassAttachmentDescriptor
P(double, clearDepth) P(NSUInteger, depthResolveFilter)
@end
@implementation MTLRenderPassDepthAttachmentDescriptor
- (id)init { return (self = [super init]) ? _clearDepth = 1, self.loadAction = 2, self : nil; }
@end
@interface MTLRenderPassStencilAttachmentDescriptor : MTLRenderPassAttachmentDescriptor
P(uint32_t, clearStencil) P(NSUInteger, stencilResolveFilter)
@end
@implementation MTLRenderPassStencilAttachmentDescriptor
- (id)init { return (self = [super init]) ? self.loadAction = 2, self : nil; }
@end
@interface MTLPassSampleBufferAttachmentDescriptor : FakeDescriptor
O(sampleBuffer)
@end
@implementation MTLPassSampleBufferAttachmentDescriptor
@end
LIST(MTLRenderPassColorAttachmentDescriptorArray, MTLRenderPassColorAttachmentDescriptor, 8)
LIST(MTLPassSampleBufferAttachmentDescriptorArray, MTLPassSampleBufferAttachmentDescriptor, 4)
@interface MTLRenderPassDescriptor : FakeDescriptor { MTLSamplePosition positions[16]; NSUInteger positions_count; }
C(colorAttachments) C(depthAttachment) C(stencilAttachment) O(visibilityResultBuffer) P(NSUInteger, renderTargetArrayLength) P(NSUInteger, imageblockSampleLength)
P(NSUInteger, threadgroupMemoryLength) P(NSUInteger, tileWidth) P(NSUInteger, tileHeight) P(NSUInteger, defaultRasterSampleCount) P(NSUInteger, renderTargetWidth)
P(NSUInteger, renderTargetHeight) O(rasterizationRateMap) C(sampleBufferAttachments) P(NSInteger, visibilityResultType) P(BOOL, supportColorAttachmentMapping)
@end
@implementation MTLRenderPassDescriptor
+ (id)renderPassDescriptor { return [self descriptor]; }
- (id)init {
    if ((self = [super init])) {
        _colorAttachments = [MTLRenderPassColorAttachmentDescriptorArray new], _depthAttachment = [MTLRenderPassDepthAttachmentDescriptor new];
        _stencilAttachment = [MTLRenderPassStencilAttachmentDescriptor new], _sampleBufferAttachments = [MTLPassSampleBufferAttachmentDescriptorArray new];
    }
    return self;
}
- (void)setSamplePositions:(const MTLSamplePosition *)p count:(NSUInteger)n { positions_count = p && n <= 16 ? n : 0, memcpy(positions, p, positions_count * sizeof(*p)); }
- (NSUInteger)getSamplePositions:(MTLSamplePosition *)p count:(NSUInteger)n {
    if (p && n >= positions_count) memcpy(p, positions, positions_count * sizeof(*p));
    return positions_count;
}
@end
@interface MTLComputePassDescriptor : FakeDescriptor
P(NSUInteger, dispatchType) C(sampleBufferAttachments)
@end
@implementation MTLComputePassDescriptor
+ (id)computePassDescriptor { return [self descriptor]; }
- (id)init { return (self = [super init]) ? _sampleBufferAttachments = [MTLPassSampleBufferAttachmentDescriptorArray new], self : nil; }
@end
@interface MTLBlitPassDescriptor : FakeDescriptor
C(sampleBufferAttachments)
@end
@implementation MTLBlitPassDescriptor
+ (id)blitPassDescriptor { return [self descriptor]; }
- (id)init { return (self = [super init]) ? _sampleBufferAttachments = [MTLPassSampleBufferAttachmentDescriptorArray new], self : nil; }
@end

/* ---- queues, command buffers, residency sets ---- */

@interface MTLCommandQueueDescriptor : FakeDescriptor
P(NSUInteger, maxCommandBufferCount) O(logState) P(NSUInteger, qosLevel) O(commitQueue) O(completionQueue) P(BOOL, commitSynchronously) P(BOOL, disableCrossQueueHazardTracking)
@end
@implementation MTLCommandQueueDescriptor
- (id)init { return (self = [super init]) ? _maxCommandBufferCount = 64, _qosLevel = 2, self : nil; }
- (BOOL)isEqual:(id)o { return o == self; }
@end
@interface MTLCommandBufferDescriptor : FakeDescriptor
P(BOOL, retainedReferences) P(NSUInteger, errorOptions) O(logState)
@end
@implementation MTLCommandBufferDescriptor
- (id)init { return (self = [super init]) ? _retainedReferences = YES, self : nil; }
- (BOOL)isEqual:(id)o { return o == self; }
@end
@interface MTLResidencySetDescriptor : FakeDescriptor
C(label) P(NSUInteger, initialCapacity)
@end
@implementation MTLResidencySetDescriptor
@end

/* ---- pipelines ---- */

@interface MTLVertexAttributeDescriptor : FakeDescriptor
P(NSUInteger, format) P(NSUInteger, offset) P(NSUInteger, bufferIndex)
@end
@implementation MTLVertexAttributeDescriptor
@end
@interface MTLVertexBufferLayoutDescriptor : FakeDescriptor
P(NSUInteger, stride) P(NSUInteger, stepFunction) P(NSUInteger, stepRate)
@end
@implementation MTLVertexBufferLayoutDescriptor
- (id)init { return (self = [super init]) ? _stepFunction = _stepRate = 1, self : nil; }
@end
LIST(MTLVertexAttributeDescriptorArray, MTLVertexAttributeDescriptor, 31)
LIST(MTLVertexBufferLayoutDescriptorArray, MTLVertexBufferLayoutDescriptor, 31)
@interface MTLVertexDescriptor : FakeDescriptor
C(attributes) C(layouts)
@end
@implementation MTLVertexDescriptor
+ (id)vertexDescriptor { return [self descriptor]; }
- (id)init { return (self = [super init]) ? _attributes = [MTLVertexAttributeDescriptorArray new], _layouts = [MTLVertexBufferLayoutDescriptorArray new], self : nil; }
- (void)reset {
    [self setAttributes:[[MTLVertexAttributeDescriptorArray new] autorelease]], [self setLayouts:[[MTLVertexBufferLayoutDescriptorArray new] autorelease]];
}
@end
@interface MTLAttributeDescriptor : MTLVertexAttributeDescriptor
@end
@implementation MTLAttributeDescriptor
@end
@interface MTLBufferLayoutDescriptor : MTLVertexBufferLayoutDescriptor
@end
@implementation MTLBufferLayoutDescriptor
@end
LIST(MTLAttributeDescriptorArray, MTLAttributeDescriptor, 31)
LIST(MTLBufferLayoutDescriptorArray, MTLBufferLayoutDescriptor, 31)
@interface MTLStageInputOutputDescriptor : FakeDescriptor
C(attributes) C(layouts) P(NSUInteger, indexType) P(NSUInteger, indexBufferIndex)
@end
@implementation MTLStageInputOutputDescriptor
+ (id)stageInputOutputDescriptor { return [self descriptor]; }
- (id)init { return (self = [super init]) ? _attributes = [MTLAttributeDescriptorArray new], _layouts = [MTLBufferLayoutDescriptorArray new], self : nil; }
@end
@interface MTLPipelineBufferDescriptor : FakeDescriptor
P(NSUInteger, mutability)
@end
@implementation MTLPipelineBufferDescriptor
@end
LIST(MTLPipelineBufferDescriptorArray, MTLPipelineBufferDescriptor, 31)
@interface MTLRenderPipelineColorAttachmentDescriptor : FakeDescriptor
P(NSUInteger, pixelFormat) @property(nonatomic, getter=isBlendingEnabled) BOOL blendingEnabled; P(NSUInteger, sourceRGBBlendFactor) P(NSUInteger, destinationRGBBlendFactor)
P(NSUInteger, rgbBlendOperation) P(NSUInteger, sourceAlphaBlendFactor) P(NSUInteger, destinationAlphaBlendFactor) P(NSUInteger, alphaBlendOperation) P(NSUInteger, writeMask)
@end
@implementation MTLRenderPipelineColorAttachmentDescriptor
- (id)init { return (self = [super init]) ? _sourceRGBBlendFactor = _sourceAlphaBlendFactor = 1, _writeMask = 15, self : nil; }
@end
LIST(MTLRenderPipelineColorAttachmentDescriptorArray, MTLRenderPipelineColorAttachmentDescriptor, 8)
@interface MTLLinkedFunctions : FakeDescriptor
C(functions) C(binaryFunctions) C(groups) C(privateFunctions)
@end
@implementation MTLLinkedFunctions
+ (id)linkedFunctions { return [self descriptor]; }
@end
@interface MTLRenderPipelineDescriptor : FakeDescriptor
C(label) O(vertexFunction) O(fragmentFunction) C(vertexDescriptor) P(NSUInteger, rasterSampleCount) @property(nonatomic, getter=isAlphaToCoverageEnabled) BOOL alphaToCoverageEnabled;
@property(nonatomic, getter=isAlphaToOneEnabled) BOOL alphaToOneEnabled; @property(nonatomic, getter=isRasterizationEnabled) BOOL rasterizationEnabled;
P(NSUInteger, maxVertexAmplificationCount) C(colorAttachments) P(NSUInteger, depthAttachmentPixelFormat) P(NSUInteger, stencilAttachmentPixelFormat) P(NSUInteger, inputPrimitiveTopology)
C(vertexBuffers) C(fragmentBuffers) P(BOOL, supportIndirectCommandBuffers) C(binaryArchives) C(vertexLinkedFunctions) C(fragmentLinkedFunctions)
P(NSUInteger, maxVertexCallStackDepth) P(NSUInteger, maxFragmentCallStackDepth) P(NSInteger, shaderValidation) P(NSUInteger, maxTessellationFactor)
@end
@implementation MTLRenderPipelineDescriptor
- (id)init {
    if ((self = [super init])) {
        _rasterSampleCount = _maxVertexAmplificationCount = _maxVertexCallStackDepth = _maxFragmentCallStackDepth = 1, _maxTessellationFactor = 16, _rasterizationEnabled = YES;
        _colorAttachments = [MTLRenderPipelineColorAttachmentDescriptorArray new], _vertexBuffers = [MTLPipelineBufferDescriptorArray new], _fragmentBuffers = [MTLPipelineBufferDescriptorArray new];
        _vertexDescriptor = [MTLVertexDescriptor new], _vertexLinkedFunctions = [MTLLinkedFunctions new], _fragmentLinkedFunctions = [MTLLinkedFunctions new];
    }
    return self;
}
- (NSUInteger)sampleCount { return _rasterSampleCount; }
- (void)setSampleCount:(NSUInteger)n { _rasterSampleCount = n; }
@end
@interface MTLComputePipelineDescriptor : FakeDescriptor
C(label) O(computeFunction) P(BOOL, threadGroupSizeIsMultipleOfThreadExecutionWidth) P(NSUInteger, maxTotalThreadsPerThreadgroup) P(MTLSize, requiredThreadsPerThreadgroup)
C(stageInputDescriptor) C(buffers) P(BOOL, supportIndirectCommandBuffers) C(binaryArchives) C(preloadedLibraries) C(linkedFunctions) P(BOOL, supportAddingBinaryFunctions)
P(NSUInteger, maxCallStackDepth) P(NSInteger, shaderValidation)
@end
@implementation MTLComputePipelineDescriptor
- (id)init {
    if ((self = [super init])) {
        _buffers = [MTLPipelineBufferDescriptorArray new], _maxCallStackDepth = 1, _stageInputDescriptor = [MTLStageInputOutputDescriptor new];
        _preloadedLibraries = [NSArray new], _linkedFunctions = [MTLLinkedFunctions new];
    }
    return self;
}
@end
