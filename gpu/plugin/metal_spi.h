/* SPDX-License-Identifier: MIT */
/* The names and types of macOS that all parts of the plug-in use, written down by hand: it is compiled on Linux, without Apple's headers. Only what we use is
 * here. What a single part needs beyond that is in spi/PART.h, as categories and further classes.
 *
 * No instance variables of Apple's classes: nothing may reach into them, and the Objective-C runtime moves ours behind theirs when a class is loaded. */
#pragma once
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef nil
#define nil ((id)0)
#endif
#ifndef Nil
#define Nil ((Class)0)
#endif
typedef unsigned long NSUInteger;
typedef long NSInteger;
typedef double NSTimeInterval, CFTimeInterval;
typedef _Bool BOOL; /* as on arm64 */
#define YES ((BOOL)1)
#define NO ((BOOL)0)
typedef struct { NSUInteger location, length; } NSRange;
typedef struct __IOSurface *IOSurfaceRef;
typedef struct dispatch_queue_s *dispatch_queue_t;
typedef struct dispatch_data_s *dispatch_data_t;
typedef void (^dispatch_block_t)(void);
typedef void (*dispatch_function_t)(void *);

@class NSString, NSError, NSArray, NSDictionary, NSURL, NSData;

/* With its variable: clang takes the size of this one class as it is declared, and would lay the first variable of a class below it over it */
__attribute__((objc_root_class)) @interface NSObject {
    Class isa;
}
+ (id)alloc;
+ (id)new;
+ (Class)class;
- (id)init;
- (id)retain;
- (oneway void)release;
- (id)autorelease;
- (void)dealloc;
- (Class)class;
- (BOOL)isKindOfClass:(Class)c;
- (BOOL)respondsToSelector:(SEL)s;
- (BOOL)isEqual:(id)o;
- (NSUInteger)hash;
- (NSString *)description;
- (id)copy;
@end
@interface NSString : NSObject
+ (id)stringWithUTF8String:(const char *)s;
+ (id)stringWithFormat:(NSString *)f, ...;
- (const char *)UTF8String;
- (NSUInteger)length;
@end
@interface NSArray : NSObject
+ (id)array;
+ (id)arrayWithObjects:(const id *)o count:(NSUInteger)n;
- (NSUInteger)count;
- (id)objectAtIndex:(NSUInteger)i;
- (id)objectAtIndexedSubscript:(NSUInteger)i;
@end
@interface NSMutableArray : NSArray
- (void)addObject:(id)o;
- (void)removeAllObjects;
@end
@interface NSDictionary : NSObject
+ (id)dictionaryWithObjects:(const id *)o forKeys:(const id *)k count:(NSUInteger)n;
- (id)objectForKey:(id)k;
- (NSUInteger)count;
@end
@interface NSNumber : NSObject
+ (id)numberWithUnsignedLongLong:(unsigned long long)n;
- (unsigned long long)unsignedLongLongValue;
@end
@interface NSData : NSObject
- (const void *)bytes;
- (NSUInteger)length;
@end
@interface NSError : NSObject
+ (id)errorWithDomain:(NSString *)d code:(NSInteger)c userInfo:(NSDictionary *)i;
- (NSInteger)code;
- (NSString *)localizedDescription;
@end

typedef struct { NSUInteger width, height, depth; } MTLSize;
typedef struct { NSUInteger x, y, z; } MTLOrigin;
typedef struct { MTLOrigin origin; MTLSize size; } MTLRegion;
typedef struct { NSUInteger size, align; } MTLSizeAndAlign;
typedef struct { uint64_t _impl; } MTLResourceID;
typedef struct { double red, green, blue, alpha; } MTLClearColor;
typedef struct { double originX, originY, width, height, znear, zfar; } MTLViewport;
typedef struct { NSUInteger x, y, width, height; } MTLScissorRect;
typedef struct { float x, y; } MTLSamplePosition;
typedef struct { uint8_t red, green, blue, alpha; } MTLTextureSwizzleChannels;

enum { MTLStorageModeShared, MTLStorageModeManaged, MTLStorageModePrivate, MTLStorageModeMemoryless };
enum { MTLHazardTrackingModeDefault, MTLHazardTrackingModeUntracked, MTLHazardTrackingModeTracked };
enum { MTLCPUCacheModeDefaultCache, MTLCPUCacheModeWriteCombined };
enum { MTLResourceUsageRead = 1, MTLResourceUsageWrite = 2, MTLResourceUsageSample = 4 };
enum { MTLTextureUsageShaderRead = 1, MTLTextureUsageShaderWrite = 2, MTLTextureUsageRenderTarget = 4, MTLTextureUsagePixelFormatView = 16 };
enum { MTLTextureType1D, MTLTextureType1DArray, MTLTextureType2D, MTLTextureType2DArray, MTLTextureType2DMultisample, MTLTextureTypeCube, MTLTextureTypeCubeArray,
       MTLTextureType3D, MTLTextureType2DMultisampleArray, MTLTextureTypeTextureBuffer };
/* MTLResourceOptions: the cache mode in bits 0-3, the storage mode in 4-7, hazard tracking in 8-9 */
#define ASTRO_CACHE_MODE(options) ((options) & 15)
#define ASTRO_STORAGE_MODE(options) ((options) >> 4 & 15)
#define ASTRO_TRACKING(options) ((options) >> 8 & 3)

/* ---- Metal's own base classes for drivers ---- */

@interface _MTLObjectWithLabel : NSObject
- (NSString *)label;
- (void)setLabel:(NSString *)l;
@end
@interface _MTLAllocation : _MTLObjectWithLabel
@end
@interface _MTLResource : _MTLAllocation
@end
@interface _MTLHeap : _MTLAllocation
- (id)initWithType:(NSInteger)t options:(NSUInteger)o;
@end
@interface _MTLDevice : NSObject
- (id)initWithAcceleratorPort:(uint32_t)port;
@end
@interface _MTLCommandQueue : _MTLObjectWithLabel
- (id)initWithDevice:(id)d descriptor:(id)e;
- (NSUInteger)maxCommandBufferCount;
- (void)submitCommandBuffers:(id *)b count:(NSUInteger)n;
- (void)commandBufferDidComplete:(id)b startTime:(uint64_t)from completionTime:(uint64_t)to error:(NSError *)e;
@end
@interface _MTLCommandBuffer : _MTLObjectWithLabel
- (id)initWithQueue:(id)q retainedReferences:(BOOL)r;
- (id)commandQueue;
- (BOOL)retainedReferences;
- (void)didScheduleWithStartTime:(uint64_t)from endTime:(uint64_t)to error:(NSError *)e;
@end
@interface _MTLCommandEncoder : _MTLObjectWithLabel
- (id)initWithCommandBuffer:(id)b;
- (id)commandBuffer;
- (id)device;
- (void)endEncoding;
@end
@interface _MTLParallelRenderCommandEncoder : _MTLObjectWithLabel
@end
@interface _MTLFence : _MTLObjectWithLabel
@end
@interface _MTLSharedEvent : NSObject
- (uint64_t)signaledValue;
@end
@interface _MTLRenderPipelineState : _MTLAllocation
@end
@interface _MTLComputePipelineState : _MTLAllocation
@end
@interface _MTLSamplerState : NSObject
@end
@interface _MTLDepthStencilState : NSObject
@end

