/* SPDX-License-Identifier: MIT */
/* kernel_access.h through IOKit, as every program reaches a driver. On Linux and in QEMU the calls of IOKitLib.h are ../native/test/fake_g57.cpp */
#include "kernel_access.h"

#include <IOKit/IOKitLib.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct g57k {
    io_connect_t connection;
    struct g57_info info;
};

enum { INLINE = 4096 }; /* bytes of a call that IOKit takes as they are. Of more it makes a memory of its own */
#define CODE(n) ((IOReturn)(0xe0000000u | (n)))

static enum g57k_result result_of(IOReturn r, enum g57k_result limit) {
    switch (r) {
    case kIOReturnSuccess: return G57K_OK;
    case kIOReturnNoMemory: return G57K_NO_MEMORY;
    case CODE(0x2be): return limit; /* no resources */
    case kIOReturnBusy: return G57K_BUSY;
    case kIOReturnTimeout: return G57K_TIMED_OUT;
    case CODE(0x2cd): /* not open */
    case CODE(0x2ed): /* does not respond */
    case CODE(0x2c0): /* no such device */
    case 0x10000003: return G57K_GONE; /* the port is dead */
    default: return G57K_REFUSED;
    }
}
/* A signal for this thread ends what waits in the kernel. Nothing has happened then */
static IOReturn call(const struct g57k *k, uint32_t what, const uint64_t *in, uint32_t ins, const void *data, size_t size, uint64_t *out, uint32_t outs, void *to, size_t to_size) {
    for (;;) {
        uint32_t n = outs;
        size_t bytes = to_size;
        const IOReturn r = IOConnectCallMethod(k->connection, what, in, ins, data, size, out, outs ? &n : NULL, to, to ? &bytes : NULL);
        if (r != kIOReturnAborted) return r;
    }
}

enum g57k_result g57k_open(uint32_t service, uint32_t type, struct g57k **to) {
    const io_service_t found = service ? 0 : IOServiceGetMatchingService(0, IOServiceMatching(G57_SERVICE));
    struct g57k *k;
    *to = NULL;
    if (!service && !found) return G57K_GONE;
    k = calloc(1, sizeof(*k));
    IOReturn r = k ? IOServiceOpen(service ? service : found, mach_task_self(), type, &k->connection) : kIOReturnNoMemory;
    if (found) IOObjectRelease(found);
    if (!r && type != G57_MEASURE) {
        r = call(k, G57_GET_INFO, NULL, 0, NULL, 0, NULL, 0, &k->info, sizeof(k->info));
        if (!r && k->info.version != G57_VERSION) r = kIOReturnUnsupported;
        if (r) IOServiceClose(k->connection);
    }
    if (r) free(k);
    else *to = k;
    return result_of(r, G57K_NO_MEMORY);
}
void g57k_close(struct g57k *k) {
    if (!k) return;
    IOServiceClose(k->connection);
    free(k);
}
const struct g57_info *g57k_info(const struct g57k *k) { return &k->info; }

static enum g57k_result make(struct g57k *k, uint32_t what, const void *in, size_t size, struct g57_memory_made *made) {
    struct g57_memory_made m = {0};
    const IOReturn r = call(k, what, NULL, 0, in, size, NULL, 0, &m, sizeof(m));
    *made = r ? (struct g57_memory_made){0} : m;
    return result_of(r, G57K_NO_MEMORY);
}
enum g57k_result g57k_memory(struct g57k *k, uint64_t address, uint64_t bytes, enum g57_kind kind, enum g57_cpu cpu, struct g57_memory_made *made) {
    const struct g57_memory in = {.address = address, .bytes = bytes, .kind = kind, .cpu = cpu};
    return make(k, G57_MEMORY_CREATE, &in, sizeof(in), made);
}
enum g57k_result g57k_surface(struct g57k *k, uint64_t address, uint32_t surface, bool writes, struct g57_memory_made *made) {
    const struct g57_surface_memory in = {.address = address, .surface = surface, .writes = writes};
    return make(k, G57_MEMORY_SURFACE, &in, sizeof(in), made);
}
enum g57k_result g57k_import(struct g57k *k, uint64_t address, void *cpu, uint64_t bytes, bool writes, struct g57_memory_made *made) {
    const struct g57_import in = {.address = address, .cpu = (uintptr_t)cpu, .bytes = bytes, .writes = writes};
    return make(k, G57_MEMORY_IMPORT, &in, sizeof(in), made);
}
enum g57k_result g57k_purge(struct g57k *k, uint32_t handle, enum g57_purge state, enum g57_purge *before) {
    const uint64_t in[2] = {handle, state};
    uint64_t out = 0;
    const IOReturn r = call(k, G57_MEMORY_PURGE, in, 2, NULL, 0, &out, 1, NULL, 0);
    if (!r && before) *before = (enum g57_purge)out;
    return result_of(r, G57K_NO_MEMORY);
}

/* What gives a handle and perhaps an address */
static enum g57k_result name(struct g57k *k, uint32_t what, const uint64_t *in, const void *data, size_t size, uint32_t outs, uint32_t *handle, uint64_t *address) {
    uint64_t out[2] = {0};
    const IOReturn r = call(k, what, in, in != NULL, data, size, out, outs, NULL, 0);
    *handle = r ? 0 : (uint32_t)out[0];
    if (address) *address = r ? 0 : out[1];
    return result_of(r, G57K_NO_MEMORY);
}
enum g57k_result g57k_heap(struct g57k *k, uint64_t address, uint64_t bytes, uint32_t *handle) {
    const struct g57_heap in = {.address = address, .bytes = bytes};
    return name(k, G57_HEAP_CREATE, NULL, &in, sizeof(in), 1, handle, NULL);
}
enum g57k_result g57k_queue(struct g57k *k, enum g57_priority priority, uint32_t *handle, const volatile struct g57_queue_page **page) {
    const uint64_t in = priority;
    uint64_t at;
    const enum g57k_result r = name(k, G57_QUEUE_CREATE, &in, NULL, 0, 2, handle, &at);
    return *page = (const volatile struct g57_queue_page *)(uintptr_t)at, r;
}
enum g57k_result g57k_timeline(struct g57k *k, uint32_t *handle, const volatile uint64_t **value) {
    uint64_t at;
    const enum g57k_result r = name(k, G57_TIMELINE_CREATE, NULL, NULL, 0, 2, handle, &at);
    return *value = (const volatile uint64_t *)(uintptr_t)at, r;
}
enum g57k_result g57k_event(struct g57k *k, uint32_t port, uint32_t *handle) {
    const uint64_t in = port;
    return name(k, G57_TIMELINE_EVENT, &in, NULL, 0, 1, handle, NULL);
}
enum g57k_result g57k_signal(struct g57k *k, uint32_t timeline, uint64_t value) {
    const uint64_t in[2] = {timeline, value};
    return result_of(call(k, G57_SIGNAL, in, 2, NULL, 0, NULL, 0, NULL, 0), G57K_NO_MEMORY);
}
void g57k_free(struct g57k *k, uint32_t handle) {
    const uint64_t in = handle;
    (void)call(k, G57_FREE, &in, 1, NULL, 0, NULL, 0, NULL, 0);
}

enum g57k_result g57k_submit(struct g57k *k, const struct g57k_submission *s, uint64_t *number) {
    struct g57_submit head = s->head;
    head.version = G57_VERSION;
    *number = 0;
    if (head.items > G57_ITEMS || head.waits > G57_POINTS || head.signals > G57_POINTS || head.surfaces > G57_SURFACES || head.ranges > G57_RANGES) return G57K_REFUSED;
    const struct { const void *from; size_t bytes; } list[] = {
        {&head, sizeof(head)},
        {s->item, head.items * sizeof(*s->item)},
        {s->wait, head.waits * sizeof(*s->wait)},
        {s->signal, head.signals * sizeof(*s->signal)},
        {s->surface, head.surfaces * sizeof(*s->surface)},
        {s->range, head.ranges * sizeof(*s->range)},
    };
    size_t size = 0, at = 0;
    for (unsigned i = 0; i < sizeof(list) / sizeof(*list); i++) size += list[i].bytes;
    uint64_t few[INLINE / 8], out = 0;
    uint8_t *const all = size <= sizeof(few) ? (uint8_t *)few : malloc(size);
    if (!all) return G57K_NO_MEMORY;
    for (unsigned i = 0; i < sizeof(list) / sizeof(*list); at += list[i++].bytes)
        if (list[i].bytes) memcpy(all + at, list[i].from, list[i].bytes);
    __sync_synchronize(); /* what the CPU wrote into the GPU's memory comes first */
    const IOReturn r = call(k, G57_SUBMIT, NULL, 0, all, size, &out, 1, NULL, 0);
    if (all != (uint8_t *)few) free(all);
    if (!r) *number = out;
    return result_of(r, G57K_FULL);
}

static uint64_t now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}
enum g57k_result g57k_wait(struct g57k *k, const struct g57_point *point, uint32_t points, bool all, uint64_t timeout_us) {
    struct g57_wait in = {.points = points, .all = all, .timeout_us = timeout_us};
    const uint64_t began = now_us();
    if (!points || points > G57_WAIT_POINTS) return G57K_REFUSED;
    memcpy(in.point, point, points * sizeof(*point));
    for (;;) { /* not call(), as the time goes on */
        const IOReturn r = IOConnectCallMethod(k->connection, G57_WAIT, NULL, 0, &in, sizeof(in), NULL, NULL, NULL, NULL);
        if (r != kIOReturnAborted) return result_of(r, G57K_NO_MEMORY);
        const uint64_t passed = now_us() - began;
        if (timeout_us != ~0ull) in.timeout_us = passed < timeout_us ? timeout_us - passed : 0;
    }
}
enum g57k_result g57k_counters(struct g57k *k, struct g57_counters *to) {
    return result_of(call(k, G57_COUNTERS, NULL, 0, NULL, 0, NULL, 0, to, sizeof(*to)), G57K_NO_MEMORY);
}
