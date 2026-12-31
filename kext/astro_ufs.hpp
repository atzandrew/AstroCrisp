// SPDX-License-Identifier: MIT
#pragma once

namespace astro {
/* The Astro's own storage, for reading only. Needs astro_ufs=1 in the boot-args and linux/keep_ufs.c. After the startup disk is found, so
 * that the startup disk's number stays as it is */
bool start_ufs() noexcept;
} // namespace astro
