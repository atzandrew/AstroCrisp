/* SPDX-License-Identifier: MIT */
/* What resources/ needs of macOS beyond metal_spi.h */
#pragma once
#include "metal_spi.h"

@protocol MTLResource
@end
@protocol MTLResourceSPI <MTLResource>
@end
@protocol MTLBuffer <MTLResource>
@end
@protocol MTLBufferSPI <MTLResourceSPI, MTLBuffer>
@end
@protocol MTLTexture <MTLResource>
@end
@protocol MTLTextureSPI <MTLTexture, MTLResourceSPI>
@end
@protocol MTLHeap
@end
@protocol MTLHeapSPI <MTLHeap>
@end
@protocol MTLResidencySet
@end
@protocol MTLResidencySetSPI <MTLResidencySet>
@end

/* IOSurface.framework, CoreFoundation, libdispatch, the blocks runtime */
void *CFRetain(const void *o);
void CFRelease(const void *o);
uint32_t IOSurfaceGetID(IOSurfaceRef s);
size_t IOSurfaceGetAllocSize(IOSurfaceRef s);
size_t IOSurfaceGetPlaneCount(IOSurfaceRef s);
size_t IOSurfaceGetWidth(IOSurfaceRef s);
size_t IOSurfaceGetHeight(IOSurfaceRef s);
size_t IOSurfaceGetBytesPerRow(IOSurfaceRef s);
size_t IOSurfaceGetWidthOfPlane(IOSurfaceRef s, size_t p);
size_t IOSurfaceGetHeightOfPlane(IOSurfaceRef s, size_t p);
size_t IOSurfaceGetBytesPerRowOfPlane(IOSurfaceRef s, size_t p);
void *IOSurfaceGetBaseAddress(IOSurfaceRef s);
void *IOSurfaceGetBaseAddressOfPlane(IOSurfaceRef s, size_t p);
uint32_t IOSurfaceGetPixelFormat(IOSurfaceRef s);
dispatch_queue_t dispatch_get_global_queue(long priority, unsigned long flags);
void dispatch_async_f(dispatch_queue_t q, void *context, dispatch_function_t f);
void *_Block_copy(const void *b);
void _Block_release(const void *b);

/* <objc/runtime.h> */
Class objc_getClass(const char *name);

/* ---- what descriptors say ---- */

@interface NSObject (AstroResourceDescriptors)
- (NSUInteger)resourceOptions;
- (NSUInteger)textureType;
- (NSUInteger)pixelFormat;
- (NSUInteger)width;
- (NSUInteger)height;
- (NSUInteger)depth;
- (NSUInteger)mipmapLevelCount;
- (NSUInteger)sampleCount;
- (NSUInteger)arrayLength;
- (NSUInteger)usage;
- (BOOL)allowGPUOptimizedContents;
- (MTLTextureSwizzleChannels)swizzle;
- (NSRange)levelRange;
- (NSRange)sliceRange;
- (float)minLOD;
- (NSUInteger)size;
- (NSInteger)type;
- (NSUInteger)initialCapacity;
- (void *)contents;
- (BOOL)noCopy;
- (void (^)(void *, NSUInteger))deallocator;
- (IOSurfaceRef)iosurface;
- (NSUInteger)minFilter;
- (NSUInteger)magFilter;
- (NSUInteger)mipFilter;
- (NSUInteger)maxAnisotropy;
- (NSUInteger)sAddressMode;
- (NSUInteger)tAddressMode;
- (NSUInteger)rAddressMode;
- (NSUInteger)borderColor;
- (NSUInteger)reductionMode;
- (BOOL)normalizedCoordinates;
- (float)lodMinClamp;
- (float)lodMaxClamp;
- (float)lodBias;
- (NSUInteger)compareFunction;
- (NSUInteger)allocatedSize;
@end

/* ---- what Metal knows of an argument buffer's type ---- */

enum { /* MTLDataType */
    MTLDataTypeStruct = 1, MTLDataTypeArray = 2, MTLDataTypeTexture = 58, MTLDataTypeSampler = 59, MTLDataTypePointer = 60
};
@interface NSObject (AstroArgumentTypes)
- (NSArray *)members;              /* of a struct */
- (NSUInteger)offset;              /* of a member, and the next four */
- (NSUInteger)dataType;
- (NSUInteger)argumentIndex;       /* counted from the beginning of its struct */
- (id)structType;
- (id)arrayType;
- (NSUInteger)arrayLength;         /* of an array, and the next five */
- (NSUInteger)elementType;
- (NSUInteger)stride;
- (NSUInteger)argumentIndexStride;
- (id)elementStructType;
- (id)elementArrayType;
@end

/* ---- base classes ---- */

@interface _MTLSamplerState (AstroResources)
- (id)initWithDevice:(id)d samplerDescriptor:(id)s;
@end
@interface _MTLIndirectArgumentBufferLayout : NSObject
- (void)setStructType:(id)t withDevice:(id)d;
@end
@interface _MTLIndirectArgumentEncoder : _MTLObjectWithLabel
- (id)initWithLayout:(id)l device:(id)d;
- (id)layout;
@end
@interface MTLSharedTextureHandle : NSObject
- (id)initWithIOSurface:(IOSurfaceRef)s label:(NSString *)l;
@end
