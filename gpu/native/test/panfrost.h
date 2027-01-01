/* SPDX-License-Identifier: MIT */
/* The kernel's side for the native driver's tests: Linux's panfrost. On macOS our own kernel driver takes its place */
#pragma once
#include "mali_jobs.h"

enum { MEMORY_CODE = 1, MEMORY_GPU_ONLY = 2, MEMORY_GROWS = 4 /* the kernel fills it when the GPU gets there */ };
struct memory { struct mali_ptr at; uint64_t size; uint32_t handle; };

bool gpu_open(struct mali_gpu *gpu);
/* Zeroed, and named in every submission from now on */
struct memory gpu_memory(uint64_t size, unsigned flags);
/* For pools: 'context' points to the flags */
struct mali_ptr gpu_block(void *context, uint32_t size, uint32_t *got);
/* Runs a chain and waits for it. False: it did not end within the time, or the kernel refused it. Whether the GPU found a fault is
 * in the jobs' headers (gpu_fault) */
bool gpu_run(uint64_t chain, bool fragment, unsigned ms);
/* The first job of a finished chain that did not end well, as text; NULL if all did */
const char *gpu_fault(uint64_t chain);
