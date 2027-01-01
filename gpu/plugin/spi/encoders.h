/* SPDX-License-Identifier: MIT */
/* What encoders/ needs of Metal beyond metal_spi.h */
#pragma once
#include "metal_spi.h"

@protocol MTLCommandEncoder
@end
@protocol MTLComputeCommandEncoder <MTLCommandEncoder>
@end
@protocol MTLComputeCommandEncoderSPI <MTLComputeCommandEncoder>
@end

enum { MTLDispatchTypeSerial, MTLDispatchTypeConcurrent };

@interface MTLComputePassDescriptor : NSObject
- (NSUInteger)dispatchType;
@end

@protocol MTLRenderCommandEncoder <MTLCommandEncoder>
@end
@protocol MTLRenderCommandEncoderSPI <MTLRenderCommandEncoder>
@end
@protocol MTLParallelRenderCommandEncoder <MTLCommandEncoder>
@end
@protocol MTLParallelRenderCommandEncoderSPI <MTLParallelRenderCommandEncoder>
@end
@protocol MTLDepthStencilState
@end
@protocol MTLDepthStencilStateSPI <MTLDepthStencilState>
@end

enum { MTLRenderStageVertex = 1, MTLRenderStageFragment = 2 };
enum { MTLCullModeNone, MTLCullModeFront, MTLCullModeBack };
enum { MTLWindingClockwise, MTLWindingCounterClockwise };
enum { MTLTriangleFillModeFill, MTLTriangleFillModeLines };
enum { MTLDepthClipModeClip, MTLDepthClipModeClamp };
enum { MTLMultisampleDepthResolveFilterSample0, MTLMultisampleDepthResolveFilterMin, MTLMultisampleDepthResolveFilterMax };
enum { MTLVisibilityResultTypeReset, MTLVisibilityResultTypeAccumulate };

@interface MTLRenderPassAttachmentDescriptor : NSObject
- (id)texture;
- (NSUInteger)level;
- (NSUInteger)slice;
- (NSUInteger)depthPlane;
- (id)resolveTexture;
- (NSUInteger)resolveLevel;
- (NSUInteger)resolveSlice;
- (NSUInteger)resolveDepthPlane;
- (NSUInteger)loadAction;
- (NSUInteger)storeAction;
@end
@interface MTLRenderPassColorAttachmentDescriptor : MTLRenderPassAttachmentDescriptor
- (MTLClearColor)clearColor;
@end
@interface MTLRenderPassDepthAttachmentDescriptor : MTLRenderPassAttachmentDescriptor
- (double)clearDepth;
- (NSUInteger)depthResolveFilter;
@end
@interface MTLRenderPassStencilAttachmentDescriptor : MTLRenderPassAttachmentDescriptor
- (uint32_t)clearStencil;
- (NSUInteger)stencilResolveFilter;
@end
@interface MTLRenderPassDescriptor : NSObject
- (id)colorAttachments;
- (MTLRenderPassDepthAttachmentDescriptor *)depthAttachment;
- (MTLRenderPassStencilAttachmentDescriptor *)stencilAttachment;
- (id)visibilityResultBuffer;
- (NSInteger)visibilityResultType;
- (NSUInteger)renderTargetArrayLength;
- (NSUInteger)renderTargetWidth;
- (NSUInteger)renderTargetHeight;
- (NSUInteger)defaultRasterSampleCount;
- (id)rasterizationRateMap;
- (NSUInteger)getSamplePositions:(MTLSamplePosition *)p count:(NSUInteger)n;
@end
@interface MTLStencilDescriptor : NSObject
- (NSUInteger)stencilCompareFunction;
- (NSUInteger)stencilFailureOperation;
- (NSUInteger)depthFailureOperation;
- (NSUInteger)depthStencilPassOperation;
- (uint32_t)readMask;
- (uint32_t)writeMask;
@end
@interface MTLDepthStencilDescriptor : NSObject
- (NSUInteger)depthCompareFunction;
- (BOOL)isDepthWriteEnabled;
- (MTLStencilDescriptor *)frontFaceStencil;
- (MTLStencilDescriptor *)backFaceStencil;
@end

@interface _MTLDepthStencilState (Encoders)
- (id)initWithDevice:(id)d depthStencilDescriptor:(id)e;
@end
@interface _MTLParallelRenderCommandEncoder (Encoders)
- (id)initWithCommandBuffer:(id)b renderPassDescriptor:(id)d;
- (void)endEncoding;
@end
