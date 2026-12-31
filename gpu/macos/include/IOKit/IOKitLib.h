/* What Malum's drm layer and ours need of Apple's IOKit, declared from its public documentation */
#pragma once
#include <mach/mach.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef kern_return_t IOReturn;
typedef mach_port_t io_object_t, io_service_t, io_connect_t;
typedef struct __CFDictionary *CFMutableDictionaryRef;
typedef const struct __CFDictionary *CFDictionaryRef;
#define kIOReturnSuccess 0
#define kIOReturnError ((IOReturn)0xe00002bc)
#define kIOReturnNoMemory ((IOReturn)0xe00002bd)
#define kIOReturnNotPrivileged ((IOReturn)0xe00002c1)
#define kIOReturnBadArgument ((IOReturn)0xe00002c2)
#define kIOReturnUnsupported ((IOReturn)0xe00002c7)
#define kIOReturnIOError ((IOReturn)0xe00002ca)
#define kIOReturnBusy ((IOReturn)0xe00002d5)
#define kIOReturnTimeout ((IOReturn)0xe00002d6)
#define kIOReturnNotPermitted ((IOReturn)0xe00002e2)
#define kIOReturnAborted ((IOReturn)0xe00002eb)
#define kIOReturnNotFound ((IOReturn)0xe00002f0)
#define kIOMapAnywhere 1u
CFMutableDictionaryRef IOServiceMatching(const char *name);
io_service_t IOServiceGetMatchingService(mach_port_t port, CFDictionaryRef matching);
kern_return_t IOServiceOpen(io_service_t service, task_port_t task, uint32_t type, io_connect_t *connect);
kern_return_t IOServiceClose(io_connect_t connect);
kern_return_t IOObjectRelease(io_object_t object);
kern_return_t IOConnectCallMethod(mach_port_t c, uint32_t selector, const uint64_t *in, uint32_t in_count, const void *in_struct,
                                  size_t in_size, uint64_t *out, uint32_t *out_count, void *out_struct, size_t *out_size);
kern_return_t IOConnectCallScalarMethod(mach_port_t c, uint32_t selector, const uint64_t *in, uint32_t in_count, uint64_t *out, uint32_t *out_count);
kern_return_t IOConnectCallStructMethod(mach_port_t c, uint32_t selector, const void *in, size_t in_size, void *out, size_t *out_size);
kern_return_t IOConnectMapMemory64(io_connect_t c, uint32_t type, task_port_t task, mach_vm_address_t *at, mach_vm_size_t *size, uint32_t options);
kern_return_t IOConnectUnmapMemory64(io_connect_t c, uint32_t type, task_port_t task, mach_vm_address_t at);
#ifdef __cplusplus
}
#endif
