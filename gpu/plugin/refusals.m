/* SPDX-License-Identifier: MIT */
/* What Metal demands of a driver and this one doesn't offer, in one place: a program gets nil and an error, or its command buffer fails with the reason. Without
 * these, the program would end with an unknown method, or Metal's own classes would try to do it with means that we don't have.
 *
 * No other part may have a method of the same name: of two in categories, chance decides. What is done one day leaves this file. */
#include "g57m_objc.h"
#include "spi/commands.h"

/* The parts' classes, as far as a category needs to know them */
@interface AstroG57RenderEncoder : _MTLCommandEncoder
@end
@interface AstroG57ComputeEncoder : _MTLCommandEncoder
@end
@interface AstroG57BlitEncoder : _MTLCommandEncoder
@end
@interface AstroG57ComputePipeline : _MTLComputePipelineState
@end
@interface AstroG57RenderPipeline : _MTLRenderPipelineState
@end
@interface AstroG57Buffer : _MTLResource
@end
@interface AstroG57Texture : _MTLResource
@end
@interface AstroG57Heap : _MTLHeap
@end

enum { ASTRO_LIBRARY_UNSUPPORTED = 1 }; /* MTLLibraryErrorUnsupported */
typedef struct { NSUInteger size, build, refit; } AstroStructureSizes;
typedef struct { id origin, size; } AstroTensorSlice;

static NSError *refused(const char *what) { return astro_library_error(ASTRO_LIBRARY_UNSUPPORTED, what); }
static id none(NSError **error, const char *what) {
    if (error) *error = refused(what);
    return nil;
}
static void fail(id command_buffer, const char *what) {
    struct g57m_commands *const c = [command_buffer astroCommands];
    if (c) g57m_commands_fail(c, G57M_UNSUPPORTED, what);
}
/* Setting a table or a buffer to nothing is no use of it */
static void unless_nil(id encoder, const id *given, NSUInteger count, const char *what) {
    for (NSUInteger i = 0; given && i < count; i++) if (given[i]) { fail([encoder commandBuffer], what); return; }
}

#define ICB "This driver has no indirect command buffers"
#define TESSELLATION "The Mali-G57 has no tessellation"
#define MESH "The Mali-G57 has no mesh shaders"
#define TILE "The Mali-G57 has no tile shaders"
#define TABLES "This driver has no function pointers"
#define RAYS "The Mali-G57 has no ray tracing"
#define SPARSE "This driver has no sparse resources"
#define COUNTERS "This driver has no counters to sample"
#define DYNAMIC "This driver has no dynamic libraries"
#define ARCHIVES "This driver has no binary archives"
#define METAL4 "The Mali-G57 does not support Metal 4"
#define STRIDE "This driver takes the stride of a vertex buffer from the pipeline"
#define FILL "This driver fills textures by drawing or copying"
#define QUEUES "This driver has no barriers between queues: use an event"

@implementation AstroG57Device (Refusals)
- (id)newIndirectCommandBufferWithDescriptor:(id)d maxCommandCount:(NSUInteger)n options:(NSUInteger)o { return nil; }
- (id)newIndirectCommandBufferWithDescriptor:(id)d maxCount:(NSUInteger)n options:(NSUInteger)o { return nil; }
- (id)newIndirectRenderCommandEncoderWithBuffer:(id)b { return nil; }
- (id)newIndirectComputeCommandEncoderWithBuffer:(id)b { return nil; }

- (id)functionHandleWithFunction:(id)f { return nil; }
- (id)functionHandleWithFunction:(id)f resourceIndex:(NSUInteger)i { return nil; }
- (id)newVisibleFunctionTableWithDescriptor:(id)d { return nil; }
- (id)newIntersectionFunctionTableWithDescriptor:(id)d { return nil; }

/* Metal would build them with kernels of its own, which need more than we claim */
- (AstroStructureSizes)accelerationStructureSizesWithDescriptor:(id)d { return (AstroStructureSizes){0}; }
- (MTLSizeAndAlign)heapAccelerationStructureSizeAndAlignWithDescriptor:(id)d { return (MTLSizeAndAlign){0}; }
- (MTLSizeAndAlign)heapAccelerationStructureSizeAndAlignWithSize:(NSUInteger)s { return (MTLSizeAndAlign){0}; }
- (id)newAccelerationStructureWithDescriptor:(id)d { return nil; }
- (id)newAccelerationStructureWithSize:(NSUInteger)s { return nil; }
- (id)newAccelerationStructureWithSize:(NSUInteger)s resourceIndex:(NSUInteger)i { return nil; }
- (id)newAccelerationStructureWithSize:(NSUInteger)s withDescriptor:(id)d { return nil; }
- (id)newAccelerationStructureWithBuffer:(id)b offset:(NSUInteger)o { return nil; }
- (id)newAccelerationStructureWithBuffer:(id)b offset:(NSUInteger)o resourceIndex:(NSUInteger)i { return nil; }
- (id)deserializePrimitiveAccelerationStructureFromBytes:(void *)b withDescriptor:(id)d { return nil; }
- (id)deserializeInstanceAccelerationStructureFromBytes:(void *)b primitiveAccelerationStructures:(id)p withDescriptor:(id)d { return nil; }
- (void)deserializePrimitiveAccelerationStructure:(id)s fromBytes:(const void *)b withDescriptor:(id)d {}
- (void)deserializeInstanceAccelerationStructure:(id)s fromBytes:(const void *)b primitiveAccelerationStructures:(id)p withDescriptor:(id)d {}

- (MTLSize)sparseTileSizeWithTextureType:(NSUInteger)t pixelFormat:(NSUInteger)f sampleCount:(NSUInteger)n { return (MTLSize){0}; }
- (MTLSize)sparseTileSizeWithTextureType:(NSUInteger)t pixelFormat:(NSUInteger)f sampleCount:(NSUInteger)n sparsePageSize:(NSInteger)s { return (MTLSize){0}; }
- (id)newTiledTextureWithBytesNoCopy:(void *)b length:(NSUInteger)l descriptor:(id)d offset:(NSUInteger)o bytesPerRow:(NSUInteger)r { return nil; }
- (id)newTiledTextureWithBytesNoCopy:(void *)b length:(NSUInteger)l deallocator:(id)e descriptor:(id)d offset:(NSUInteger)o bytesPerRow:(NSUInteger)r { return nil; }
- (id)newRasterizationRateMapWithDescriptor:(id)d { return nil; }

- (id)newCounterSampleBufferWithDescriptor:(id)d error:(NSError **)e { return none(e, COUNTERS); }
- (id)newBinaryArchiveWithDescriptor:(id)d error:(NSError **)e { return none(e, ARCHIVES); }
- (id)newBinaryLibraryWithOptions:(NSUInteger)o url:(NSURL *)u error:(NSError **)e { return none(e, ARCHIVES); }
- (id)newPipelineLibraryWithFilePath:(NSString *)p error:(NSError **)e { return none(e, ARCHIVES); }
- (id)newLogStateWithDescriptor:(id)d error:(NSError **)e { return none(e, "This driver does not collect what shaders log"); }
- (id)newPerformanceStateAssertion:(NSInteger)s error:(NSError **)e { return none(e, "The kernel chooses the GPU's speed by itself"); }

- (id)newDynamicLibrary:(id)l error:(NSError **)e { return none(e, DYNAMIC); }
- (id)newDynamicLibrary:(id)l computeDescriptor:(id)d error:(NSError **)e { return none(e, DYNAMIC); }
- (id)newDynamicLibraryWithDescriptor:(id)d error:(NSError **)e { return none(e, DYNAMIC); }
- (id)newDynamicLibraryFromURL:(NSURL *)u error:(NSError **)e { return none(e, DYNAMIC); }
- (id)newDynamicLibraryWithURL:(NSURL *)u error:(NSError **)e { return none(e, DYNAMIC); }
- (id)newDynamicLibraryWithURL:(NSURL *)u options:(NSUInteger)o error:(NSError **)e { return none(e, DYNAMIC); }

- (id)newRenderPipelineStateWithMeshDescriptor:(id)d error:(NSError **)e { return none(e, MESH); }
- (id)newRenderPipelineStateWithMeshDescriptor:(id)d options:(NSUInteger)o reflection:(id *)r error:(NSError **)e { return none(e, MESH); }
- (void)newRenderPipelineStateWithMeshDescriptor:(id)d completionHandler:(void (^)(id, NSError *))h { h(nil, refused(MESH)); }
- (void)newRenderPipelineStateWithMeshDescriptor:(id)d options:(NSUInteger)o completionHandler:(void (^)(id, id, NSError *))h { h(nil, nil, refused(MESH)); }
- (id)newRenderPipelineStateWithTileDescriptor:(id)d options:(NSUInteger)o reflection:(id *)r error:(NSError **)e { return none(e, TILE); }
- (void)newRenderPipelineStateWithTileDescriptor:(id)d options:(NSUInteger)o completionHandler:(void (^)(id, id, NSError *))h { h(nil, nil, refused(TILE)); }

- (BOOL)validateMetal4SupportWithError:(NSError **)e { return none(e, METAL4), NO; }
- (id)newArchiveWithURL:(NSURL *)u error:(NSError **)e { return none(e, METAL4); }
- (id)newArgumentTableWithDescriptor:(id)d error:(NSError **)e { return none(e, METAL4); }
- (id)newCommandAllocatorWithDescriptor:(id)d error:(NSError **)e { return none(e, METAL4); }
- (id)newCompilerWithDescriptor:(id)d error:(NSError **)e { return none(e, METAL4); }
- (id)newCounterHeapWithDescriptor:(id)d error:(NSError **)e { return none(e, METAL4); }
- (id)newMTL4CommandQueueWithDescriptor:(id)d error:(NSError **)e { return none(e, METAL4); }
- (id)newPipelineDataSetSerializerWithDescriptor:(id)d { return nil; }
- (id)newTensorWithDescriptor:(id)d error:(NSError **)e { return none(e, METAL4); }
- (id)newTensorWithDescriptor:(id)d attachments:(id)a error:(NSError **)e { return none(e, METAL4); }
- (MTLSizeAndAlign)tensorSizeAndAlignWithDescriptor:(id)d { return (MTLSizeAndAlign){0}; }
- (id)newTextureViewPoolWithDescriptor:(id)d error:(NSError **)e { return none(e, METAL4); }
@end

@implementation AstroG57CommandBuffer (Refusals)
- (id)resourceStateCommandEncoder { return fail(self, SPARSE), nil; }
- (id)resourceStateCommandEncoderWithDescriptor:(id)d { return fail(self, SPARSE), nil; }
- (id)accelerationStructureCommandEncoder { return fail(self, RAYS), nil; }
- (id)accelerationStructureCommandEncoderWithDescriptor:(id)d { return fail(self, RAYS), nil; }
- (void)encodeConditionalAbortEvent:(id)e { fail(self, "This driver cannot end a command buffer halfway"); }
- (void)commitWithDeadline:(NSUInteger)t { fail(self, "This driver knows no deadlines"), [self commit]; } /* so that its handlers run */
- (void)setResponsibleTaskIDs:(const uint32_t *)t count:(unsigned)n {} /* for the system's statistics, and nothing is promised */
@end

/* Without the whole stage, whatever is set for it is already too much */
#define STAGE(S, WHY) \
    - (void)set##S##Bytes:(const void *)b length:(NSUInteger)l atIndex:(NSUInteger)i { fail([self commandBuffer], WHY); } \
    - (void)set##S##Buffer:(id)b offset:(NSUInteger)o atIndex:(NSUInteger)i { unless_nil(self, &b, 1, WHY); } \
    - (void)set##S##BufferOffset:(NSUInteger)o atIndex:(NSUInteger)i { fail([self commandBuffer], WHY); } \
    - (void)set##S##Buffers:(const id *)b offsets:(const NSUInteger *)o withRange:(NSRange)r { unless_nil(self, b, r.length, WHY); } \
    - (void)set##S##Texture:(id)t atIndex:(NSUInteger)i { unless_nil(self, &t, 1, WHY); } \
    - (void)set##S##Textures:(const id *)t withRange:(NSRange)r { unless_nil(self, t, r.length, WHY); } \
    - (void)set##S##SamplerState:(id)s atIndex:(NSUInteger)i { unless_nil(self, &s, 1, WHY); } \
    - (void)set##S##SamplerStates:(const id *)s withRange:(NSRange)r { unless_nil(self, s, r.length, WHY); } \
    - (void)set##S##SamplerState:(id)s lodMinClamp:(float)a lodMaxClamp:(float)b atIndex:(NSUInteger)i { unless_nil(self, &s, 1, WHY); } \
    - (void)set##S##SamplerStates:(const id *)s lodMinClamps:(const float *)a lodMaxClamps:(const float *)b withRange:(NSRange)r { unless_nil(self, s, r.length, WHY); }
#define FUNCTIONS(S) \
    - (void)set##S##VisibleFunctionTable:(id)t atBufferIndex:(NSUInteger)i { unless_nil(self, &t, 1, TABLES); } \
    - (void)set##S##VisibleFunctionTables:(const id *)t withBufferRange:(NSRange)r { unless_nil(self, t, r.length, TABLES); } \
    - (void)set##S##IntersectionFunctionTable:(id)t atBufferIndex:(NSUInteger)i { unless_nil(self, &t, 1, TABLES); } \
    - (void)set##S##IntersectionFunctionTables:(const id *)t withBufferRange:(NSRange)r { unless_nil(self, t, r.length, TABLES); } \
    - (void)set##S##AccelerationStructure:(id)s atBufferIndex:(NSUInteger)i { unless_nil(self, &s, 1, RAYS); }
#define EVERY_ENCODER \
    - (void)insertSplit { fail([self commandBuffer], "A pass can't be split by hand"); } \
    - (void)barrierAfterQueueStages:(NSUInteger)a beforeStages:(NSUInteger)b { fail([self commandBuffer], QUEUES); }
#define RENDER_AND_COMPUTE \
    - (void)executeCommandsInBuffer:(id)b withRange:(NSRange)r { fail([self commandBuffer], ICB); } \
    - (void)executeCommandsInBuffer:(id)b indirectBuffer:(id)i indirectBufferOffset:(NSUInteger)o { fail([self commandBuffer], ICB); }
#define SAMPLES - (void)sampleCountersInBuffer:(id)b atSampleIndex:(NSUInteger)i withBarrier:(BOOL)w { fail([self commandBuffer], COUNTERS); }

@implementation AstroG57RenderEncoder (Refusals)
EVERY_ENCODER RENDER_AND_COMPUTE SAMPLES
STAGE(Tile, TILE) STAGE(Object, MESH) STAGE(Mesh, MESH)
FUNCTIONS(Vertex) FUNCTIONS(Fragment) FUNCTIONS(Tile) FUNCTIONS(Object) FUNCTIONS(Mesh)
- (void)setObjectThreadgroupMemoryLength:(NSUInteger)l atIndex:(NSUInteger)i { fail([self commandBuffer], MESH); }
- (void)setThreadgroupMemoryLength:(NSUInteger)l offset:(NSUInteger)o atIndex:(NSUInteger)i { fail([self commandBuffer], TILE); }
- (void)dispatchThreadsPerTile:(MTLSize)s { fail([self commandBuffer], TILE); }
- (void)drawMeshThreadgroups:(MTLSize)n threadsPerObjectThreadgroup:(MTLSize)o threadsPerMeshThreadgroup:(MTLSize)m { fail([self commandBuffer], MESH); }
- (void)drawMeshThreads:(MTLSize)n threadsPerObjectThreadgroup:(MTLSize)o threadsPerMeshThreadgroup:(MTLSize)m { fail([self commandBuffer], MESH); }
- (void)drawMeshThreadgroupsWithIndirectBuffer:(id)b indirectBufferOffset:(NSUInteger)p threadsPerObjectThreadgroup:(MTLSize)o threadsPerMeshThreadgroup:(MTLSize)m {
    fail([self commandBuffer], MESH);
}
- (NSUInteger)tileWidth { return 0; }
- (NSUInteger)tileHeight { return 0; }

- (void)setTessellationFactorBuffer:(id)b offset:(NSUInteger)o instanceStride:(NSUInteger)s { unless_nil(self, &b, 1, TESSELLATION); }
- (void)setTessellationFactorScale:(float)s { if (s != 1) fail([self commandBuffer], TESSELLATION); }
- (void)drawPatches:(NSUInteger)p patchStart:(NSUInteger)s patchCount:(NSUInteger)n patchIndexBuffer:(id)b patchIndexBufferOffset:(NSUInteger)o instanceCount:(NSUInteger)i
       baseInstance:(NSUInteger)f { fail([self commandBuffer], TESSELLATION); }
- (void)drawPatches:(NSUInteger)p patchIndexBuffer:(id)b patchIndexBufferOffset:(NSUInteger)o indirectBuffer:(id)i indirectBufferOffset:(NSUInteger)q {
    fail([self commandBuffer], TESSELLATION);
}
- (void)drawIndexedPatches:(NSUInteger)p patchStart:(NSUInteger)s patchCount:(NSUInteger)n patchIndexBuffer:(id)b patchIndexBufferOffset:(NSUInteger)o
     controlPointIndexBuffer:(id)c controlPointIndexBufferOffset:(NSUInteger)q instanceCount:(NSUInteger)i baseInstance:(NSUInteger)f { fail([self commandBuffer], TESSELLATION); }
- (void)drawIndexedPatches:(NSUInteger)p patchIndexBuffer:(id)b patchIndexBufferOffset:(NSUInteger)o controlPointIndexBuffer:(id)c controlPointIndexBufferOffset:(NSUInteger)q
            indirectBuffer:(id)i indirectBufferOffset:(NSUInteger)r { fail([self commandBuffer], TESSELLATION); }

- (void)setVertexBuffer:(id)b offset:(NSUInteger)o attributeStride:(NSUInteger)s atIndex:(NSUInteger)i { fail([self commandBuffer], STRIDE); }
- (void)setVertexBufferOffset:(NSUInteger)o attributeStride:(NSUInteger)s atIndex:(NSUInteger)i { fail([self commandBuffer], STRIDE); }
- (void)setVertexBuffers:(const id *)b offsets:(const NSUInteger *)o attributeStrides:(const NSUInteger *)s withRange:(NSRange)r { fail([self commandBuffer], STRIDE); }
- (void)setVertexBytes:(const void *)b length:(NSUInteger)l attributeStride:(NSUInteger)s atIndex:(NSUInteger)i { fail([self commandBuffer], STRIDE); }
/* Asking for what is so anyway is no fault */
- (void)setVertexAmplificationCount:(NSUInteger)n viewMappings:(const void *)m { if (n > 1) fail([self commandBuffer], "The Mali-G57 has no vertex amplification"); }
- (void)setVertexAmplificationMode:(NSUInteger)m value:(NSUInteger)v { if (m) fail([self commandBuffer], "The Mali-G57 has no vertex amplification"); }
- (void)setDepthTestMinBound:(float)a maxBound:(float)b { if (a > 0 || b < 1) fail([self commandBuffer], "The Mali-G57 has no test of depth bounds"); }
- (void)setLineWidth:(float)w { if (w != 1) fail([self commandBuffer], "Lines are one pixel wide"); }
- (void)setColorAttachmentMap:(id)m { if (m) fail([self commandBuffer], "This driver can't rename the targets of a pass"); }
- (void)textureBarrier { fail([self commandBuffer], "A pass can't read its own targets as textures: read the colour in the shader"); }
- (void)addSplitHandler:(id)h { unless_nil(self, &h, 1, "This driver doesn't tell where it cuts a pass"); }
- (void)setToolsDispatchBufferSPI:(NSUInteger)a atIndex:(NSUInteger)i stages:(NSUInteger)s { fail([self commandBuffer], "This driver has no way in for tools"); }
@end

@implementation AstroG57ComputeEncoder (Refusals)
EVERY_ENCODER RENDER_AND_COMPUTE SAMPLES
- (void)setVisibleFunctionTable:(id)t atBufferIndex:(NSUInteger)i { unless_nil(self, &t, 1, TABLES); }
- (void)setVisibleFunctionTables:(const id *)t withBufferRange:(NSRange)r { unless_nil(self, t, r.length, TABLES); }
- (void)setIntersectionFunctionTable:(id)t atBufferIndex:(NSUInteger)i { unless_nil(self, &t, 1, TABLES); }
- (void)setIntersectionFunctionTables:(const id *)t withBufferRange:(NSRange)r { unless_nil(self, t, r.length, TABLES); }
- (void)setAccelerationStructure:(id)s atBufferIndex:(NSUInteger)i { unless_nil(self, &s, 1, RAYS); }
- (void)setImageblockWidth:(NSUInteger)w height:(NSUInteger)h { if (w || h) fail([self commandBuffer], TILE); }
- (void)setBuffer:(id)b offset:(NSUInteger)o attributeStride:(NSUInteger)s atIndex:(NSUInteger)i { fail([self commandBuffer], STRIDE); }
- (void)setBufferOffset:(NSUInteger)o attributeStride:(NSUInteger)s atIndex:(NSUInteger)i { fail([self commandBuffer], STRIDE); }
- (void)setBuffers:(const id *)b offsets:(const NSUInteger *)o attributeStrides:(const NSUInteger *)s withRange:(NSRange)r { fail([self commandBuffer], STRIDE); }
- (void)setBytes:(const void *)b length:(NSUInteger)l attributeStride:(NSUInteger)s atIndex:(NSUInteger)i { fail([self commandBuffer], STRIDE); }
- (void)setThreadgroupPackingDisabled:(BOOL)d { if (d) fail([self commandBuffer], "This driver has no such switch for threadgroup memory"); }
- (void)setToolsDispatchBufferSPI:(NSUInteger)a atIndex:(NSUInteger)i { fail([self commandBuffer], "This driver has no way in for tools"); }
- (id)newKernelDebugInfo { return nil; }
@end

@implementation AstroG57BlitEncoder (Refusals)
EVERY_ENCODER SAMPLES
- (void)resolveCounters:(id)c inRange:(NSRange)r destinationBuffer:(id)b destinationOffset:(NSUInteger)o { fail([self commandBuffer], COUNTERS); }
- (void)copyIndirectCommandBuffer:(id)s sourceRange:(NSRange)r destination:(id)d destinationIndex:(NSUInteger)i { fail([self commandBuffer], ICB); }
- (void)resetCommandsInBuffer:(id)b withRange:(NSRange)r { fail([self commandBuffer], ICB); }
- (void)optimizeIndirectCommandBuffer:(id)b withRange:(NSRange)r { fail([self commandBuffer], ICB); }
- (void)copyFromTensor:(id)s sourceOrigin:(id)o sourceDimensions:(id)z sourcePlane:(NSInteger)p toTensor:(id)d destinationOrigin:(id)q destinationDimensions:(id)e
        destinationPlane:(NSInteger)r { fail([self commandBuffer], METAL4); }
- (void)copyFromTensor:(id)s sourceSlice:(AstroTensorSlice)a toTensor:(id)d destinationSlice:(AstroTensorSlice)b { fail([self commandBuffer], METAL4); }
- (void)getTextureAccessCounters:(id)t region:(MTLRegion)r mipLevel:(NSUInteger)l slice:(NSUInteger)s resetCounters:(BOOL)z countersBuffer:(id)b countersBufferOffset:(NSUInteger)o {
    fail([self commandBuffer], SPARSE);
}
- (void)resetTextureAccessCounters:(id)t region:(MTLRegion)r mipLevel:(NSUInteger)l slice:(NSUInteger)s { fail([self commandBuffer], SPARSE); }
- (void)fillBuffer:(id)b range:(NSRange)r pattern4:(unsigned)p { fail([self commandBuffer], "This driver fills buffers with a byte"); }
- (void)fillTexture:(id)t level:(NSUInteger)l slice:(NSUInteger)s region:(MTLRegion)r bytes:(const void *)b length:(NSUInteger)n { fail([self commandBuffer], FILL); }
- (void)fillTexture:(id)t level:(NSUInteger)l slice:(NSUInteger)s region:(MTLRegion)r color:(MTLClearColor)c { fail([self commandBuffer], FILL); }
- (void)fillTexture:(id)t level:(NSUInteger)l slice:(NSUInteger)s region:(MTLRegion)r color:(MTLClearColor)c pixelFormat:(NSUInteger)f { fail([self commandBuffer], FILL); }
/* Nothing is compressed behind the program's back, and no other order of texels is better for somebody */
- (void)invalidateCompressedTexture:(id)t {}
- (void)invalidateCompressedTexture:(id)t slice:(NSUInteger)s level:(NSUInteger)l {}
- (void)optimizeContentsForTexture:(id)t readAccessPattern:(NSInteger)p readAccessor:(NSInteger)a {}
- (void)optimizeContentsForTexture:(id)t readAccessPattern:(NSInteger)p readAccessor:(NSInteger)a slice:(NSUInteger)s level:(NSUInteger)l {}
@end

@implementation AstroG57ComputePipeline (Refusals)
- (id)functionHandleWithName:(NSString *)n { return nil; }
- (id)functionHandleWithBinaryFunction:(id)f { return nil; }
- (id)functionReflectionWithFunctionDescriptor:(id)d { return nil; }
- (id)newComputePipelineStateWithBinaryFunctions:(NSArray *)f error:(NSError **)e { return none(e, TABLES); }
@end

@implementation AstroG57RenderPipeline (Refusals)
- (id)functionHandleWithName:(NSString *)n stage:(NSUInteger)s { return nil; }
- (id)functionHandleWithBinaryFunction:(id)f stage:(NSUInteger)s { return nil; }
- (id)functionReflectionWithFunctionDescriptor:(id)d stage:(NSUInteger)s { return nil; }
- (id)reflectionForFunctionDescriptor:(id)d { return nil; }
- (id)newRenderPipelineDescriptorForSpecialization { return nil; }
- (id)newRenderPipelineStateWithBinaryFunctions:(id)f error:(NSError **)e { return none(e, TABLES); }
- (id)newVertexShaderDebugInfo { return nil; }
- (id)newFragmentShaderDebugInfo { return nil; }
@end

@implementation AstroG57Buffer (Refusals)
- (id)newTensorWithDescriptor:(id)d offset:(NSUInteger)o error:(NSError **)e { return none(e, METAL4); }
- (id)newTiledTextureWithDescriptor:(id)d offset:(NSUInteger)o bytesPerRow:(NSUInteger)r { return nil; }
- (id)newLinearTextureWithDescriptor:(id)d offset:(NSUInteger)o bytesPerRow:(NSUInteger)r bytesPerImage:(NSUInteger)i { return nil; } /* an array in a buffer */
- (id)newRemoteBufferViewForDevice:(id)d { return nil; } /* there is no second GPU */
- (id)remoteStorageBuffer { return nil; }
- (NSInteger)sparseBufferTier { return 0; }
@end

@implementation AstroG57Texture (Refusals)
- (id)newRemoteTextureViewForDevice:(id)d { return nil; }
- (id)remoteStorageTexture { return nil; }
- (NSInteger)sparseTextureTier { return 0; }
- (NSUInteger)sparseSurfaceDefaultValue { return 0; }
- (NSInteger)compressionFeedback { return 0; }
@end

@implementation AstroG57Heap (Refusals)
- (id)newAccelerationStructureWithDescriptor:(id)d { return nil; }
- (id)newAccelerationStructureWithDescriptor:(id)d offset:(NSUInteger)o { return nil; }
- (id)newAccelerationStructureWithSize:(NSUInteger)s { return nil; }
- (id)newAccelerationStructureWithSize:(NSUInteger)s offset:(NSUInteger)o { return nil; }
- (id)newAccelerationStructureWithSize:(NSUInteger)s resourceIndex:(NSUInteger)i { return nil; }
- (id)newAccelerationStructureWithSize:(NSUInteger)s offset:(NSUInteger)o resourceIndex:(NSUInteger)i { return nil; }
@end
