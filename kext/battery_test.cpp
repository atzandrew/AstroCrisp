// SPDX-License-Identifier: MIT
/* c++ -std=c++20 kext/battery_test.cpp -o /tmp/battery_test && /tmp/battery_test */
#include "battery_level.hpp"
#include <cstdio>

using namespace astro;
static unsigned wrong = 0;
static void expect(const char *what, int32_t is, int32_t from, int32_t to) {
    if (is >= from && is <= to) return;
    ++wrong;
    std::printf("%s: %d, not %d to %d\n", what, is, from, to);
}

int main() {
    for (const Warmth &table : kWarmth)
        for (uint32_t i = 0; i < kLevels; ++i) expect("a table's own level", level(table.tenths_mv[i], table.celsius), kLevel[i] * 10 - 1, kLevel[i] * 10 + 1);
    for (int32_t celsius = -20; celsius <= 60; ++celsius)
        for (int32_t mv = 33000, last = 0; mv < 45000; mv += 7) {
            const int32_t now = level(mv, celsius);
            if (now < last || now > 1000) ++wrong;
            last = now;
        }
    int32_t tenths = 0;
    expect("room", thermistor(907, tenths), 1, 1);
    expect("room's temperature", tenths, 210, 220); /* docs/pmic-plan.md of astro-linux618 has 21.4 */
    expect("25 degrees", thermistor(824, tenths) ? tenths : -999, 248, 252);
    expect("0 degrees", thermistor(1488, tenths) ? tenths : -999, -3, 3);
    expect("no thermistor", thermistor(2795, tenths), 0, 0);
    expect("a short circuit", thermistor(5, tenths), 0, 0);
    expect("resistance", resistance(25), 105, 105);
    Level battery;
    int32_t shown = 0;
    for (int i = 0; i < 12; ++i) shown = battery.update(3850 - 100, -500, 25); /* at rest it has 3.85 V, and 200 milliohms; the load never changes, so there is nothing to learn from */
    expect("under load", shown, 54, 56);
    expect("a jump up while it is emptied", battery.update(4200, -500, 25), shown, shown);
    /* What the Astro measured in two starts, each 30 s, right after macOS had started, and what Debian said just before. Little goes out in this
     * time, so the level has to stay where it is */
    static constexpr int32_t first[][3] = {{4315, 54, 25}, {4218, -214, 26}, {4187, -379, 26}, {4136, -469, 26}, {4147, -531, 27}, {4250, -151, 25}, {4182, -288, 26}, {4203, -145, 26}, {4260, -111, 26}, {4272, 15, 25}};
    static constexpr int32_t second[][3] = {{4304, -2, 25}, {4186, 36, 25}, {4143, -575, 26}, {4213, -341, 25}, {4191, -180, 25}, {4176, -194, 25}, {4261, -40, 25}, {4232, -43, 25}, {4296, 220, 25}};
    const auto start = [](const auto &real, int32_t debian) {
        Level astro;
        for (const auto &one : real) {
            const int32_t now = astro.update(one[0], one[1], one[2]);
            std::printf("%d mV %d mA: %d percent, %d milliohms%s\n", one[0], one[1], now, astro.milliohms(one[2]), astro.settled() ? "" : ", not shown");
            if (astro.settled()) expect("a start's level", now, debian - 2, debian + 2);
        }
    };
    start(first, 92);
    start(second, 89);
    std::printf(wrong ? "%u wrong\n" : "right\n", wrong);
    return wrong != 0;
}
