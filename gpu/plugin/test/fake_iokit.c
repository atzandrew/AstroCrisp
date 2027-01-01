/* SPDX-License-Identifier: MIT */
/* Of IOKit what the device calls itself, for kernel_panfrost.c. Weak: fake_g57.cpp has its own */
#include <stdint.h>
#pragma weak IOObjectRetain
#pragma weak IOObjectRelease
#pragma weak IORegistryEntryGetRegistryEntryID
int IOObjectRetain(uint32_t object) { return 0; }
int IOObjectRelease(uint32_t object) { return 0; }
int IORegistryEntryGetRegistryEntryID(uint32_t entry, uint64_t *id) { return *id = 0x100000000ull + entry, 0; }
