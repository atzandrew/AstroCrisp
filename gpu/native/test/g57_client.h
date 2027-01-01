/* SPDX-License-Identifier: MIT */
/* Our kernel driver's calls (kext/g57/g57_calls.h), through what IOKit offers every program. Knows nothing of Mesa. For g57_kernel.c and kernel_test.c */
#pragma once
#include <IOKit/IOKitLib.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "g57_calls.h"

#define G57_NOT_OPEN ((IOReturn)0xe00002cd)
#define G57_NO_RESOURCES ((IOReturn)0xe00002be)

/* 'type': enum g57_connection */
static inline IOReturn g57_open(uint32_t type, io_connect_t *to) {
    const io_service_t service = IOServiceGetMatchingService(0, IOServiceMatching(G57_SERVICE));
    if (!service) return kIOReturnNotFound;
    const IOReturn r = IOServiceOpen(service, mach_task_self(), type, to);
    return IOObjectRelease(service), r;
}

static inline IOReturn g57_info_of(io_connect_t c, struct g57_info *to) {
    size_t size = sizeof(*to);
    return IOConnectCallMethod(c, G57_GET_INFO, NULL, 0, NULL, 0, NULL, NULL, to, &size);
}
static inline IOReturn g57_counters_of(io_connect_t c, struct g57_counters *to) {
    size_t size = sizeof(*to);
    return IOConnectCallMethod(c, G57_COUNTERS, NULL, 0, NULL, 0, NULL, NULL, to, &size);
}
static inline IOReturn g57_memory_create(io_connect_t c, uint64_t address, uint64_t bytes, uint32_t kind, uint32_t cpu, struct g57_memory_made *made) {
    const struct g57_memory in = {address, bytes, kind, cpu};
    size_t size = sizeof(*made);
    memset(made, 0, sizeof(*made));
    return IOConnectCallMethod(c, G57_MEMORY_CREATE, NULL, 0, &in, sizeof(in), NULL, NULL, made, &size);
}
static inline IOReturn g57_memory_surface(io_connect_t c, uint64_t address, uint32_t surface, bool writes, struct g57_memory_made *made) {
    const struct g57_surface_memory in = {address, surface, writes};
    size_t size = sizeof(*made);
    memset(made, 0, sizeof(*made));
    return IOConnectCallMethod(c, G57_MEMORY_SURFACE, NULL, 0, &in, sizeof(in), NULL, NULL, made, &size);
}
/* The program's own pages at 'cpu' */
static inline IOReturn g57_memory_import(io_connect_t c, uint64_t address, const void *cpu, uint64_t bytes, bool writes, struct g57_memory_made *made) {
    const struct g57_import in = {address, (uintptr_t)cpu, bytes, writes, 0};
    size_t size = sizeof(*made);
    memset(made, 0, sizeof(*made));
    return IOConnectCallMethod(c, G57_MEMORY_IMPORT, NULL, 0, &in, sizeof(in), NULL, NULL, made, &size);
}
static inline IOReturn g57_memory_purge(io_connect_t c, uint32_t handle, uint32_t state, uint32_t *before) {
    const uint64_t in[2] = {handle, state};
    uint64_t out = 0;
    uint32_t n = 1;
    const IOReturn r = IOConnectCallMethod(c, G57_MEMORY_PURGE, in, 2, NULL, 0, &out, &n, NULL, NULL);
    return *before = (uint32_t)out, r;
}
static inline IOReturn g57_heap_create(io_connect_t c, uint64_t address, uint64_t bytes, uint32_t *handle) {
    const struct g57_heap in = {address, bytes};
    uint64_t out = 0;
    uint32_t n = 1;
    const IOReturn r = IOConnectCallMethod(c, G57_HEAP_CREATE, NULL, 0, &in, sizeof(in), &out, &n, NULL, NULL);
    return *handle = (uint32_t)out, r;
}
/* Of a queue and a timeline: 'page' is what the kernel lets the program see of it */
static inline IOReturn g57_queue_create(io_connect_t c, uint64_t priority, uint32_t *handle, const volatile struct g57_queue_page **page) {
    uint64_t out[2] = {0};
    uint32_t n = 2;
    const IOReturn r = IOConnectCallMethod(c, G57_QUEUE_CREATE, &priority, 1, NULL, 0, out, &n, NULL, NULL);
    return *handle = (uint32_t)out[0], *page = (const volatile struct g57_queue_page *)(uintptr_t)out[1], r;
}
static inline IOReturn g57_timeline_create(io_connect_t c, uint32_t *handle, const volatile uint64_t **value) {
    uint64_t out[2] = {0};
    uint32_t n = 2;
    const IOReturn r = IOConnectCallMethod(c, G57_TIMELINE_CREATE, NULL, 0, NULL, 0, out, &n, NULL, NULL);
    return *handle = (uint32_t)out[0], *value = (const volatile uint64_t *)(uintptr_t)out[1], r;
}
/* A timeline that is an IOSurfaceSharedEvent, by the name of its port */
static inline IOReturn g57_timeline_event(io_connect_t c, uint32_t port, uint32_t *handle) {
    const uint64_t in = port;
    uint64_t out = 0;
    uint32_t n = 1;
    const IOReturn r = IOConnectCallMethod(c, G57_TIMELINE_EVENT, &in, 1, NULL, 0, &out, &n, NULL, NULL);
    return *handle = (uint32_t)out, r;
}
static inline IOReturn g57_signal(io_connect_t c, uint32_t timeline, uint64_t value) {
    const uint64_t in[2] = {timeline, value};
    return IOConnectCallMethod(c, G57_SIGNAL, in, 2, NULL, 0, NULL, NULL, NULL, NULL);
}
static inline IOReturn g57_free(io_connect_t c, uint64_t handle) { return IOConnectCallMethod(c, G57_FREE, &handle, 1, NULL, 0, NULL, NULL, NULL, NULL); }
static inline IOReturn g57_wait_for(io_connect_t c, const struct g57_point *points, uint32_t n, bool all, uint64_t timeout_us) {
    struct g57_wait in = {.points = n, .all = all, .timeout_us = timeout_us};
    memcpy(in.point, points, n * sizeof(*points));
    return IOConnectCallMethod(c, G57_WAIT, NULL, 0, &in, sizeof(in), NULL, NULL, NULL, NULL);
}

/* A submission with its lists at their largest. The head has the queue and the counts */
struct g57_request {
    struct g57_submit head;
    struct g57_item item[G57_ITEMS];
    struct g57_point wait[G57_POINTS], signal[G57_POINTS];
    struct g57_surface surface[G57_SURFACES];
    struct g57_range range[G57_RANGES];
};
/* The lists without gaps, as the kernel wants them. Returns the size */
static inline size_t g57_pack(const struct g57_request *q, uint8_t to[static sizeof(struct g57_request)]) {
    size_t at = 0;
#define G57_PUT(from, bytes) do { const size_t n_ = (bytes); memcpy(to + at, from, n_), at += n_; } while (0)
    G57_PUT(&q->head, sizeof(q->head));
    G57_PUT(q->item, q->head.items * sizeof(q->item[0]));
    G57_PUT(q->wait, q->head.waits * sizeof(q->wait[0]));
    G57_PUT(q->signal, q->head.signals * sizeof(q->signal[0]));
    G57_PUT(q->surface, q->head.surfaces * sizeof(q->surface[0]));
    G57_PUT(q->range, q->head.ranges * sizeof(q->range[0]));
#undef G57_PUT
    return at;
}
static inline IOReturn g57_submit_bytes(io_connect_t c, const void *bytes, size_t size, uint64_t *number) {
    uint32_t n = 1;
    *number = 0;
    __sync_synchronize(); /* what the CPU wrote into memory comes first */
    return IOConnectCallMethod(c, G57_SUBMIT, NULL, 0, bytes, size, number, &n, NULL, NULL);
}
static inline IOReturn g57_submit_request(io_connect_t c, const struct g57_request *q, uint64_t *number) {
    uint8_t bytes[sizeof(struct g57_request)];
    return g57_submit_bytes(c, bytes, g57_pack(q, bytes), number);
}
/* Only right until 128 more have ended */
static inline struct g57_record g57_record_of(const volatile struct g57_queue_page *page, uint64_t number) {
    struct g57_record r;
    __sync_synchronize();
    memcpy(&r, (const void *)&page->record[number % G57_RECORDS], sizeof(r));
    return r;
}
static inline const char *g57_result_name(uint32_t result) {
    static const char *const name[] = {"ok", "page fault", "job fault", "heap full", "no memory", "too long", "lost", "cancelled", "no GPU any more"};
    return result < sizeof(name) / sizeof(*name) ? name[result] : "an unknown result";
}
