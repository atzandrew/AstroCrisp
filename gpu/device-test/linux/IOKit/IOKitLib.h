/* What gpu/metal/present.c takes from macOS's IOKit. present_test.c has the functions. */
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef int kern_return_t;
typedef uint32_t io_connect_t;
typedef uint64_t mach_vm_address_t, mach_vm_size_t;
#define kIOReturnTimeout ((kern_return_t)0xe00002d6)
kern_return_t IOConnectCallScalarMethod(io_connect_t, uint32_t, const uint64_t *, uint32_t, uint64_t *, uint32_t *);
