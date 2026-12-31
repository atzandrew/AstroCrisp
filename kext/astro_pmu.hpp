// SPDX-License-Identifier: MIT
#pragma once

namespace astro {
/* Tells macOS that the MT6359P is the board's primary power management chip. Only if the chip has answered with its id. Safe to call twice.
 * astro_pmu=1. It only reads */
bool start_pmu() noexcept;
} // namespace astro
