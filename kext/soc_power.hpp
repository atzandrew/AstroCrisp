// SPDX-License-Identifier: MIT
#pragma once
/* The MT6873's power domains (SPM) and PLLs, each with a table entry of its user's. No kernel in here: soc_power_test.cpp has it work with a model.
 *
 * Only switches inside the SoC. Supplies and their voltages (PMIC) are the caller's, before domain_on() and after domain_off().
 * Each function returns null, or what did not answer. It stops right there and undoes nothing: the caller has to leave the block alone from then on,
 * as reading a block without power or clock hangs the bus.
 *
 * Blocks: rd32(offset), wr32(offset, value). wait(us) may be called with a lock held, so it has to spin. */
#include <stdint.h>

namespace astro::soc {

/* Bits of a domain's control register in SPM */
inline constexpr uint32_t kResetOff = 1u << 0, kIsolated = 1u << 1, kOn = 1u << 2, kOn2nd = 1u << 3, kClockOff = 1u << 4;
inline constexpr uint32_t kStatus = 0x16c, kStatus2nd = 0x170;

/* Bus protection in infracfg: the bus stops asking a domain that is off */
struct Protect {
    uint16_t set, clear, status;
    uint32_t mask; /* 0: no entry */
    bool shared;   /* other domains hold the same bits, so that they may stay set after the release */
};

struct Domain {
    uint16_t control;
    uint8_t status_bit;
    uint32_t sram_off, sram_is_off; /* in the control register; 0 without SRAM */
    Protect protect[5];             /* in the order of switching off */
};

struct Pll {
    uint16_t base, power, value; /* value: feedback and post divider, with the bit that makes a change count */
    uint32_t enable_mask;        /* besides bit 0 */
    uint32_t reset_bar;          /* 0: none */
};
inline constexpr uint32_t kPllChange = 1u << 31, kKeepValue = 0;

inline constexpr uint32_t kTries = 1000u; /* of 10 us */

/* Asks first, so that an answer that is there costs nothing */
template <class Block, class Wait> bool settles(Block &block, uint32_t at, uint32_t mask, uint32_t wanted, Wait &wait) noexcept {
    for (uint32_t i = 0; (block.rd32(at) & mask) != wanted; ++i) {
        if (i == kTries) return false;
        wait(10u);
    }
    return true;
}
template <class Block> void set_bits(Block &block, uint32_t at, uint32_t bits) noexcept { block.wr32(at, block.rd32(at) | bits); }
template <class Block> void clear_bits(Block &block, uint32_t at, uint32_t bits) noexcept { block.wr32(at, block.rd32(at) & ~bits); }

/* Both registers have to agree. In between it counts as neither on nor off */
template <class Spm> bool domain_is_on(Spm &spm, const Domain &d) noexcept { return spm.rd32(kStatus) & spm.rd32(kStatus2nd) & 1u << d.status_bit; }
template <class Spm> bool domain_is_off(Spm &spm, const Domain &d) noexcept { return !((spm.rd32(kStatus) | spm.rd32(kStatus2nd)) & 1u << d.status_bit); }

struct NoClocks {
    void operator()() const noexcept {}
};

/* clocks(): the gates inside the domain that its SRAM and its bus need. They can be reached only once it has power */
template <class Spm, class Infra, class Wait, class Clocks = NoClocks>
const char *domain_on(Spm &spm, Infra &infra, const Domain &d, Wait wait, Clocks clocks = {}) noexcept {
    set_bits(spm, d.control, kOn);
    set_bits(spm, d.control, kOn2nd);
    const uint32_t bit = 1u << d.status_bit;
    if (!settles(spm, kStatus, bit, bit, wait) || !settles(spm, kStatus2nd, bit, bit, wait)) return "the domain does not switch on";
    clear_bits(spm, d.control, kClockOff);
    clear_bits(spm, d.control, kIsolated);
    set_bits(spm, d.control, kResetOff);
    clocks();
    if (d.sram_off) {
        clear_bits(spm, d.control, d.sram_off);
        if (!settles(spm, d.control, d.sram_is_off, 0u, wait)) return "the domain's SRAM does not switch on";
    }
    for (uint32_t i = 5u; i-- > 0u;) {
        const Protect &p = d.protect[i];
        if (!p.mask) continue;
        infra.wr32(p.clear, p.mask);
        if (!p.shared && !settles(infra, p.status, p.mask, 0u, wait)) return "the bus stays protected";
    }
    return nullptr;
}

/* Nothing may be under way in the domain */
template <class Spm, class Infra, class Wait, class Clocks = NoClocks>
const char *domain_off(Spm &spm, Infra &infra, const Domain &d, Wait wait, Clocks clocks = {}) noexcept {
    for (const Protect &p : d.protect) {
        if (!p.mask) continue;
        infra.wr32(p.set, p.mask);
        if (!settles(infra, p.status, p.mask, p.mask, wait)) return "the bus does not let go";
    }
    if (d.sram_off) {
        set_bits(spm, d.control, d.sram_off);
        if (!settles(spm, d.control, d.sram_is_off, d.sram_is_off, wait)) return "the domain's SRAM does not switch off";
    }
    clocks();
    set_bits(spm, d.control, kIsolated);
    set_bits(spm, d.control, kClockOff);
    clear_bits(spm, d.control, kResetOff);
    clear_bits(spm, d.control, kOn2nd);
    clear_bits(spm, d.control, kOn);
    const uint32_t bit = 1u << d.status_bit;
    if (!settles(spm, kStatus, bit, 0u, wait) || !settles(spm, kStatus2nd, bit, 0u, wait)) return "the domain does not switch off";
    return nullptr;
}

template <class Apmixed> bool pll_is_on(Apmixed &apmixed, const Pll &pll) noexcept { return apmixed.rd32(pll.base) & 1u; }

/* value: kKeepValue leaves the rate to whoever set it */
template <class Apmixed, class Wait> void pll_on(Apmixed &apmixed, const Pll &pll, uint32_t value, Wait wait) noexcept {
    set_bits(apmixed, pll.power, 1u);
    wait(1u);
    clear_bits(apmixed, pll.power, 2u); /* isolation */
    wait(1u);
    if (value != kKeepValue) apmixed.wr32(pll.value, value | kPllChange);
    set_bits(apmixed, pll.base, 1u);
    if (pll.enable_mask) set_bits(apmixed, pll.base, pll.enable_mask);
    wait(20u);
    if (pll.reset_bar) set_bits(apmixed, pll.base, pll.reset_bar);
}

template <class Apmixed> void pll_off(Apmixed &apmixed, const Pll &pll) noexcept {
    if (pll.reset_bar) clear_bits(apmixed, pll.base, pll.reset_bar);
    if (pll.enable_mask) clear_bits(apmixed, pll.base, pll.enable_mask);
    clear_bits(apmixed, pll.base, 1u);
    set_bits(apmixed, pll.power, 2u);
    clear_bits(apmixed, pll.power, 1u);
}

} // namespace astro::soc
