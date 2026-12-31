// SPDX-License-Identifier: MIT
#pragma once

namespace astro {
/* The Astro's own storage. astro_ufs=1 in the boot-args: for reading only. astro_ufs=2: macOS may write to its own partitions, too (astro_ufs.cpp).
 * After the startup disk is found, so that the startup disk's number stays as it is; before, if macOS starts from here (astro_ufs_root=1) */
bool start_ufs() noexcept;
/* The last before the board goes off or restarts */
void save_ufs() noexcept;
} // namespace astro
