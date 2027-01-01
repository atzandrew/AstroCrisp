/* SPDX-License-Identifier: MIT */
/* What a program calls of Metal, for tests: the public interface, on objects of type id. Each selector once. Our own classes answer all of it, on Linux as well
 * as in macOS. For tests here; ../../metal-test has its own list, as it doesn't know our headers. */
#pragma once
#include "metal_spi.h"

typedef void (^program_handler)(id commandBuffer);
@interface NSObject (Program)
/* device */
- (NSString *)name;
- (id)newCommandQueue;
- (id)newCommandQueueWithMaxCommandBufferCount:(NSUInteger)n;
- (id)newCommandQueueWithDescriptor:(id)d;
- (id)newBufferWithLength:(NSUInteger)n options:(NSUInteger)o;
- (id)newBufferWithBytes:(const void *)b length:(NSUInteger)n options:(NSUInteger)o;
- (id)newBufferWithBytesNoCopy:(void *)b length:(NSUInteger)n options:(NSUInteger)o deallocator:(void (^)(void *, NSUInteger))d;
- (id)newTextureWithDescriptor:(id)d;
- (id)newTextureWithDescriptor:(id)d iosurface:(IOSurfaceRef)s plane:(NSUInteger)p;
- (id)newTextureViewWithPixelFormat:(NSUInteger)f;
- (id)newHeapWithDescriptor:(id)d;
- (id)newFence;
- (id)newEvent;
- (id)newSharedEvent;
- (id)newSamplerStateWithDescriptor:(id)d;
- (id)newDepthStencilStateWithDescriptor:(id)d;
- (id)newResidencySetWithDescriptor:(id)d error:(NSError **)e;
- (void *)contents;
- (uint64_t)gpuAddress;
/* queue */
- (id)commandBuffer;
- (id)commandBufferWithUnretainedReferences;
- (id)commandBufferWithDescriptor:(id)d;
- (void)addResidencySet:(id)s;
- (void)removeResidencySet:(id)s;
/* command buffer */
- (void)enqueue;
- (void)commit;
- (void)addScheduledHandler:(program_handler)b;
- (void)addCompletedHandler:(program_handler)b;
- (void)waitUntilScheduled;
- (void)waitUntilCompleted;
- (NSUInteger)status;
- (NSError *)error;
- (CFTimeInterval)GPUStartTime;
- (CFTimeInterval)GPUEndTime;
- (CFTimeInterval)kernelStartTime;
- (CFTimeInterval)kernelEndTime;
- (void)encodeSignalEvent:(id)e value:(uint64_t)v;
- (void)encodeWaitForEvent:(id)e value:(uint64_t)v;
- (void)useResidencySet:(id)s;
- (id)computeCommandEncoder;
- (id)computeCommandEncoderWithDispatchType:(NSUInteger)t;
- (id)blitCommandEncoder;
- (id)renderCommandEncoderWithDescriptor:(id)d;
- (id)parallelRenderCommandEncoderWithDescriptor:(id)d;
- (id)renderCommandEncoder;
- (void)endEncoding;
- (void)updateFence:(id)f;
- (void)waitForFence:(id)f;
/* shared event */
- (void)setSignaledValue:(uint64_t)v;
- (BOOL)waitUntilSignaledValue:(uint64_t)v timeoutMS:(uint64_t)ms;
- (void)notifyListener:(id)l atValue:(uint64_t)v block:(void (^)(id, uint64_t))b;
- (id)newSharedEventHandle;
- (uint32_t)eventPort;
@end
