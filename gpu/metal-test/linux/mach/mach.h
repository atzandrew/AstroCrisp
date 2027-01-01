/* SPDX-License-Identifier: MIT */
/* As much of Mach as the tests name. There are no ports on Linux */
#pragma once
typedef unsigned mach_port_t, mach_msg_type_number_t, *mach_port_array_t;
static inline mach_port_t mach_task_self(void) { return 0; }
static inline int mach_ports_lookup(mach_port_t task, mach_port_array_t *all, mach_msg_type_number_t *n) { return *n = 0; }
