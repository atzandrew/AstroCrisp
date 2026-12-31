// SPDX-License-Identifier: MIT
/* The GPU at boot: start it, let it write one value to RAM, and then offer it to programs (astro_jobs.cpp). Its supply, clock and power domains are
 * those that Linux has left on (boot/stage2.sh), and nothing here changes them. Only with astro_gpu=1 in the boot-args. */
#include "astro_gpu.hpp"
#include "gpu_hw.hpp"
#include "platform_helpers.hpp"

namespace astro {
using namespace malum;
namespace {

constexpr uint64_t kGpuPa = 0x13000000ull, kPowerPa = 0x10006000ull; /* the GPU; the power controller, always on */
constexpr uint32_t kDomains = 0x1fcu;                                /* MFG0 to MFG6, in both status registers */
constexpr uint32_t kTables = 16u, kPage = 4096u, kSpace = 1u;
constexpr uint64_t kVa = 0x10000000ull, kValue = 0x4153'5452'4f43'5249ull;

MmioRegion g_regs;
platform::UncachedDmaRegion g_memory;
g610::Tables g_tables;

} // namespace

bool start_gpu() noexcept {
    uint32_t enable = 0u;
    if (!kpi_PE_parse_boot_argn("astro_gpu", &enable, sizeof(enable)) || enable != 1u) return false;
    MmioRegion power;
    if (!power.map(kPowerPa, 0x1000u)) return false;
    /* An access to a GPU without power would stop the bus */
    const uint32_t on = power.rd32(0x16c), also = power.rd32(0x170);
    klog("[ASTRO-GPU] power domains %x %x\n", on, also);
    if ((on & also & kDomains) != kDomains) {
        klog("[ASTRO-GPU] no GPU: it has no power\n");
        return false;
    }
    if (!g_regs.map(kGpuPa, 0x4000u)) return false;
    klog("[ASTRO-GPU] id %x, cores %x\n", g_regs.rd32(0x0), g_regs.rd32(0x100));
    g610::Features features{};
    uint64_t begin = now_usec();
    if (const auto r = gpu::start(g_regs, features, kpi_IODelay); r != gpu::Result::Ok) {
        klog("[ASTRO-GPU] does not start: error %u, irq %x, status %x\n", unsigned(r), g_regs.rd32(0x20), g_regs.rd32(0x34));
        return false;
    }
    klog("[ASTRO-GPU] started in %llu us: L2 %x, shaders %x, tiler %x\n", now_usec() - begin, g_regs.rd32(0x160), g_regs.rd32(0x140), g_regs.rd32(0x150));

    if (!g_memory.alloc((kTables + 1u) * kPage)) return false;
    g_tables.init(g_memory.as<volatile uint64_t>(), g_memory.phys, kTables, (features.mmu >> 8) & 255u);
    g610::AddressSpaces spaces(g_regs, features, kpi_IODelay);
    if (!g_tables.map(kVa, g_memory.phys + kTables * kPage, kPage, true, false, true) || !spaces.install(kSpace, g_tables.root())) {
        klog("[ASTRO-GPU] no address space\n");
        return false;
    }
    auto *job = reinterpret_cast<volatile uint32_t *>(g_memory.uncached_va + kTables * kPage);
    auto *to = reinterpret_cast<volatile uint64_t *>(g_memory.uncached_va + kTables * kPage + 256u);
    gpu::write_value_job(job, kVa + 256u, kValue);
    platform::dsb_sy();
    begin = now_usec();
    const auto r = gpu::run(g_regs, gpu::kComputeSlot, kSpace, kVa, 100000u, kpi_IODelay);
    const uint64_t took = now_usec() - begin;
    platform::dsb_sy();
    const bool good = r == gpu::Result::Ok && *to == kValue;
    klog("[ASTRO-GPU] job %s in %llu us: result %u, exception %x, value %llx\n", good ? "ok" : "FAILED", took, unsigned(r), job[0], uint64_t(*to));
    if (g610::Fault fault{}; spaces.fault(kSpace, fault)) klog("[ASTRO-GPU] page fault %x at %llx\n", fault.status, fault.va);
    if (!spaces.install(kSpace, 0u) || !good) return false;
    return offer_gpu(g_regs, features);
}

} // namespace astro
