// SPDX-License-Identifier: MIT
/* WindowServer's pictures have 16-bit floating-point colours ("RGhA"), for brighter than white and darker than black. The panel
 * takes 8 bits: what is outside 0 to 1 is cut off. */
#pragma once
#include <stdint.h>

namespace astro {

constexpr uint32_t kHalfOne = 0x3c00u, kHalfStep = 2u; /* a value for each 4 of the 15360 between 0 and 1 is finer than 8 bits need */

/* A positive one below 1, in 255ths, rounded */
constexpr uint8_t half_to_8(uint32_t h) noexcept {
    const uint32_t exponent = h >> 10, shift = 26u - exponent;
    if (exponent < 5u) return 0u; /* far below half a step */
    return static_cast<uint8_t>((((1024u + (h & 1023u)) * 510u) + (1u << (shift - 1u))) >> shift);
}

struct HalfTable {
    uint8_t value[kHalfOne >> kHalfStep]{};
    constexpr HalfTable() noexcept {
        for (uint32_t i = 0u; i < sizeof(value); ++i)
            value[i] = half_to_8((i << kHalfStep) + (1u << kHalfStep) / 2u);
    }
};
inline constexpr HalfTable kHalfTable;

constexpr uint32_t half_8(uint32_t h) noexcept {
    return h < kHalfOne ? kHalfTable.value[h >> kHalfStep] : h & 0x8000u ? 0u : 255u;
}

/* Two words: red and green, blue and alpha. To BGRA, opaque. */
constexpr uint32_t half_pixel(uint32_t rg, uint32_t ba) noexcept {
    return 0xff000000u | half_8(rg & 0xffffu) << 16 | half_8(rg >> 16) << 8 | half_8(ba & 0xffffu);
}

/* The same with its alpha */
constexpr uint32_t half_pixel_alpha(uint32_t rg, uint32_t ba) noexcept {
    return (half_pixel(rg, ba) & 0xffffffu) | half_8(ba >> 16) << 24;
}

static_assert(half_8(0u) == 0u && half_8(0x3c00u) == 255u && half_8(0x3bffu) == 255u && half_8(0x4500u) == 255u && half_8(0xbc00u) == 0u);
static_assert(half_8(0x3800u) == 128u && half_8(0x3400u) == 64u && half_8(0x1c04u) == 1u); /* 0.5, 0.25, 1/255 */
static_assert(half_pixel(0x38003c00u, 0x3c000000u) == 0xffff8000u);

} // namespace astro
