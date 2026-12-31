// SPDX-License-Identifier: MIT
/* What Malum's network disk (drivers/rp1/netdisk.cpp) wants from the Ethernet driver, under the name of the file that it includes.
 * astro_net.cpp has the functions. */
#pragma once
#include <stdint.h>

namespace malum::eth {
void get_mac_address(uint8_t out_mac[6]) noexcept;
bool raw_prepare() noexcept;
bool raw_tx(const void *head, uint32_t head_len, const void *body, uint32_t body_len) noexcept; /* one frame; false: no room now */
void raw_kick() noexcept;
bool link_is_up() noexcept;
} // namespace malum::eth
