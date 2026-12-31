// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

namespace astro::smc {

/* Something with a temperature, under the name by which macOS's programs know such a value. Thousandths of a degree, false while there is none */
struct Key {
    uint32_t name;
    uint32_t sensor;
};
using Read = bool (*)(uint32_t sensor, int32_t &milli);

/* macOS's service for the values of a Mac's controller, with these and no others. Not with astro_smc=0. `keys` has to stay */
bool publish(const Key *keys, uint32_t count, Read read) noexcept;

constexpr uint32_t name(const char (&text)[5]) noexcept {
    return uint32_t(uint8_t(text[0])) << 24 | uint32_t(uint8_t(text[1])) << 16 | uint32_t(uint8_t(text[2])) << 8 | uint8_t(text[3]);
}

} // namespace astro::smc
