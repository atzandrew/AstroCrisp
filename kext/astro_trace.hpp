// SPDX-License-Identifier: MIT
/* Marks in macOS's own kernel trace, so that pictures and GPU jobs are on one line of time with every thread:
 *   ktrace trace -N -f S0x05f0,S0x0140
 * They cost next to nothing while nobody traces. gpu/profile/ makes a report of them. */
#pragma once
#include "astro_addresses.h" /* made by build.py */
#include <stdint.h>

namespace astro::trace {

enum Mark : uint32_t { kSwap = 1u, kDraw, kPanel, kJob, kShown, kSubmit, kLook }; /* DBG_IOKIT, a subclass that macOS does not use. From kLook on: gpu_look.hpp, with astro_look=1 */
enum Kind : uint32_t { kAt = 0u, kBegin = 1u, kEnd = 2u };

inline void mark(Mark what, Kind kind, uint64_t a = 0u, uint64_t b = 0u, uint64_t c = 0u, uint64_t d = 0u) noexcept {
    reinterpret_cast<void (*)(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(ASTRO_KERNEL_DEBUG)(0x05f00000u | what << 2 | kind, a, b, c, d, 0u);
}

} // namespace astro::trace
