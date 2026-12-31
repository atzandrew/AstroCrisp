// SPDX-License-Identifier: MIT
#pragma once
namespace astro {
/* The MT6873's own Wi-Fi. astro_wifi=1: only looks whether the chip has power. 2: takes it as Linux has left it, starts
 * its firmware and scans. 3: the same after a start of the whole chip of our own. Else nothing */
bool start_wlan() noexcept;
} // namespace astro
