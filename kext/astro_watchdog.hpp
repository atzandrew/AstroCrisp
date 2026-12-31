// SPDX-License-Identifier: MIT
#pragma once

namespace astro {
/* astro_watchdog=1: macOS feeds the watchdog, and watchdogd has the service that it wants, but only writes down what it sees.
 * astro_watchdog=2: as on a Mac: a service that does not answer is ended, and if that does not help, macOS panics. */
bool start_watchdog() noexcept;
} // namespace astro
