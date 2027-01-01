/* SPDX-License-Identifier: MIT */
/* What device.m needs of macOS beyond metal_spi.h */
#pragma once
#include "metal_spi.h"

@protocol MTLDevice
@end
@protocol MTLDeviceSPI <MTLDevice>
@end

@interface MTLArchitecture : NSObject
- (id)initWithCPUType:(int)t cpuSubtype:(int)s;
- (NSString *)name;
@end

/* The numbers that Metal reads by pointer: 64 of 4 bytes, two of them floats, and one of 8 */
struct astro_metal_limits { uint32_t n[64]; uint64_t m; };
@interface _MTLDevice (Limits)
- (void)initLimits;
- (struct astro_metal_limits *)limits;
@end

id objc_loadWeak(id *from);
id objc_storeWeak(id *to, id object);
void objc_destroyWeak(id *at);

/* IOKit: a service is a mach port */
int IOObjectRetain(uint32_t object);
int IOObjectRelease(uint32_t object);
int IORegistryEntryGetRegistryEntryID(uint32_t entry, uint64_t *id);

const char *getprogname(void);
enum { ASTRO_USER_CACHE_DIR = 65538 }; /* _CS_DARWIN_USER_CACHE_DIR of confstr(): of a sandboxed program, a folder in its container */
#ifdef __APPLE__
#define ASTRO_UPTIME CLOCK_UPTIME_RAW
#else
#define ASTRO_UPTIME CLOCK_MONOTONIC
#endif
