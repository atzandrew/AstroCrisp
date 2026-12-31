// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

/* The PMIC's clock: seconds, minutes, hours, day, weekday, month, year, a register each. The boot loader and the vendor's kernel count the
 * years from 1968 and Linux on the Astro does as well. The date is UTC. */
namespace astro {

constexpr uint32_t kRtcRegisters = 7u, kRtcFirstYear = 1968u;

/* Seconds since 1970, or 0 if that is no date */
constexpr uint64_t rtc_seconds(const uint16_t (&at)[kRtcRegisters]) noexcept {
    const uint32_t second = at[0] & 0x3fu, minute = at[1] & 0x3fu, hour = at[2] & 0x1fu, day = at[3] & 0x1fu, month = at[5] & 0xfu, year = kRtcFirstYear + (at[6] & 0x7fu);
    constexpr uint32_t before[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 365};
    const bool leap = !(year % 4u) && (year % 100u || !(year % 400u));
    if (second > 59u || minute > 59u || hour > 23u || month < 1u || month > 12u || year < 1970u) return 0u;
    if (day < 1u || day > before[month] - before[month - 1u] + (leap && month == 2u)) return 0u;
    const uint32_t last = year - 1u;
    const uint64_t days = uint64_t(last * 365u + last / 4u - last / 100u + last / 400u) - 719162u + before[month - 1u] + (leap && month > 2u) + day - 1u;
    return ((days * 24u + hour) * 60u + minute) * 60u + second;
}

} // namespace astro
