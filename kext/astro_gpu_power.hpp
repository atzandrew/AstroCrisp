// SPDX-License-Identifier: MIT
#pragma once
#include "vma2_kpi.hpp"

namespace astro {

/* At boot, by whoever comes first. True if the GPU has power now, or can get it from gpu_power() */
bool prepare_gpu_power() noexcept;

/* The GPU's domains and its clock. Off only when nothing runs on it, its caches are off and its interrupts are disabled: then its registers are gone, and
 * reading one hangs the bus. False: it did not work, and the GPU must not be touched. May wait for a lock */
bool gpu_power(bool on) noexcept;

/* For the one who sets the rate of its PLL (astro_thermal.cpp): with this lock held gpu_clock_on() does not change. While the clock is off, only the
 * register for the rate may be written, which then counts from the next start on */
malum::IOLock *gpu_clock_lock() noexcept;
bool gpu_clock_on() noexcept;

} // namespace astro
