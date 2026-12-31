// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

/* The battery's level from its voltage. The voltage at rest says how full it is. Under load the battery's resistance takes some of it away, so
 * that is added again. Its tables are those that the vendor measured, from the Astro's own device tree (bat_gm30). */
namespace astro {

constexpr uint32_t kLevels = 25u, kWarmths = 5u;
constexpr int32_t kLevel[kLevels] = {100, 95, 90, 85, 80, 75, 70, 65, 60, 55, 50, 45, 40, 35, 30, 25, 20, 15, 10, 5, 4, 3, 2, 1, 0};
struct Warmth {
    int32_t celsius, milliohms, milliampere_hours;
    int32_t tenths_mv[kLevels]; /* at rest, for each level */
};
/* The resistance is of the battery at that temperature, with 15 milliohms of the board. The first one is the battery's design */
constexpr Warmth kWarmth[kWarmths] = {
    {-10, 1075, 2745, {43901, 43315, 42846, 42416, 42007, 41627, 41246, 40868, 40544, 40069, 39629, 39313, 39093, 38862, 38637, 38434, 38256, 38102, 37973, 37866, 37848, 37816, 37114, 35516, 34000}},
    {0, 594, 4566, {43954, 43170, 42502, 41866, 41266, 40708, 39992, 39400, 38967, 38578, 38282, 38048, 37861, 37732, 37705, 37338, 36943, 36556, 34652, 34446, 34412, 34379, 34284, 34142, 34000}},
    {10, 105, 4594, {43787, 43111, 42450, 41806, 41182, 40597, 40004, 39553, 38922, 38510, 38225, 37999, 37821, 37615, 37383, 37140, 36935, 36808, 36797, 36707, 36477, 36025, 35502, 34945, 34000}},
    {25, 105, 4594, {43787, 43111, 42450, 41806, 41182, 40597, 40004, 39553, 38922, 38510, 38225, 37999, 37821, 37615, 37383, 37273, 36982, 36813, 36799, 36700, 36333, 35895, 35065, 34525, 34000}},
    {50, 63, 4575, {43750, 43090, 42445, 41809, 41194, 40619, 40089, 39619, 39024, 38576, 38278, 38040, 37855, 37616, 37312, 37176, 37082, 36868, 36692, 36531, 36194, 35692, 34997, 34436, 34000}},
};
constexpr int32_t kDesignMilliampereHours = kWarmth[3].milliampere_hours;

constexpr int32_t between(int32_t at, int32_t from, int32_t to, int32_t first, int32_t last) noexcept {
    return first + (last - first) * (at - from) / (to - from);
}

/* The two tables around a temperature, and how far it is from the first to the second, in 1/256 */
struct Mix {
    uint32_t cold;
    int32_t part;
};
constexpr Mix mix(int32_t celsius) noexcept {
    if (celsius <= kWarmth[0].celsius) return {0u, 0};
    for (uint32_t i = 0u; i + 1u < kWarmths; ++i)
        if (celsius < kWarmth[i + 1u].celsius) return {i, between(celsius, kWarmth[i].celsius, kWarmth[i + 1u].celsius, 0, 256)};
    return {kWarmths - 2u, 256};
}

constexpr int32_t resistance(int32_t celsius) noexcept {
    const Mix m = mix(celsius);
    return between(m.part, 0, 256, kWarmth[m.cold].milliohms, kWarmth[m.cold + 1u].milliohms);
}

/* In tenths of a percent */
constexpr int32_t level_in(const Warmth &table, int32_t tenths_mv) noexcept {
    if (tenths_mv >= table.tenths_mv[0]) return 1000;
    for (uint32_t i = 1u; i < kLevels; ++i)
        if (tenths_mv >= table.tenths_mv[i]) return between(tenths_mv, table.tenths_mv[i], table.tenths_mv[i - 1u], kLevel[i] * 10, kLevel[i - 1u] * 10);
    return 0;
}
constexpr int32_t level(int32_t tenths_mv, int32_t celsius) noexcept {
    const Mix m = mix(celsius);
    return between(m.part, 0, 256, level_in(kWarmth[m.cold], tenths_mv), level_in(kWarmth[m.cold + 1u], tenths_mv));
}

/* A Murata NCP15XH103 from the battery to ground, with 24 kiloohms to 2.8 V. False if there is none, or a broken one */
constexpr bool thermistor(int32_t millivolts, int32_t &tenths_celsius) noexcept {
    constexpr int32_t ohms[] = {195652, 148171, 113347, 87559, 68237, 53650, 42506, 33892, 27219, 22021, 17926, 14674, 12081, 10000, 8315, 6948, 5834, 4917, 4161, 3535, 3014, 2586, 2228, 1925, 1669}; /* -40 to 80, each 5 */
    constexpr uint32_t many = sizeof(ohms) / sizeof(ohms[0]);
    if (millivolts <= 0 || millivolts >= 2800) return false;
    const int32_t at = 24000 * millivolts / (2800 - millivolts);
    if (at > ohms[0] || at < ohms[many - 1u]) return false;
    for (uint32_t i = 1u; i < many; ++i)
        if (at >= ohms[i]) return tenths_celsius = between(at, ohms[i], ohms[i - 1u], -400 + 50 * int32_t(i), -450 + 50 * int32_t(i)), true;
    return false;
}

/* The voltage at rest over the last measurements, as one alone jumps with the load. With its age and with the seconds
 * that a load lasts a battery has more resistance than the table's. Two measurements with different currents show how much, and until then it is
 * kAged more: 200 milliohms at 25 degrees, about the middle of what this Astro's battery showed in two starts, which was 163 to 278. One
 * measurement alone says little: the first after a start was up to 5 points off, as the voltage still settles after what was before */
class Level {
    static constexpr uint32_t kMost = 8u;
    static constexpr int32_t kAged = 95; /* milliohms */
    static constexpr int32_t kStep = 100, kLittle = 65; /* mA: enough of a difference to learn from; less than this is neither in nor out */
    int32_t millivolts_[kMost]{}, milliamperes_[kMost]{};
    uint32_t count_ = 0u;
    int32_t shown_ = -1, extra_ = kAged; /* extra_: milliohms more than in the table */

    void learn(int32_t millivolts, int32_t milliamperes, int32_t celsius) noexcept {
        const uint32_t before = (count_ - 1u) % kMost;
        const int32_t step = milliamperes - milliamperes_[before], table = resistance(celsius);
        if (step < kStep && step > -kStep) return;
        const int32_t seen = (millivolts - millivolts_[before]) * 1000 / step;
        if (seen < table / 2 || seen > table * 4) return; /* something else has changed, too */
        extra_ += (seen - table - extra_) / 4;
    }

  public:
    int32_t milliohms(int32_t celsius) const noexcept {
        return resistance(celsius) + extra_;
    }

    bool settled() const noexcept {
        return count_ >= 2u;
    }

    /* In whole percent. While the battery is emptied it does not rise, and while it is filled it does not fall */
    int32_t update(int32_t millivolts, int32_t milliamperes, int32_t celsius) noexcept {
        if (count_) learn(millivolts, milliamperes, celsius);
        millivolts_[count_ % kMost] = millivolts;
        milliamperes_[count_ % kMost] = milliamperes;
        ++count_;
        const int32_t many = int32_t(count_ < kMost ? count_ : kMost);
        int32_t mv = 0, ma = 0;
        for (int32_t i = 0; i < many; ++i)
            mv += millivolts_[i], ma += milliamperes_[i];
        const int32_t rest = (mv * 10 - ma * milliohms(celsius) / 100) / many; /* in 1/10 mV */
        const int32_t now = (level(rest, celsius) + 5) / 10;
        if (shown_ < 0 || count_ <= kMost || (milliamperes < -kLittle && now < shown_) || (milliamperes > kLittle && now > shown_)) shown_ = now;
        return shown_;
    }
};

} // namespace astro
