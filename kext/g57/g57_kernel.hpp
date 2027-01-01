// SPDX-License-Identifier: MIT
/* What the three files of the macOS side share: the one driver, and what stands behind a program's connection and objects. */
#pragma once
#include "g57_hw.hpp"
#include "g57_os.hpp"
#include "g57_sched.hpp"
#include "g57_space.hpp"
#include "g57_submit.hpp"
#include "irq_kernel.hpp"

namespace astro::g57 {

using KernelHardware = Hardware<malum::MmioRegion, KernelOs>;
using KernelSpace = Space<KernelOs>;
using KernelScheduler = Scheduler<KernelHardware, KernelSpace, KernelOs>;

/* A page that a program can read and only the kernel can write. A memory object of its own, so a mapping that the program keeps harms nobody */
struct Shown {
    malum::IOMemoryDescriptor *memory;
    malum::IOMemoryMap *map, *own; /* the program's, and the kernel's */
    void *kernel;
    uint64_t program;
};

/* Lives until the client, the scheduler and every object have let go */
struct KernelConnection {
    Connection connection; /* first */
    uint32_t references;
    KernelSpace space;
    Handles handles;      /* under space.lock */
    KernelLock lock;      /* the rest, and the stages of memory objects. Innermost, and only for a moment */
    Shown values;         /* of its timelines, made with the first one */
    uint64_t used[G57_PAGE / sizeof(uint64_t) / 64u]; /* a bit for each place there */
    uint64_t leaving;     /* ranges that it has not forgotten yet. Atomic */
    uint32_t left;        /* ranges that the GPU has forgotten. Also what those sleep on who wait for one */
    uint32_t inside;      /* calls, and the client itself until it closes. The last one to leave finishes the closing */
    bool closing;
};

/* Where the pages of a memory object are. Leaving: on Space's list. Away: out of the GPU's tables, not wired. Gone: the handle's reference is given back */
enum class Stage : uint8_t { Here, Leaving, Away, Gone };
struct KernelMemory {
    Memory memory; /* first */
    KernelConnection *connection;
    malum::IOMemoryDescriptor *descriptor;
    malum::IOMemoryMap *map;
    uint64_t *page;
    uint32_t pages;
    Stage stage; /* this and the next three: under KernelConnection::lock */
    bool freed, purging;
    uint32_t wanted; /* g57_purge, while it is not Here */
    bool wired;      /* prepare() without complete(). Only for the one who has just made, retired or kept it */
    uint64_t charged;
};
struct KernelHeap {
    Heap heap; /* first */
    KernelConnection *connection;
    uint64_t charged;
    uint32_t pieces;
    malum::IOMemoryDescriptor *piece[];
};
struct KernelSurface {
    Surface surface; /* first */
    malum::IOSurface *of;
    KernelSurface *next; /* under Scheduler::work */
};
struct KernelQueue {
    Queue queue; /* first */
    KernelConnection *connection;
    Shown page;
    bool charged;
};
struct KernelTimeline {
    Timeline timeline; /* first */
    KernelConnection *connection;
    uint32_t place; /* of its value in the page, which an event doesn't have */
    bool charged;
};
struct Here {};
} // namespace astro::g57
/* Objects with constructors in memory that is there already */
inline void *operator new(size_t, void *at, astro::g57::Here) noexcept { return at; }
namespace astro::g57 {

static_assert(offsetof(Memory, range) == offsetof(Heap, range)); /* retired() gets a Range and wants its Object */

inline constexpr uint64_t kObjectCost = 32u << 10; /* beside the bytes: structures and page tables */

struct Driver {
    malum::MmioRegion registers;
    KernelOs os;
    KernelHardware hardware;
    KernelScheduler scheduler;
    KernelSpace space; /* the GPU's own first job runs in it */
    Range range;
    TablePage dummy, zeros; /* `zeros`: what every program reads behind its memory. Nobody writes there */
    malum::DeviceInterrupt gpu, finisher, grower; /* what wakes the three threads */
    malum::IOSimpleLock *power_lock; /* for the handlers: with it held, `powered` stays as it is */
    bool powered, running;
    KernelSurface *surfaces; /* under Scheduler::work */
    uint32_t accelerator;    /* our number for IOSurface's fences */
    void *listener;          /* to IOSurface's shared events. Made for the first one, and then it stays */
    g57_info info;
    uint64_t log_from, interrupts, objects, retiring;
    uint32_t log_lines, pa_bits;

    Driver() noexcept : hardware(registers, os), scheduler(hardware, os) {}
};
extern Driver *g_driver; /* set before anything can ask for it, and never freed */

/* ---- g57_memory.cpp ---- */
bool show(Shown &s, malum::task_t task) noexcept;
void hide(Shown &s) noexcept;
Error make_memory(KernelConnection &c, const g57_memory &in, g57_memory_made &out) noexcept;
Error make_surface_memory(KernelConnection &c, const g57_surface_memory &in, g57_memory_made &out) noexcept;
Error make_import(KernelConnection &c, const g57_import &in, g57_memory_made &out) noexcept;
Error make_heap(KernelConnection &c, const g57_heap &in, uint32_t &handle) noexcept;
Error purge(KernelMemory &m, uint32_t wanted, uint32_t &before) noexcept;
/* Takes the handle's reference. For memory and heaps; the address is free once the GPU is done with it */
void free_memory(KernelMemory &m) noexcept;
void free_heap(KernelHeap &h) noexcept;
void destroy_memory(KernelMemory &m) noexcept;
void destroy_heap(KernelHeap &h) noexcept;

/* ---- g57_service.cpp ---- */
bool publish_service() noexcept;
void drop_connection(KernelConnection &c) noexcept;

} // namespace astro::g57
