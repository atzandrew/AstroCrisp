// SPDX-License-Identifier: MIT
#pragma once

namespace astro {
/* Tells the EL2 stub when macOS panics (boot/panic.h). Safe to call twice */
bool start_panic_notice() noexcept;
} // namespace astro
