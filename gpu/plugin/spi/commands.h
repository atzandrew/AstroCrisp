/* SPDX-License-Identifier: MIT */
/* What commands/ needs from the system beyond metal_spi.h. The first half also for plain C. */
#pragma once
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __APPLE__
#include <pthread/qos.h>
#else /* the tests' stand-in has the same */
enum { QOS_CLASS_USER_INTERACTIVE = 0x21 };
int pthread_attr_set_qos_class_np(pthread_attr_t *a, unsigned qos, int relative);
#endif

#ifdef __OBJC__
#include "../metal_spi.h"

/* <dispatch/dispatch.h>, <mach/mach_time.h> */
typedef struct dispatch_queue_attr_s *dispatch_queue_attr_t;
dispatch_queue_attr_t dispatch_queue_attr_make_with_qos_class(dispatch_queue_attr_t a, unsigned qos, int relative);
dispatch_queue_t dispatch_queue_create(const char *label, dispatch_queue_attr_t a);
void dispatch_async_f(dispatch_queue_t q, void *context, dispatch_function_t f);
void dispatch_set_target_queue(dispatch_queue_t q, dispatch_queue_t target);
void dispatch_release(void *o);
struct mach_timebase_info { uint32_t numer, denom; };
int mach_timebase_info(struct mach_timebase_info *i);
uint64_t mach_absolute_time(void);

/* <objc/runtime.h> */
id objc_getAssociatedObject(id o, const void *key);
void objc_setAssociatedObject(id o, const void *key, id value, uintptr_t policy);
enum { ASTRO_ASSOCIATION_RETAIN = 01401 };

extern NSString *const NSLocalizedDescriptionKey, *const NSUnderlyingErrorKey;
extern NSString *const MTLCommandBufferErrorDomain, *const MTLLibraryErrorDomain;
enum { /* MTLCommandBufferError */
    MTLCommandBufferErrorInternal = 1, MTLCommandBufferErrorTimeout = 2, MTLCommandBufferErrorPageFault = 3, MTLCommandBufferErrorOutOfMemory = 8,
    MTLCommandBufferErrorInvalidResource = 9, MTLCommandBufferErrorDeviceRemoved = 11
};

@interface _MTLCommandQueue (AstroCommands)
- (dispatch_queue_t)completionQueue;
- (BOOL)disableCrossQueueHazardTracking;
@end
@interface _MTLCommandBuffer (AstroCommands)
- (void)commit;
@end
@interface _MTLSharedEvent (AstroCommands) /* of its base, IOSurface's event */
- (uint32_t)eventPort;
- (void)setSignaledValue:(uint64_t)v;
@end
#endif
