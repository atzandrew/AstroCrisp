// SPDX-License-Identifier: MIT
#pragma once
/* The clocks of the Astro's storage controller, from the PLL to the gates. Linux switches all of them off whenever the storage rests, and an access to
 * the controller without them stops the bus for good (seen on the Astro, 2026-12-31). So on() reads back every step and stops at the first that is not
 * as it should be. Registers: Linux's clk-mt8192*.c; the values: the Astro under Debian, resting and busy. No kernel in here, for ufs_test.cpp. */
#include "soc_power.hpp"

namespace astro::ufs {

inline constexpr uint64_t kTopPa = 0x10000000u, kPllPa = 0x1000c000u; /* topckgen, apmixedsys; infracfg comes from the device tree */
inline constexpr soc::Pll kStoragePll = {0x350, 0x35c, 0x354, 0u, 0u}; /* msdcpll, 384 MHz */
/* Two switches in one register: the controller's clock (from msdcpll) and that of its AES part (from univpll, which always runs). Set stops them */
inline constexpr uint32_t kSwitches = 0xd0u, kSwitchesClear = 0xd8u, kStopped = 1u << 31 | 1u << 23, kSources = 7u << 24 | 7u << 16, kAsLinux = 6u << 24 | 6u << 16;
/* Gates; set is off: the link, its reference, the controller, its AES part */
inline constexpr uint32_t kGatesClear = 0xa8u, kGates = 0xacu, kNeeded = 1u << 11 | 1u << 13 | 1u << 28 | 1u << 29;

/* Null, or what is not right */
template <class Top, class Pll, class Infra, class Wait> const char *clocks_on(Top &top, Pll &plls, Infra &infra, Wait wait) noexcept {
    if ((top.rd32(kSwitches) & kSources) != kAsLinux) return "its clocks come from somewhere else than under Linux";
    if (!soc::pll_is_on(plls, kStoragePll) || (plls.rd32(kStoragePll.power) & 3u) != 1u) soc::pll_on(plls, kStoragePll, soc::kKeepValue, wait);
    if (!soc::pll_is_on(plls, kStoragePll) || (plls.rd32(kStoragePll.power) & 3u) != 1u) return "its PLL does not start";
    if (top.rd32(kSwitches) & kStopped) top.wr32(kSwitchesClear, kStopped);
    if (top.rd32(kSwitches) & kStopped) return "its clocks do not start";
    if (infra.rd32(kGates) & kNeeded) infra.wr32(kGatesClear, kNeeded);
    if (infra.rd32(kGates) & kNeeded) return "its gates do not open";
    wait(10u);
    return nullptr;
}

} // namespace astro::ufs
