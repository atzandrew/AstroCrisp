// SPDX-License-Identifier: MIT
/* The GPU's own power: the domains MFG0 to MFG6 in the MT6873's SPM, MFGPLL and the switch behind it. gpu_power.hpp has the registers and the order.
 * The supply stays on, as whoever ran before has left it, as only the PMIC could change it. */
#include "astro_gpu_power.hpp"
#include "gpu_power.hpp"
#include "platform_helpers.hpp"

namespace astro {
using namespace malum;
namespace {
using namespace mfg;

constexpr uint64_t kSpmPa = 0x10006000u, kInfraPa = 0x10001000u, kTopPa = 0x10000000u, kPllPa = 0x1000c000u;

MmioRegion g_spm, g_infra, g_top, g_pll;
IOLock *g_lock = nullptr;
bool g_ready = false, g_on = false, g_stuck = false;

uint32_t g_waited = 0u; /* for the hardware, in microseconds, without the time in which this thread had no core. With the lock */
void spin(uint32_t us) noexcept {
    g_waited += us;
    platform::dsb_sy();
    kpi_IODelay(us);
}

void tell(const char *when) noexcept {
    klog("[ASTRO-GPU] power %s: domains %x %x %x %x %x %x %x, status %x %x, bus %x %x %x, PLL %x %x, switch %x\n", when, g_spm.rd32(0x308), g_spm.rd32(0x30c), g_spm.rd32(0x310), g_spm.rd32(0x314),
         g_spm.rd32(0x318), g_spm.rd32(0x31c), g_spm.rd32(0x320), g_spm.rd32(soc::kStatus), g_spm.rd32(soc::kStatus2nd), g_infra.rd32(0x228), g_infra.rd32(0x258), g_infra.rd32(0x724),
         g_pll.rd32(kPll.base), g_pll.rd32(kPll.power), g_top.rd32(kSwitch));
}

/* A line at 1, 2, 4, 8, ... times: how long switching takes, and how much of the time since the first one the GPU was off */
void count(bool on, uint64_t begin, uint64_t took) noexcept {
    static uint64_t first, off_since, off_time, sum[2], longest[2], waited[2];
    static uint32_t times;
    sum[on] += took, waited[on] += g_waited;
    if (took > longest[on]) longest[on] = took;
    if (!on) {
        if (!first) first = begin;
        off_since = begin;
        return;
    }
    if (!first) return;
    off_time += begin - off_since;
    ++times;
    if (times & (times - 1u)) return;
    klog("[ASTRO-GPU] %u times without power, %llu %% of %llu s; off takes %llu us (longest %llu, %llu of it waiting), on %llu (%llu, %llu)\n", times, off_time * 100u / (begin - first + 1u), (begin - first) / 1000000u,
         sum[0] / times, longest[0], waited[0] / times, sum[1] / times, longest[1], waited[1] / times);
}

} // namespace

IOLock *gpu_clock_lock() noexcept {
    return g_lock;
}
bool gpu_clock_on() noexcept {
    return g_on;
}

bool prepare_gpu_power() noexcept {
    if (g_ready) return true;
    if (!g_lock) g_lock = kpi_IOLockAlloc();
    if (!g_lock || !g_spm.map(kSpmPa, 0x1000u) || !g_infra.map(kInfraPa, 0x1000u) || !g_top.map(kTopPa, 0x1000u) || !g_pll.map(kPllPa, 0x1000u)) return false;
    const State now = look(g_spm, g_infra, g_top, g_pll);
    tell(now == State::On ? "at boot, on" : now == State::Off ? "at boot, off" : "at boot, NOT as expected");
    if (now == State::Mixed) return false;
    g_on = now == State::On;
    return g_ready = true;
}

bool gpu_power(bool on) noexcept {
    if (!g_ready) return false;
    platform::ScopedIoLock guard(g_lock);
    if (g_stuck) return false;
    if (on == g_on) return true;
    static bool told[2];
    const uint64_t begin = now_usec();
    const char *why;
    g_waited = 0u;
    if (on) {
        clock_on(g_top, g_pll, spin);
        why = domains_on(g_spm, g_infra, spin);
    } else {
        why = domains_off(g_spm, g_infra, spin);
        if (!why) clock_off(g_top, g_pll, spin);
    }
    platform::dsb_sy();
    const uint64_t took = now_usec() - begin;
    count(on, begin, took);
    g_on = on && !why; /* after a failure to switch off the clock still runs, but nobody may use it */
    if (why) {
        g_stuck = true;
        klog("[ASTRO-GPU] no GPU any more: %s\n", why);
    }
    if (why || !told[on]) {
        told[on] = true;
        tell(on ? "on" : "off");
        klog("[ASTRO-GPU] switching %s took %llu us\n", on ? "on" : "off", took);
    }
    return !why;
}

} // namespace astro
