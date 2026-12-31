// SPDX-License-Identifier: MIT
/* The GPU at boot: give it power, start it, let it write one value to RAM, and then offer it to programs (astro_jobs.cpp). Its supply is on already and
 * stays as it is (boot/stage2.sh). Only with astro_gpu=1 in the boot-args. */
#include "astro_gpu.hpp"
#include "astro_gpu_power.hpp"
#include "gpu_hw.hpp"
#include "platform_helpers.hpp"

namespace astro {
using namespace malum;
namespace {

constexpr uint64_t kGpuPa = 0x13000000ull;
constexpr uint32_t kTables = 16u, kPage = 4096u, kSpace = 1u;
constexpr uint64_t kVa = 0x10000000ull, kValue = 0x4153'5452'4f43'5249ull;

MmioRegion g_regs;
platform::UncachedDmaRegion g_memory;
g610::Tables g_tables;

/* Writes `value` with a job. In the address space kSpace, which it leaves in place */
bool write_job(g610::AddressSpaces<MmioRegion, void (*)(unsigned)> &spaces, uint64_t value, bool say) noexcept {
    auto *job = reinterpret_cast<volatile uint32_t *>(g_memory.uncached_va + kTables * kPage);
    auto *to = reinterpret_cast<volatile uint64_t *>(g_memory.uncached_va + kTables * kPage + 256u);
    if (!spaces.install(kSpace, g_tables.root())) {
        klog("[ASTRO-GPU] no address space\n");
        return false;
    }
    gpu::write_value_job(job, kVa + 256u, value);
    platform::dsb_sy();
    const uint64_t begin = now_usec();
    const auto r = gpu::run(g_regs, gpu::kComputeSlot, kSpace, kVa, 100000u, kpi_IODelay);
    const uint64_t took = now_usec() - begin;
    platform::dsb_sy();
    const bool good = r == gpu::Result::Ok && *to == value;
    if (say || !good) klog("[ASTRO-GPU] job %s in %llu us: result %u, exception %x, value %llx\n", good ? "ok" : "FAILED", took, unsigned(r), job[0], uint64_t(*to));
    if (g610::Fault fault{}; spaces.fault(kSpace, fault)) klog("[ASTRO-GPU] page fault %x at %llx\n", fault.status, fault.va);
    return good;
}

/* astro_gpupower=N, a test with the GPU started: N times stopped, without power, with it again, started, and a job */
bool try_power(uint32_t times, g610::Features &features, g610::AddressSpaces<MmioRegion, void (*)(unsigned)> &spaces) noexcept {
    const uint64_t begin = now_usec();
    const uint32_t id = features.id;
    for (uint32_t i = 0u; i < times; ++i) {
        const bool stopped = gpu::stop(g_regs, kpi_IODelay);
        if (!stopped || !gpu_power(false) || !gpu_power(true)) {
            klog("[ASTRO-GPU] power test: round %u, %s\n", i, stopped ? "power" : "does not stop");
            return false;
        }
        const uint32_t now = g_regs.rd32(0x0);
        const auto r = now == id ? gpu::start(g_regs, features, kpi_IODelay) : gpu::Result::WrongGpu;
        if (r != gpu::Result::Ok || !write_job(spaces, kValue + i, false)) {
            klog("[ASTRO-GPU] power test: round %u, id %x, start %u\n", i, now, unsigned(r));
            return false;
        }
    }
    klog("[ASTRO-GPU] power test: %u times without power, each with a job after it, in %llu ms\n", times, (now_usec() - begin) / 1000u);
    return true;
}

} // namespace

bool start_gpu() noexcept {
    uint32_t enable = 0u;
    if (!kpi_PE_parse_boot_argn("astro_gpu", &enable, sizeof(enable)) || enable != 1u) return false;
    /* An access to a GPU without power would stop the bus */
    if (!prepare_gpu_power() || !gpu_power(true)) {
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
    g610::AddressSpaces<MmioRegion, void (*)(unsigned)> spaces(g_regs, features, kpi_IODelay);
    if (!g_tables.map(kVa, g_memory.phys + kTables * kPage, kPage, true, false, true) || !write_job(spaces, kValue, true)) return false;
    if (uint32_t times = 0u; kpi_PE_parse_boot_argn("astro_gpupower", &times, sizeof(times)) && times && times <= 10000u && !try_power(times, features, spaces)) return false;
    if (!spaces.install(kSpace, 0u)) return false;
    return offer_gpu(g_regs, features);
}

} // namespace astro
