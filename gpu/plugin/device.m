/* SPDX-License-Identifier: MIT */
/* The device: opens the kernel driver and the parts of the plug-in, and says who it is. What it can do is in g57_claims.c, and the makers of everything else are
 * categories in the other parts. */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "g57_claims.h"
#include "g57m_objc.h"
#include "spi/device.h"

@interface AstroG57Architecture : MTLArchitecture
@end
@implementation AstroG57Architecture
- (NSString *)name { return @"mali-g57-v9"; }
@end

/* A folder for compiled shaders, for each program one. A driver's own code goes there, so nobody else may write in it. False: there is none, and nothing is kept */
static bool cache_folder(char *to, size_t size) {
    size_t n = confstr(ASTRO_USER_CACHE_DIR, to, size);
    if (!n || n >= size) return false;
    const char *const parts[] = {"/AstroG57Metal", "/", getprogname()};
    for (unsigned i = 0; i < 3; i++) {
        if (!parts[i] || strlcat(to, parts[i], size) >= size) return false;
        if (i != 1 && mkdir(to, 0700) && access(to, W_OK)) return false;
    }
    return true;
}

@interface AstroG57Device () <MTLDeviceSPI> {
    uint32_t service; /* io_service_t, with a reference */
    uint64_t registry;
    id wrapper;       /* weak: a debug layer around this device, which has it itself */
    id accelerator;   /* Metal's object for the service */
    AstroG57Architecture *architecture;
    unsigned parts;   /* open so far */
    BOOL assertions;
}
@end

@implementation AstroG57Device

/* nil: there is no device for this program, and Metal goes on without it */
- (id)initWithAcceleratorPort:(uint32_t)port {
    if (!(self = [super init])) return nil;
    g57.object = self;
    if (port && !IOObjectRetain(port)) service = port, IORegistryEntryGetRegistryEntryID(port, &registry);
    architecture = [[AstroG57Architecture alloc] initWithCPUType:0 cpuSubtype:0];
    char folder[1024];
    const bool cache = cache_folder(folder, sizeof(folder));
    if (g57k_open(port, G57_DRAW, &g57.kernel) == G57K_OK && (g57.info = g57k_info(g57.kernel)) && ++parts && g57m_memory_open(&g57, 0) && ++parts &&
        g57m_order_open(&g57) && ++parts && g57m_encoding_open(&g57) && ++parts && g57m_pipelines_open(&g57, cache ? folder : NULL) && ++parts)
        return self;
    [self release];
    return nil;
}

- (void)dealloc {
    if (parts > 4) g57m_pipelines_close(&g57);
    if (parts > 3) g57m_encoding_close(&g57);
    if (parts > 2) g57m_order_close(&g57);
    if (parts > 1) g57m_memory_close(&g57);
    if (g57.kernel) g57k_close(g57.kernel);
    if (service) IOObjectRelease(service);
    objc_destroyWeak(&wrapper);
    [accelerator release], [architecture release];
    [super dealloc];
}

/* ---- who it is ---- */

- (NSString *)name { return @"Mali-G57"; }
- (NSString *)vendorName { return @"ARM"; }
- (NSString *)familyName { return @"Mali-G57"; }
- (NSString *)productName { return @"Mali-G57"; }
- (id)architecture { return architecture; }
- (uint32_t)acceleratorPort { return service; }
- (uint64_t)registryID { return registry; } /* the same for every program, or none could find the other's device */

/* Metal finds a device by its service and wants the outermost one: a debug layer, if there is one */
- (void)_setAcceleratorService:(id)s { [s retain], [accelerator release], accelerator = s; }
- (void)_setDeviceWrapper:(id)w { objc_storeWeak(&wrapper, w); }
- (id)_deviceWrapper {
    const id w = objc_loadWeak(&wrapper);
    return w ? [w _deviceWrapper] : self;
}

/* ---- what it can do: g57_flags.def and g57_claims.c ---- */

#pragma push_macro("YES")
#pragma push_macro("NO")
#undef YES
#undef NO
#define FACT(name) - (BOOL)name { return 1; }
#define YES(name, test) - (BOOL)name { return 1; }
#define LATER(name, test) - (BOOL)name { return 0; }
#define NO(name) - (BOOL)name { return 0; }
#include "g57_flags.def"
#undef FACT
#undef LATER
#pragma pop_macro("YES")
#pragma pop_macro("NO")

- (BOOL)supportsFamily:(NSInteger)family { return g57_family(family); }
/* The older way to ask, by sets that were made for Apple's and Intel's GPUs */
- (BOOL)supportsFeatureSet:(NSUInteger)set { return NO; }
- (BOOL)deviceSupportsFeatureSet:(NSUInteger)set { return NO; }
- (BOOL)deviceOrFeatureProfileSupportsFeatureSet:(NSUInteger)set { return NO; }
/* A private number by which Metal chooses among the versions of a compiled shader, and what it assumes where we don't say. This one stands for a GPU that isn't
 * Apple's; all the smaller ones are Apple's own, with limits for their tiles that are not ours */
- (NSUInteger)featureProfile { return 10001; }

/* Metal writes what it assumes of such a GPU, and all its other questions read from there */
- (void)initLimits {
    [super initLimits];
    _Static_assert(sizeof(struct g57_limits) == sizeof(struct astro_metal_limits), "Metal's numbers");
    *(struct g57_limits *)[self limits] = g57_limits(g57.info);
}
- (NSUInteger)maxBufferLength { return g57.info->largest_memory; }
- (NSUInteger)recommendedMaxWorkingSetSize { return g57.info->memory_limit; }
- (NSUInteger)commandQueueLimit { return G57_UNFINISHED_ALL / G57_UNFINISHED; } /* the kernel's, for one program */
- (NSUInteger)sharedMemorySize { return g57.info->memory_limit; }
- (NSUInteger)dedicatedMemorySize { return 0; }
- (MTLSize)maxThreadsPerThreadgroup { return (MTLSize){G57_GROUP_THREADS, G57_GROUP_THREADS, G57_GROUP_THREADS}; }
- (NSUInteger)maxThreadgroupMemoryLength { return G57_GROUP_MEMORY; }
- (NSUInteger)minimumTextureBufferAlignmentForPixelFormat:(NSUInteger)format { return G57_LINEAR_ALIGN; }
- (NSUInteger)singleFPConfig { return G57_FLOATS; }
- (NSUInteger)halfFPConfig { return G57_FLOATS; }
- (NSUInteger)doubleFPConfig { return 0; }

- (NSUInteger)argumentBuffersSupport { return [self supportsArgumentBuffersTier2]; }
- (NSUInteger)readWriteTextureSupport { return [self supportsReadWriteTextureArguments] ? [self supportsReadWriteTextureArgumentsTier2] ? 2 : 1 : 0; }
- (NSUInteger)sparseTexturesSupport { return 0; }
- (NSUInteger)sparseTileSizeInBytes { return 0; }
- (NSUInteger)sparseTileSizeInBytesForSparsePageSize:(NSInteger)size { return 0; }

- (BOOL)supportsSampleCount:(NSUInteger)n { return n == 1 || n == 4; }
- (void)getDefaultSamplePositions:(MTLSamplePosition *)to count:(NSUInteger)n { if (to && n <= 4) g57_sample_positions((unsigned)n, (float (*)[2])to); }
- (BOOL)supportsVertexAmplificationCount:(NSUInteger)n { return n == 1; }
- (BOOL)supportsRasterizationRateMapWithLayerCount:(NSUInteger)n { return NO; }

/* One GPU, built in, without others beside it */
- (NSUInteger)location { return 0; }
- (NSUInteger)locationNumber { return 0; }
- (uint64_t)maxTransferRate { return 0; }
- (uint64_t)peerGroupID { return 0; }
- (uint32_t)peerIndex { return 0; }
- (uint32_t)peerCount { return 0; }

/* ---- counters and time ---- */

- (NSArray *)counterSets { return nil; }
- (BOOL)supportsCounterSampling:(NSUInteger)point { return NO; }
/* The kernel tells when a job ran by the system's clock, so the two are one */
- (void)sampleTimestamps:(uint64_t *)cpu gpuTimestamp:(uint64_t *)gpu {
    struct timespec t;
    clock_gettime(ASTRO_UPTIME, &t);
    *cpu = *gpu = (uint64_t)t.tv_sec * 1000000000 + (uint64_t)t.tv_nsec;
}
- (uint64_t)queryTimestampFrequency { return 1000000000; }

- (BOOL)metalAssertionsEnabled { return assertions; }
- (void)setMetalAssertionsEnabled:(BOOL)on { assertions = on; }
@end
