/* SPDX-License-Identifier: MIT */
/* The kernel driver's calls as C functions: all that the plug-in knows of a kernel. Structs and rules are those of ../../kext/g57/g57_calls.h.
 *
 * Two sides of it: kernel_mach.c speaks to the driver through IOKit (in macOS; on Linux and in QEMU with a stand-in for IOKit below it), and
 * test/kernel_panfrost.c gives the same on Linux's own driver, for Debian on the phone. Every function may be called from every thread. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "g57_calls.h"

struct g57k; /* a connection */
enum g57k_result {
    G57K_OK,
    G57K_REFUSED,   /* an argument that is wrong, or a right that the program lacks: a mistake of ours or the program's */
    G57K_NO_MEMORY, /* the program's limit, or the system's */
    G57K_FULL,      /* submit: too many unfinished ones. Later it works */
    G57K_BUSY,      /* an address that the GPU has not forgotten yet. Later it works */
    G57K_TIMED_OUT,
    G57K_GONE,      /* the GPU or the connection. Nothing will work any more */
};

/* 'service': an io_service_t, which stays the caller's. 0: looks for it. 'type': enum g57_connection */
enum g57k_result g57k_open(uint32_t service, uint32_t type, struct g57k **to);
void g57k_close(struct g57k *k); /* waits for nothing. Every address that came from it is gone then, queue pages included */
const struct g57_info *g57k_info(const struct g57k *k);

/* 'address' is the GPU's, from the caller. 'made' has the CPU's */
enum g57k_result g57k_memory(struct g57k *k, uint64_t address, uint64_t bytes, enum g57_kind kind, enum g57_cpu cpu, struct g57_memory_made *made);
enum g57k_result g57k_surface(struct g57k *k, uint64_t address, uint32_t surface, bool writes, struct g57_memory_made *made);
enum g57k_result g57k_import(struct g57k *k, uint64_t address, void *cpu, uint64_t bytes, bool writes, struct g57_memory_made *made);
enum g57k_result g57k_purge(struct g57k *k, uint32_t handle, enum g57_purge state, enum g57_purge *before);
enum g57k_result g57k_heap(struct g57k *k, uint64_t address, uint64_t bytes, uint32_t *handle);
enum g57k_result g57k_queue(struct g57k *k, enum g57_priority priority, uint32_t *handle, const volatile struct g57_queue_page **page);
enum g57k_result g57k_timeline(struct g57k *k, uint32_t *handle, const volatile uint64_t **value);
enum g57k_result g57k_event(struct g57k *k, uint32_t port, uint32_t *handle); /* of an IOSurfaceSharedEvent */
enum g57k_result g57k_signal(struct g57k *k, uint32_t timeline, uint64_t value);
void g57k_free(struct g57k *k, uint32_t handle); /* of any kind. Doesn't wait */

/* The lists that go with a head. 'number' is what the queue gave it */
struct g57k_submission {
    struct g57_submit head; /* 'version' is filled in */
    const struct g57_item *item;
    const struct g57_point *wait, *signal;
    const struct g57_surface *surface;
    const struct g57_range *range;
};
enum g57k_result g57k_submit(struct g57k *k, const struct g57k_submission *s, uint64_t *number);
enum g57k_result g57k_wait(struct g57k *k, const struct g57_point *point, uint32_t points, bool all, uint64_t timeout_us);
enum g57k_result g57k_counters(struct g57k *k, struct g57_counters *to);
