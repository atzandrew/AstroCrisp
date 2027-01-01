/* SPDX-License-Identifier: MIT */
/* The few types that IOKitLib.h wants, for fake_g57.cpp on Linux */
#pragma once
#include <stdint.h>
typedef int kern_return_t;
typedef uint32_t mach_port_t, task_port_t;
typedef uint64_t mach_vm_address_t, mach_vm_size_t;
static inline task_port_t mach_task_self(void) { return 1; }
