// SPDX-License-Identifier: MIT
/* The GPU for programs. The service, the buffers and the address spaces are Malum's for the Mali-G610 (g610_service.cpp,
 * g610_vm.cpp). They hand their streams to the functions here, which on a G610 talk to its firmware. The G57 has none: a
 * stream is the address of a chain of jobs, and latest_flush says which job slot it is for (0 pixels, 1 everything else). */
#include "astro_gpu.hpp"
#include "astro_gpu_power.hpp"
#include "astro_heap.hpp"
#include "astro_thermal.hpp"
#include "astro_trace.hpp"
#include "g610_queue.hpp"
#include "g610_vm.hpp"
#include "gpu_jobs.hpp"
#include "gpu_look.hpp"
#include "irq_kernel.hpp"

namespace malum::rk3588_mali {
const void *client_memory(uintptr_t owner, uint64_t va, uint64_t bytes) noexcept; /* astro_vm.cpp */
}

namespace malum::g610 {
namespace {

struct Os {
    IOLock *jobs, *spaces;
    Device *device;
    static void delay(unsigned us) noexcept { kpi_IODelay(us); }
    static uint64_t now() noexcept { return now_usec(); }
    void lock_jobs() noexcept { kpi_IOLockLock(jobs); }
    void unlock_jobs() noexcept { kpi_IOLockUnlock(jobs); }
    void lock_spaces() noexcept { kpi_IOLockLock(spaces); }
    void unlock_spaces() noexcept { kpi_IOLockUnlock(spaces); }
    astro::gpu::More grow(uintptr_t owner, uint64_t va) noexcept { return rk3588_mali::grow_tiler_heap(owner, va); }
    bool power(bool on) noexcept { return astro::gpu_power(on); }
    /* Off: IOKit waits for a handler that still runs, on whatever core, and calls none from then on */
    void listen(bool on) noexcept {
        for (unsigned i = 0u; i < device->enabled; ++i)
            (void)(on ? kpi_IOService_enableInterrupt(device->nub, int(i)) : kpi_IOService_disableInterrupt(device->nub, int(i)));
    }
    template <class Done> void until(uint32_t limit_us, Done done) noexcept {
        auto &r = device->regs;
        (void)device->events.until(
            {50u, 5000u, limit_us}, done,
            [&] {
                r.wr32(irq_base[job] + mask, 0x30003u);
                r.wr32(irq_base[mmu] + mask, 0xff00ffu);
                r.wr32(irq_base[gpu] + mask, faults);
            },
            [&] { mask_all(r); });
    }
};

constinit Device g_device; /* constinit: nobody runs constructors here */
constinit Os g_os{};
constinit astro::gpu::Jobs<MmioRegion, Os> g_jobs(g_device.regs, g_device.features, g_os);
/* What the GPU did in the last ten seconds or more, a line for each of the first times and only while it is busy */
struct Tally {
    uint32_t jobs[2], us[2], longest[2], syncs, sync_us;
    uint64_t sync_bytes;
};
constinit Tally g_tally{};
uint64_t g_tally_from = 0u;
uint32_t g_look = 0u; /* astro_look=1: the trace also says what each job is (gpu_look.hpp) */

template <class T> void add(T &to, T n) noexcept {
    (void)__atomic_fetch_add(&to, n, __ATOMIC_RELAXED);
}

void tally(uint32_t slot, uint32_t us, uint64_t now) noexcept {
    static uint32_t lines;
    const uint32_t n = slot ? 1u : 0u;
    add(g_tally.jobs[n], 1u);
    add(g_tally.us[n], us);
    if (us > g_tally.longest[n]) g_tally.longest[n] = us;
    uint64_t from = __atomic_load_n(&g_tally_from, __ATOMIC_RELAXED);
    if ((from && now - from < 10000000u) || lines >= 100u || !__atomic_compare_exchange_n(&g_tally_from, &from, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return;
    const Tally t = g_tally;
    g_tally = {};
    if (!from || t.jobs[0] + t.jobs[1] < 200u) return;
    ++lines;
    klog("[ASTRO-GPU] in %llu ms: %u pixel jobs %u ms, longest %u us; %u others %u ms, longest %u us; %u cache flushes of %llu MB %u ms; the tiler's memory has grown %u times since the start\n",
         (now - from) / 1000u, t.jobs[0], t.us[0] / 1000u, t.longest[0], t.jobs[1], t.us[1] / 1000u, t.longest[1], t.syncs, t.sync_bytes >> 20, t.sync_us / 1000u, g_jobs.grown);
}

uint32_t g_no_firmware[2048]; /* the service asks it for a version and numbers of queues */

} // namespace

rk3588_mali::JobResult run(const rk3588_mali::Space &space, const rk3588_mali::JobPayload &payload, uint32_t timeout_us,
                           uint32_t &elapsed_us) noexcept {
    using rk3588_mali::JobResult;
    elapsed_us = 0u;
    if (!payload.call_va || payload.latest_flush > astro::gpu::kComputeSlot) return JobResult::Refused;
    if (g_look)
        astro::gpu::look_into(payload.call_va, [&](uint64_t va, uint32_t n) { return rk3588_mali::client_memory(space.owner, va, n); },
                              [](uint32_t kind, uint64_t a, uint64_t b, uint64_t c, uint64_t d) { astro::trace::mark(astro::trace::Mark(astro::trace::kLook + kind), astro::trace::kAt, a, b, c, d); });
    const uint64_t begin = now_usec();
    astro::trace::mark(astro::trace::kJob, astro::trace::kBegin, payload.latest_flush);
    astro::gpu_begins();
    const auto result = g_jobs.run(space.owner, space.root_pa, payload.latest_flush, payload.call_va, timeout_us);
    astro::gpu_ends();
    astro::trace::mark(astro::trace::kJob, astro::trace::kEnd, payload.latest_flush, uint32_t(result));
    elapsed_us = uint32_t(now_usec() - begin);
    tally(payload.latest_flush, elapsed_us, begin + elapsed_us);
    if (result == astro::gpu::Result::Ok) return JobResult::Done;
    if (result == astro::gpu::Result::Busy) {
        klog("[ASTRO-GPU] job %llx on slot %u refused after %u us\n", payload.call_va, payload.latest_flush, elapsed_us);
        return JobResult::Refused;
    }
    const auto &l = g_jobs.last;
    klog("[ASTRO-GPU] job %llx on slot %u %s after %u us: status %x at %llx, spaces %x, fault %x at %llx\n", l.head, payload.latest_flush,
         result == astro::gpu::Result::Failed ? "failed" : "took too long", elapsed_us, l.job, l.tail, l.status, l.address_space, l.va);
    return result == astro::gpu::Result::Failed ? JobResult::Faulted : JobResult::TimedOut;
}
void count_flush(uint64_t bytes, uint64_t begin) noexcept { /* astro_vm.cpp */
    add(g_tally.syncs, 1u);
    add(g_tally.sync_bytes, bytes);
    add(g_tally.sync_us, uint32_t(now_usec() - begin));
}
DeviceDone evict(uintptr_t owner) noexcept {
    return DeviceDone::when(g_jobs.leave(owner));
}
DeviceDone revoke(uintptr_t owner) noexcept {
    return DeviceDone::when(g_jobs.forget_pages(owner));
}
void changed(uintptr_t owner) noexcept {
    g_jobs.changed(owner);
}
unsigned client_limit() noexcept {
    return 64u;
}

} // namespace malum::g610

namespace malum::rk3588_mali {
bool csf_ready() noexcept {
    return g610::g_jobs.ready();
}
} // namespace malum::rk3588_mali

namespace astro {

bool rest_gpu(bool (*may)()) noexcept {
    using malum::g610::g_jobs;
    return g_jobs.ready() && g_jobs.rest(may);
}
uint32_t gpu_wakes() noexcept {
    return malum::g610::g_jobs.wakes;
}

/* After gpu::start(), with no address space in use */
bool offer_gpu(const malum::MmioRegion &regs, const malum::g610::Features &features) noexcept {
    using namespace malum;
    using namespace malum::g610;
    g_device.regs = regs;
    g_device.features = features;
    g_device.shared = g_no_firmware;
    g_os = {kpi_IOLockAlloc(), kpi_IOLockAlloc(), &g_device};
    if (!g_os.jobs || !g_os.spaces) return false;
    /* Without them it works as well, but every wait keeps the core busy */
    const bool interrupts = g_device.connect();
    mask_all(g_device.regs);
    if (!interrupts) g_device.events.disable();
    g_jobs.open();
    (void)kpi_PE_parse_boot_argn("astro_look", &g_look, sizeof(g_look));
    const bool there = publish(g_device);
    klog("[ASTRO-GPU] %s for programs, %s interrupts\n", there ? "ready" : "NOT there", interrupts ? "with" : "without");
    return there;
}

} // namespace astro
