// SPDX-License-Identifier: MIT
/* Made by gpu/native/test/dummy_job.c with the packers of Mesa's src/panfrost (MIT): do not edit.
 *
 * The first job after each start of the GPU (erratum TTRX-3485): a fragment job over 128 tiles of 16 x 16 pixels that runs no shader and writes nothing. It
 * has to run without progress in its header (CONFIG bit 15), or it would count as done the next time. */
#pragma once
#include <stdint.h>

namespace astro::g57 {

inline constexpr uint32_t kDummyBytes = 576;

/* To zeroed memory of the GPU at `gpu`, a multiple of 128. That is also the chain's address */
inline void write_dummy(volatile uint32_t *to, uint64_t gpu) noexcept {
    constexpr struct { uint16_t word; uint32_t value; } kWords[] = {
        {4, 0x10012u}, {9, 0x7000fu}, {40, 0x7f00ffu}, {42, 0x7f00ffu}, {43, 0x5080u}, {44, 0x10000u}, {64, 0x4000000u}, {65, 0x100u},
        {80, 0x800080u}, {112, 0x800080u}};
    constexpr struct { uint16_t word; uint16_t offset; } kAddresses[] = {{10, 129}, {36, 320}};
    for (uint32_t i = 0u; i < kDummyBytes / 4u; ++i)
        to[i] = 0u;
    for (const auto &w : kWords)
        to[w.word] = w.value;
    for (const auto &w : kAddresses) {
        to[w.word] = uint32_t(gpu + w.offset);
        to[w.word + 1u] = uint32_t((gpu + w.offset) >> 32);
    }
}

} // namespace astro::g57
