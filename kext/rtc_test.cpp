// SPDX-License-Identifier: MIT
/* c++ -std=c++20 kext/rtc_test.cpp -o /tmp/rtc_test && /tmp/rtc_test */
#include "rtc_time.hpp"
#include <cstdio>
#include <ctime>

int main() {
    unsigned wrong = 0;
    for (time_t t = 43200; t < 3976214400; t += 86399) { /* until 2095, each day at another second */
        tm at{};
        gmtime_r(&t, &at);
        const uint16_t chip[] = {uint16_t(at.tm_sec), uint16_t(at.tm_min), uint16_t(at.tm_hour), uint16_t(at.tm_mday), 1, uint16_t(at.tm_mon + 1), uint16_t(at.tm_year + 1900 - 1968)};
        wrong += astro::rtc_seconds(chip) != uint64_t(t);
    }
    constexpr uint16_t bad[] = {0, 0, 0, 29, 1, 2, 59}, zero[7] = {}; /* 29 February 2027 */
    wrong += astro::rtc_seconds(bad) != 0 || astro::rtc_seconds(zero) != 0;
    std::printf(wrong ? "%u wrong\n" : "right\n", wrong);
    return wrong != 0;
}
