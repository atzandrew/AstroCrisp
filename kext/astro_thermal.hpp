// SPDX-License-Identifier: MIT
#pragma once

namespace astro {

/* The temperature sensors, and the clocks of the cores and the GPU. Only with astro_thermal=1 */
bool start_thermal() noexcept;

/* Around each job of the GPU, in any thread and as many at a time as you like. The first one gives the GPU its full clock, as far as the
 * temperature allows, which takes about 25 us. A while after the last one it gets its slowest. Without the driver above they do nothing. */
void gpu_begins() noexcept;
void gpu_ends() noexcept;

} // namespace astro
