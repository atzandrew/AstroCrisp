/* SPDX-License-Identifier: MIT */
/* The kernel's side for the native driver's tests: Linux's panfrost (panfrost.c), or our own kernel driver (g57_kernel.c) */
#pragma once
#include "mali_jobs.h"

/* 0: the GPU reads and writes. READ: it only reads. CODE: it reads and executes. GPU_ONLY: no address for the CPU */
enum { MEMORY_CODE = 1, MEMORY_GPU_ONLY = 2, MEMORY_READ = 4 };
struct memory { struct mali_ptr at; uint64_t size; uint32_t handle; unsigned flags; };

bool gpu_open(struct mali_gpu *gpu);
/* Zeroed, and there for every job from now on */
struct memory gpu_memory(uint64_t size, unsigned flags);
/* For the tiler: the kernel fills it when the GPU gets there. A multiple of 2 MB */
struct mali_heap gpu_heap(uint64_t size);
/* For pools: 'context' points to the flags */
struct mali_ptr gpu_block(void *context, uint32_t size, uint32_t *got);
/* Runs a pass or a chain of compute jobs and waits for it. NULL if all went well, or what did not. With NO_GPU set nothing runs, and NULL only says
 * that the kernel would have taken it */
const char *gpu_run(const struct mali_work *work, unsigned ms);

/* What the kernel has counted since the machine's start. False: it does not tell */
struct gpu_counts { uint64_t asked, stopped, ended_first, hard_stops, resets; };
bool gpu_counted(struct gpu_counts *to);

/* ---- for the kernel's sides themselves (jobs.c) ---- */

/* The first job of a finished chain that did not end well, as text; NULL if all did */
const char *jobs_fault(const struct memory *all, unsigned count, uint64_t chain);
/* Whether what the GPU writes is in memory that it may write, and what it only reads in memory that it can't. NULL, or what is in the wrong place */
const char *jobs_places(const struct memory *all, unsigned count, uint64_t chain);
