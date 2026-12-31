// SPDX-License-Identifier: MIT
#pragma once
/* The Mali-G57's own power in the MT6873: seven domains inside each other and one PLL. Only the order, for astro_gpu_power.cpp and gpu_power_test.cpp;
 * how a domain or a PLL switches is in soc_power.hpp. The supply stays on: it belongs to the PMIC, which nothing here touches.
 *
 * Registers and bits: Linux's mt8192-pm-domains.h and clk-mt8192*.c (facts only). */
#include "soc_power.hpp"

namespace astro::mfg {

inline constexpr uint32_t kSramOff = 1u << 8, kSramIsOff = 1u << 12;

/* MFG0, MFG1 with the way to the bus, and MFG2 to MFG6 with the shader cores */
inline constexpr soc::Domain kDomains[] = {
    {0x308, 2, kSramOff, kSramIsOff, {}},
    {0x30c, 3, kSramOff, kSramIsOff, {{0x2a8, 0x2ac, 0x258, 1u << 21, false}, {0x714, 0x718, 0x724, 3u << 5, false}, {0x2a0, 0x2a4, 0x228, 3u << 21, false}, {0x714, 0x718, 0x724, 1u << 7, false}}},
    {0x310, 4, kSramOff, kSramIsOff, {}},
    {0x314, 5, kSramOff, kSramIsOff, {}},
    {0x318, 6, kSramOff, kSramIsOff, {}},
    {0x31c, 7, kSramOff, kSramIsOff, {}},
    {0x320, 8, kSramOff, kSramIsOff, {}},
};
inline constexpr uint32_t kCount = sizeof(kDomains) / sizeof(kDomains[0]);
inline constexpr soc::Pll kPll = {0x268, 0x274, 0x26c, 0u, 0u};
/* The switch before the GPU: its PLL, or 26 MHz while that is off or changes. Registers of topckgen that set and clear bits */
inline constexpr uint32_t kSwitch = 0x50, kSwitchSet = 0x54, kSwitchClear = 0x58, kFromPll = 1u << 18;

enum class State { On, Off, Mixed };

/* Before the first write: is everything exactly as Linux has it with the GPU on, or as it is before Linux switches it on. Nothing else is safe to go on from */
inline constexpr uint32_t kControl = 0x111fu, kControlOn = 0xdu, kControlOff = 0x1112u;
template <class Spm, class Infra, class Top, class Pll> State look(Spm &spm, Infra &infra, Top &top, Pll &plls) noexcept {
    uint32_t on = 0u, off = 0u;
    bool open = true;
    for (const auto &d : kDomains) {
        const uint32_t control = spm.rd32(d.control) & kControl;
        on += soc::domain_is_on(spm, d) && control == kControlOn;
        off += soc::domain_is_off(spm, d) && control == kControlOff;
        for (const auto &p : d.protect)
            open &= !p.mask || !(infra.rd32(p.status) & p.mask);
    }
    if (on == kCount && open && soc::pll_is_on(plls, kPll) && (plls.rd32(kPll.power) & 3u) == 1u && top.rd32(kSwitch) & kFromPll) return State::On;
    return off == kCount ? State::Off : State::Mixed;
}

/* Null, or what went wrong. Then the GPU must not be touched any more. The clock comes first and goes last, as a domain needs it for its own steps */
template <class Spm, class Infra, class Wait> const char *domains_on(Spm &spm, Infra &infra, Wait wait) noexcept {
    for (const auto &d : kDomains)
        if (const char *const why = soc::domain_on(spm, infra, d, wait)) return why;
    return nullptr;
}
template <class Spm, class Infra, class Wait> const char *domains_off(Spm &spm, Infra &infra, Wait wait) noexcept {
    for (uint32_t i = kCount; i-- > 0u;)
        if (const char *const why = soc::domain_off(spm, infra, kDomains[i], wait)) return why;
    return nullptr;
}
template <class Top, class Pll, class Wait> void clock_on(Top &top, Pll &plls, Wait wait) noexcept {
    top.wr32(kSwitchClear, kFromPll);
    soc::pll_on(plls, kPll, soc::kKeepValue, wait);
    top.wr32(kSwitchSet, kFromPll);
    wait(1u);
}
template <class Top, class Pll, class Wait> void clock_off(Top &top, Pll &plls, Wait wait) noexcept {
    top.wr32(kSwitchClear, kFromPll);
    wait(1u);
    soc::pll_off(plls, kPll);
}

} // namespace astro::mfg
