// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

/* How much the MT6360 may take from the USB port, and all that this repository may ever write to that chip: bits 7 to 2 of register 0x13,
 * (mA - 100) / 50, bits 1 and 0 as they were. The user has allowed 1.0 A while the phone is a USB device of a computer, and 1.5 A otherwise,
 * so do not add more without asking. charger_input_test.cpp tries all the rest. */
namespace astro::charger {

constexpr uint8_t kInput = 0x13u;
constexpr uint32_t kPlainMilliamperes = 500u, kDeviceMilliamperes = 1000u, kMostMilliamperes = 1500u;
constexpr int32_t kWarm = 450, kCoolAgain = 420; /* tenths of a degree */

constexpr uint8_t input_value(uint8_t before, uint32_t milliamperes) noexcept {
    return uint8_t((milliamperes - 100u) / 50u << 2 | (before & 3u));
}
constexpr uint32_t input_milliamperes(uint8_t value) noexcept {
    return 100u + (value >> 2) * 50u;
}
constexpr bool may_write(uint8_t at, uint8_t before, uint8_t value) noexcept {
    return at == kInput && (value == input_value(before, kPlainMilliamperes) || value == input_value(before, kDeviceMilliamperes) || value == input_value(before, kMostMilliamperes));
}

/* What the other end of a USB-C cable offers, from the port chip's ROLE_CONTROL (0x1a) and CC_STATUS (0x1d): 0 nothing or unknown, 1 what USB itself
 * allows, 2 1.5 A, 3 3 A. It is only an offer where this side is the one that takes power */
constexpr uint32_t offer(uint8_t role, uint8_t seen, uint32_t pin) noexcept {
    const bool takes = role >> 6 & 1u ? (seen >> 4 & 1u) != 0u : (role >> 2u * pin & 3u) == 2u;
    return takes ? seen >> 2u * pin & 3u : 0u;
}
constexpr uint32_t best_offer(uint8_t role, uint8_t seen) noexcept {
    const uint32_t one = offer(role, seen, 0u), two = offer(role, seen, 1u);
    return one > two ? one : two;
}

/* More than the plain 500 mA only with power from outside, an offer of at least 1.5 A and a battery that is not warm */
constexpr uint32_t wanted_milliamperes(bool outside, uint32_t offered, bool usb_device, bool warm) noexcept {
    if (!outside || offered < 2u || warm) return kPlainMilliamperes;
    return usb_device ? kDeviceMilliamperes : kMostMilliamperes;
}
/* Unknown temperatures count as warm. Between the two limits it stays as it was */
constexpr bool is_warm(bool before, bool known, int32_t tenths) noexcept {
    return !known || tenths >= kWarm || (before && tenths > kCoolAgain);
}

} // namespace astro::charger
