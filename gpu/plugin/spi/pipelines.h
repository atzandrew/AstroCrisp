/* SPDX-License-Identifier: MIT */
/* What pipelines/ needs of macOS beyond metal_spi.h */
#pragma once
#include "metal_spi.h"

@protocol MTLComputePipelineState
@end
@protocol MTLComputePipelineStateSPI <MTLComputePipelineState>
@end
@protocol MTLRenderPipelineState
@end
@protocol MTLRenderPipelineStateSPI <MTLRenderPipelineState>
@end

/* libdispatch, the blocks runtime, the Objective-C runtime */
dispatch_data_t dispatch_data_create(const void *bytes, size_t n, dispatch_queue_t q, dispatch_block_t gone); /* 'gone' NULL: a copy */
dispatch_queue_t dispatch_get_global_queue(long priority, unsigned long flags);
void dispatch_async_f(dispatch_queue_t q, void *context, dispatch_function_t f);
void dispatch_release(void *o);
void *_Block_copy(const void *b);
void _Block_release(const void *b);
Class objc_getClass(const char *name);
void *objc_autoreleasePoolPush(void);
void objc_autoreleasePoolPop(void *p);

enum { MTLFunctionTypeVertex = 1, MTLFunctionTypeFragment = 2, MTLFunctionTypeKernel = 3 };
enum { /* MTLPipelineOption */
    MTLPipelineOptionBindingInfo = 1, MTLPipelineOptionBufferTypeInfo = 2, MTLPipelineOptionFailOnBinaryArchiveMiss = 4,
    ASTRO_OPTION_STITCHING = 0x20000000 /* of a stitchable function: its arguments and what it returns */
};
enum { MTLLibraryErrorUnsupported = 1, MTLLibraryErrorInternal = 2, MTLLibraryErrorCompileFailure = 3 };

/* ---- functions, and what the descriptors of pipelines say ---- */

@interface NSObject (AstroFunctions)
- (NSString *)name;
- (NSUInteger)functionType;
- (NSUInteger)patchType;   /* not 0: behind a tessellator */
- (NSData *)bitcodeData;   /* AIR, with the constants of a specialized function applied */
- (NSData *)reflectionData; /* of its library, or nil */
@end
@interface NSObject (AstroPipelineDescriptors)
- (BOOL)validateWithDevice:(id)d error:(NSError **)e;
/* compute */
- (id)computeFunction;
- (NSUInteger)maxTotalThreadsPerThreadgroup;
- (MTLSize)requiredThreadsPerThreadgroup;
- (id)stageInputDescriptor;
- (id)linkedFunctions;
- (NSArray *)preloadedLibraries;
- (NSInteger)forwardProgressUsage;
- (dispatch_data_t)newSerializedComputeDataWithFlags:(NSUInteger)f options:(NSUInteger)o;
/* linked functions */
- (NSArray *)functions;
- (NSArray *)privateFunctions;
- (NSArray *)binaryFunctions;
/* vertex and stage input */
- (id)attributes;
- (id)layouts;
- (id)objectAtIndexedSubscript:(NSUInteger)i;
- (NSUInteger)format;
- (NSUInteger)offset;
- (NSUInteger)bufferIndex;
- (NSUInteger)stride;
- (NSUInteger)stepFunction;
- (NSUInteger)stepRate;
- (NSUInteger)indexType;
- (NSUInteger)indexBufferIndex;
/* drawing */
- (id)vertexFunction;
- (id)fragmentFunction;
- (id)vertexDescriptor;
- (id)vertexLinkedFunctions;
- (id)fragmentLinkedFunctions;
- (NSArray *)vertexPreloadedLibraries;
- (NSArray *)fragmentPreloadedLibraries;
- (NSUInteger)rasterSampleCount;
- (NSUInteger)maxVertexAmplificationCount;
- (BOOL)isAlphaToCoverageEnabled;
- (BOOL)isAlphaToOneEnabled;
- (BOOL)isRasterizationEnabled;
- (BOOL)isLogicOperationEnabled;
- (BOOL)isAlphaTestEnabled;
- (BOOL)isTwoSideEnabled;
- (BOOL)isPointCoordLowerLeft;
- (BOOL)isDepthStencilWriteDisabled;
- (id)colorAttachments;
- (NSUInteger)depthAttachmentPixelFormat;
- (NSUInteger)stencilAttachmentPixelFormat;
- (dispatch_data_t)newSerializedVertexDataWithFlags:(NSUInteger)f options:(NSUInteger)o error:(NSError **)e;
/* a target */
- (NSUInteger)pixelFormat;
- (BOOL)isBlendingEnabled;
- (NSUInteger)sourceRGBBlendFactor;
- (NSUInteger)destinationRGBBlendFactor;
- (NSUInteger)rgbBlendOperation;
- (NSUInteger)sourceAlphaBlendFactor;
- (NSUInteger)destinationAlphaBlendFactor;
- (NSUInteger)alphaBlendOperation;
- (NSUInteger)writeMask;
@end

typedef struct { uint32_t hits, misses; } AstroCacheStats;
/* What our compiler object answers in place of Metal's MTLCompiler: 'status' 0 is good */
typedef void (^astro_reflected)(NSUInteger status, dispatch_data_t data, NSString *error);
typedef void (^astro_made)(id pipeline, id reflection, NSError *error);

/* ---- base classes ---- */

@interface _MTLComputePipelineState (AstroPipelines)
- (id)initWithDevice:(id)d pipelineStateDescriptor:(id)e;
@end
@interface _MTLRenderPipelineState (AstroPipelines)
- (id)initWithDevice:(id)d pipelineStateDescriptor:(id)e;
@end
@interface MTLComputePipelineReflection : NSObject /* +alloc gives Metal's own class below it */
@end
@interface MTLRenderPipelineReflection : NSObject
@end
/* 'flags' is a struct of bits, none of which we set */
@interface NSObject (AstroPipelineReflection)
- (id)initWithSerializedData:(dispatch_data_t)k serializedStageInputDescriptor:(dispatch_data_t)s device:(id)d options:(NSUInteger)o flags:(uint64_t)f;
- (id)initWithVertexData:(dispatch_data_t)v fragmentData:(dispatch_data_t)f serializedVertexDescriptor:(dispatch_data_t)s device:(id)d options:(NSUInteger)o flags:(uint64_t)g;
@end
