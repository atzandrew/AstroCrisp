// SPDX-License-Identifier: MIT
/* The Mali-G57's kernel driver (docs/gpu-driver-design.md). Only with astro_gpu=2: astro_gpu=1 is the old one */
#pragma once

namespace astro {

/* At boot, and before start_thermal(), which looks at the GPU's clock: gives it power. False: there is no GPU for it, or it is not asked for */
bool prepare_g57() noexcept;
/* After start_thermal() */
bool start_g57() noexcept;
/* Before macOS restarts or switches off: everything ends, and the GPU loses its power. Returns after 1.5 s in any case */
void stop_g57() noexcept;

} // namespace astro
