// SPDX-License-Identifier: MIT
/* c++ -std=c++20 kext/pmic_writes_test.cpp -o /tmp/pmic_writes_test && /tmp/pmic_writes_test */
#include "pmic_writes.hpp"
#include <cstdio>
#include <initializer_list>

using astro::pmic::may_let_go;
using astro::pmic::may_write;

int main() {
    unsigned allowed = 0;
    /* Each address, also those beyond 16 bits and with the wrapper's write bit in them, with each 16-bit value */
    for (uint32_t address = 0; address < 0x4000u; ++address)
        for (uint32_t value = 0; value < 0x10000u; ++value) allowed += may_write(address, value);
    for (uint32_t bit = 14; bit < 32; ++bit)
        for (const uint32_t address : {0x1208u, 0x1108u})
            for (const uint32_t value : {0u, 1u, 8u}) allowed += may_write(address | 1u << bit, value) + (bit > 15 && may_write(address, value | 1u << bit));
    unsigned last = 0;
    for (uint32_t address = 0; address < 0x4000u; ++address)
        for (uint32_t value = 0; value < 0x10000u; ++value) last += may_let_go(address, 1u, value);
    for (uint32_t before = 0; before < 0x10000u; ++before) last += before != 1u && may_let_go(0xa08u, before, 0u);
    const bool right = last == 1 && may_let_go(0xa08u, 1u, 0u) && !may_write(0xa08u, 0u) && allowed == 4 && may_write(0x1208u, 1u) && may_write(0x1208u, 0u) && may_write(0x1108u, 8u) && may_write(0x1108u, 0u) &&
                       !may_write(0x0a12u, 0x21e0u) && !may_write(0x91cu, 5u);
    std::printf("%s: %u writes are allowed\n", right ? "right" : "WRONG", allowed);
    return !right;
}
