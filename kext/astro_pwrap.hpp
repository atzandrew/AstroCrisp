// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

/* Reading the registers of the PMIC, a MediaTek MT6359P. There is no way to write just any of them, on purpose: a wrong bit there can switch
 * off the memory or the reset with which a hung board is saved. */
namespace astro::pmic {

/* True if the PMIC is there and answers. Safe to call often, and from several threads */
bool start() noexcept;

/* One 16-bit register, at an even address. Takes some microseconds. Holds a lock and may sleep: never from an interrupt handler */
bool read(uint32_t address, uint16_t &value) noexcept;

/* What the PMIC's converter can measure of the battery. It does so only when asked, and asking is a write to the PMIC: one of
 * those that the user has allowed (pmic_writes.hpp), not more often than every 30 s. It sleeps for some milliseconds. False: something was not
 * as it has to be, and then it stays false */
struct BatteryReading {
    int32_t millivolts, milliamperes; /* more than 0 goes into the battery */
    int32_t thermistor_millivolts;
};
bool measure_battery(BatteryReading &reading) noexcept;
bool may_measure() noexcept;

/* The very last step of a shutdown: tells the PMIC to let go of the power, and does not come back if it does. It comes back after a second if
 * the board still has power, as with a charger. May sleep */
void switch_off() noexcept;

} // namespace astro::pmic
