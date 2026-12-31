// SPDX-License-Identifier: MIT
#pragma once

namespace astro {
/* The Astro's own keyboard, with the boot argument astro_keys=1. From a thread. False if it is not switched on or not there: then the EL2 stub
 * still has it */
bool start_keyboard() noexcept;
} // namespace astro
