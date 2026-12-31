/* SPDX-License-Identifier: MIT */
/* The display's side for the GPU's driver, which draws WindowServer's pictures into the panel's. The way of working is Malum's (rk3588_display.hpp) */
#pragma once
#include "vma2_kpi.hpp"

namespace astro {
bool start_display() noexcept;

namespace display {

struct BackBuffer {
    uint64_t ticket, phys, bytes;
    uint32_t plane, width, height, stride;
};
malum::IOReturn reserve_back(uint64_t swap, BackBuffer &back) noexcept;
/* Only when the GPU has no access to it any more */
malum::IOReturn release_back(uint64_t ticket, bool show) noexcept;
malum::IOReturn wait_swap(uint64_t previous, uint32_t timeout_us, uint64_t *out) noexcept;
uint8_t *picture_memory(uint64_t n, uint64_t &pa) noexcept;

} // namespace display
} // namespace astro
