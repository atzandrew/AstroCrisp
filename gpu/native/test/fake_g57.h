/* SPDX-License-Identifier: MIT */
/* What tests can ask of the stand-in for our kernel driver (fake_g57.cpp), beside IOKitLib.h's calls */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* At any time. Or by the environment: FAKE_ORDER=newest, FAKE_QUIET=us, FAKE_LATE=us, FAKE_VOLATILE=takes */
struct fake_g57_settings {
    bool newest_first;   /* of all that could begin, the GPU takes what was given last: later submissions before earlier ones, later items before earlier
                          * ones. So whatever a program has not put in order runs in the wrong one */
    uint32_t quiet_us;   /* with newest_first: how long nothing new must have come before an idle GPU begins, as it can only choose from what is there.
                          * 0: 500 */
    uint32_t late_us;    /* a chain does nothing for so long, and then all its work. At most 50000 */
    bool takes_volatile; /* memory that is volatile loses its content at once, and not only when macOS needs it */
    bool may_display;    /* connections of the type G57_DISPLAY are allowed */
};
void fake_g57_set(const struct fake_g57_settings *to);

/* Cached memory is two memories here, the CPU's and the GPU's, and only what a submission names in its ranges goes from one to the other: in lines of
 * 64 bytes, before its first chain what the CPU has changed, and after its last one what it writes. On the phone a missing range is wrong only now and then */

/* A job that the GPU doesn't know, so that tests can write kernels in C: type 127 in the header's word 4 (127 << 1), the function in words 8 and 9, its
 * argument in 10 and 11. It runs on the GPU's thread and reaches memory by `at`, which ends the chain with a fault, and gives null, where the GPU may not.
 * Never more than to the end of a page (G57_PAGE) at a time */
typedef void (*fake_g57_job)(uint64_t argument, void *(*at)(uint64_t gpu, uint64_t bytes, bool writes));

/* ---- IOSurface's shared events, as kernel and programs see them. The number stands for the port ---- */
uint32_t fake_event_new(void);
void fake_event_free(uint32_t port); /* the last program has given it back: whoever still waits goes on, as in macOS */
uint64_t fake_event_value(uint32_t port);
void fake_event_signal(uint32_t port, uint64_t value); /* one that is not higher changes nothing */
bool fake_event_wait(uint32_t port, uint64_t value, uint64_t timeout_us);
/* Calls once, on a thread of the stand-in's, when the value is there */
void fake_event_listen(uint32_t port, uint64_t value, void (*call)(void *context, uint64_t value), void *context);

/* ---- IOSurfaces: a test that has some defines these. False: there is no such surface ---- */
__attribute__((weak)) bool fake_surface_memory(uint32_t surface, void **at, uint64_t *bytes);
__attribute__((weak)) void fake_surface_used(uint32_t surface, bool writes, bool begins); /* as by IOSurface's use count and fence. Any thread */
#ifdef __cplusplus
}
#endif
