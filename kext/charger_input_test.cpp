// SPDX-License-Identifier: MIT
/* c++ -std=c++20 kext/charger_input_test.cpp -o /tmp/charger_input_test && /tmp/charger_input_test */
#include "charger_input.hpp"
#include <cstdio>

using namespace astro::charger;

int main() {
    unsigned wrong = 0, allowed = 0;
    const auto check = [&](bool right, const char *what) {
        if (!right) ++wrong, std::printf("WRONG: %s\n", what);
    };
    for (unsigned at = 0; at < 256; ++at)
        for (unsigned value = 0; value < 256; ++value) allowed += may_write(uint8_t(at), 0x22u, uint8_t(value));
    check(allowed == 3 && may_write(0x13u, 0x22u, 0x22u) && may_write(0x13u, 0x22u, 0x4au) && may_write(0x13u, 0x22u, 0x72u), "the three values");
    for (unsigned before = 0; before < 256; ++before)
        for (unsigned value = 0; value < 256; ++value)
            if (may_write(0x13u, uint8_t(before), uint8_t(value))) check((before & 3u) == (value & 3u) && input_milliamperes(uint8_t(value)) <= 1500u, "low bits, limit");
    check(best_offer(0x0au, 0x03u) == 3u && best_offer(0x0au, 0x08u) == 2u && best_offer(0x0au, 0x01u) == 1u && best_offer(0x05u, 0x03u) == 0u, "offers");
    for (unsigned n = 0; n < 32; ++n) {
        const bool outside = n & 1u, device = n & 2u, warm = n & 4u;
        const unsigned offered = n >> 3;
        const unsigned right = outside && !warm && offered >= 2u ? device ? 1000u : 1500u : 500u;
        check(wanted_milliamperes(outside, offered, device, warm) == right, "the choice");
    }
    check(is_warm(false, false, 250) && is_warm(false, true, 450) && !is_warm(false, true, 449) && is_warm(true, true, 421) && !is_warm(true, true, 420), "warm");
    std::printf("%s: %u values may be written\n", wrong ? "WRONG" : "right", allowed);
    return wrong != 0;
}
