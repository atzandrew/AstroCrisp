// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

/* All that this repository may ever write to the PMIC: asking its converter for a measurement, taking the request back, and letting go of the
 * power as the last step of a shutdown. The user has allowed these and no others, so do not add one here without asking. pmic_writes_test.cpp tries all the rest. */
namespace astro::pmic {

struct Write {
    uint32_t address, value;
};
constexpr Write kAskBattery{0x1208u, 1u}, kAskThermistor{0x1108u, 1u << 3};

constexpr bool may_write(uint32_t address, uint32_t value) noexcept {
    constexpr Write all[] = {kAskBattery, kAskThermistor};
    for (const Write &one : all)
        if (address == one.address && (value == one.value || value == 0u)) return true;
    return false;
}

/* PPCCTL0, bit 0: the PMIC keeps the board's power on while it is 1. Only switch_off() of astro_pwrap.cpp may ask this one */
constexpr uint32_t kPowerHold = 0xa08u, kHolds = 1u;
constexpr bool may_let_go(uint32_t address, uint32_t before, uint32_t value) noexcept {
    return address == kPowerHold && before == kHolds && value == 0u;
}

} // namespace astro::pmic
