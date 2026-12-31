// SPDX-License-Identifier: MIT
/* The GPU for programs. The service, the buffers and the address spaces are Malum's for the Mali-G610 (g610_service.cpp,
 * g610_vm.cpp). They hand their streams to the functions here, which on a G610 talk to its firmware. The G57 has none: a
 * stream is the address of a chain of jobs, and latest_flush says which job slot it is for (0 pixels, 1 everything else). */
#include "astro_gpu.hpp"
#include "g610_queue.hpp"
#include "g610_vm.hpp"
#include "gpu_jobs.hpp"
#include "irq_kernel.hpp"
#include "rk3588_display.hpp"

namespace malum::g610 {
namespace {

struct Os {
    IOLock *jobs, *spaces;
    Device *device;
    static void delay(unsigned us) noexcept { kpi_IODelay(us); }
    void lock_jobs() noexcept { kpi_IOLockLock(jobs); }
    void unlock_jobs() noexcept { kpi_IOLockUnlock(jobs); }
    void lock_spaces() noexcept { kpi_IOLockLock(spaces); }
    void unlock_spaces() noexcept { kpi_IOLockUnlock(spaces); }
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
uint32_t g_no_firmware[2048]; /* the service asks it for a version and numbers of queues */

} // namespace

rk3588_mali::JobResult run(const rk3588_mali::Space &space, const rk3588_mali::JobPayload &payload, uint32_t timeout_us,
                           uint32_t &elapsed_us) noexcept {
    using rk3588_mali::JobResult;
    elapsed_us = 0u;
    if (!payload.call_va || payload.latest_flush > astro::gpu::kComputeSlot) return JobResult::Refused;
    const uint64_t begin = now_usec();
    const auto result = g_jobs.run(space.owner, space.root_pa, payload.latest_flush, payload.call_va, timeout_us);
    elapsed_us = uint32_t(now_usec() - begin);
    if (result == astro::gpu::Result::Ok) return JobResult::Done;
    if (result == astro::gpu::Result::Busy) return JobResult::Refused;
    const auto &l = g_jobs.last;
    klog("[ASTRO-GPU] job %llx on slot %u %s after %u us: status %x at %llx, spaces %x, fault %x at %llx\n", l.head, payload.latest_flush,
         result == astro::gpu::Result::Failed ? "failed" : "took too long", elapsed_us, l.job, l.tail, l.status, l.address_space, l.va);
    return result == astro::gpu::Result::Failed ? JobResult::Faulted : JobResult::TimedOut;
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
/* On this GPU the tiler's memory is an ordinary buffer of the program */
IOReturn create_tiler_heap(uintptr_t, uint32_t, uint32_t, uint32_t, uint32_t, HeapCreateOut &) noexcept {
    return kIOReturnUnsupported;
}
IOReturn destroy_tiler_heap(uintptr_t, uint32_t) noexcept {
    return kIOReturnUnsupported;
}
void vm_destroy_owner_heaps_locked(uintptr_t, DeviceDone) noexcept {}
} // namespace malum::rk3588_mali

/* Drawing straight into the display's memory: not here yet. Pictures go through swaps, which copy them. */
namespace malum::rk3588_hdmi {
IOReturn reserve_back(uint64_t, BackBuffer &) noexcept {
    return kIOReturnUnsupported;
}
IOReturn release_back(uint64_t, bool) noexcept {
    return kIOReturnUnsupported;
}
IOReturn wait_swap(uint64_t, uint32_t, uint64_t *) noexcept {
    return kIOReturnUnsupported;
}
} // namespace malum::rk3588_hdmi

namespace astro {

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
    const bool there = publish(g_device);
    klog("[ASTRO-GPU] %s for programs, %s interrupts\n", there ? "ready" : "NOT there", interrupts ? "with" : "without");
    return there;
}

} // namespace astro
