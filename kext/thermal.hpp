// SPDX-License-Identifier: MIT
/* The MT6873's temperature sensors (LVTS) and the clocks that make it cooler: registers, numbers and rules. No macOS in here, so thermal_test.cpp
 * can run it on the computer. Registers and the order of the writes are facts from Linux's lvts_thermal.c, clk-pll.c and MediaTek's
 * mtk_lvts_tc.c; this is another implementation. */
#pragma once
#include <stdint.h>

namespace astro::thermal {

/* ---- Sensors ---- */

enum class Part : uint8_t { Fast, Small, Gpu, Rest }; /* the A76s, the A55s, the GPU, everything else */

struct Controller {
    uint32_t at;      /* in its block */
    uint8_t mcu;      /* which block: 1 is the one at the cores */
    uint8_t sensors;  /* how many of the four */
    uint8_t first;    /* its first sensor's number, which is also the order in the fuses */
    Part part;
};
inline constexpr Controller kControllers[] = {
    {0x000u, 1u, 2u, 0u, Part::Fast}, {0x100u, 1u, 2u, 2u, Part::Fast}, {0x200u, 1u, 4u, 4u, Part::Small}, {0x000u, 0u, 2u, 8u, Part::Rest},
    {0x100u, 0u, 2u, 10u, Part::Gpu}, {0x200u, 0u, 2u, 12u, Part::Rest}, {0x300u, 0u, 3u, 14u, Part::Rest}};
inline constexpr uint32_t kSensors = 17u;

/* The names say what is measured, in the way of Apple's own chips, by which programs sort them into processor, graphics and the rest */
inline constexpr const char *kNames[kSensors] = {
    "pACC MTR Temp Sensor0", "pACC MTR Temp Sensor1", "pACC MTR Temp Sensor2", "pACC MTR Temp Sensor3", "eACC MTR Temp Sensor0", "eACC MTR Temp Sensor1",
    "eACC MTR Temp Sensor2", "eACC MTR Temp Sensor3", "SOC MTR Temp Sensor0 (APU)", "SOC MTR Temp Sensor1 (APU)", "GPU MTR Temp Sensor0", "GPU MTR Temp Sensor1",
    "SOC MTR Temp Sensor2 (infra)", "SOC MTR Temp Sensor3 (camera)", "SOC MTR Temp Sensor4 (modem)", "SOC MTR Temp Sensor5 (modem)", "SOC MTR Temp Sensor6 (modem)"};

inline constexpr uint32_t kMonCtl0 = 0x00u, kMonCtl1 = 0x04u, kMonCtl2 = 0x08u, kMonInt = 0x0cu, kMonStatus = 0x10u, kOffsetHigh = 0x30u, kOffsetLow = 0x34u,
                          kMsrCtl0 = 0x38u, kSelect = 0x40u, kScale = 0x48u, kId = 0x4cu, kCommand = 0x50u, kCounts = 0x54u, kResults = 0x90u,
                          kProtect = 0xc0u, kProtectHot = 0xccu, kClock = 0xe4u;

inline constexpr uint32_t kGoldenMost = 62u, kFactor = 250460u;

struct Calibration {
    uint32_t golden = 0u; /* in half degrees; 0 for a chip that was never measured */
    uint32_t count[kSensors]{};
};

/* From the words of the fuses: the first has the common value on top, then one for each sensor */
constexpr bool calibrate(const uint32_t (&words)[kSensors + 1u], Calibration &out) noexcept {
    out.golden = words[0] >> 24;
    bool good = out.golden && out.golden < kGoldenMost;
    for (uint32_t i = 0u; i < kSensors; ++i) {
        out.count[i] = words[i + 1u] & 0xffffffu;
        good = good && out.count[i];
    }
    return good;
}

/* Thousandths of a degree */
constexpr int32_t degrees(uint32_t raw, uint32_t golden) noexcept {
    return int32_t(golden * 500u + kFactor) - int32_t((uint64_t{raw & 0xffffu} * kFactor) >> 14);
}
constexpr uint32_t raw_of(int32_t milli, uint32_t golden) noexcept {
    return uint32_t((uint64_t(int32_t(golden * 500u + kFactor) - milli) << 14) / kFactor);
}

inline constexpr uint32_t kReset[] = {0x8103ffffu, 0x8502fc55u}; /* and then the block says who it is */
inline constexpr uint32_t kStart[] = {0x81030300u, 0x810307a6u, 0x81030500u, 0x81030420u, 0x81030a84u, 0x81030c7cu,
                                      0x8103098du, 0x810308f4u, 0x810308fcu, 0x810308f4u, 0x81030e01u};
inline constexpr uint32_t kSingle = 0x810306b8u;
inline constexpr uint32_t kHighBits[4] = {1u << 3, 1u << 8, 1u << 13, 1u << 25}; /* "warmer than kOffsetHigh", for each sensor */
inline constexpr uint32_t kHottest = 1u << 31;                                   /* "warmer than kProtectHot", for the watchdog */

constexpr uint32_t high_bits(uint32_t sensors) noexcept {
    uint32_t bits = 0u;
    for (uint32_t i = 0u; i < sensors; ++i)
        bits |= kHighBits[i];
    return bits;
}

/* One controller, after a reset of its block: every sensor in turn, again and again, the middle of four measurements */
template <class Region, class Delay> bool start(Region &r, const Controller &c, const Calibration &cal, Delay delay_us) noexcept {
    const auto say = [&](uint32_t what) noexcept {
        r.wr32(c.at + kCommand, what);
        delay_us(3u);
    };
    const uint32_t number = uint32_t(&c - kControllers);
    r.wr32(c.at + kClock, 1u);
    for (const uint32_t what : kReset)
        say(what);
    if ((r.rd32(c.at + kId) & 0xffu) != 0x81u + number) return false;
    for (const uint32_t what : kStart)
        say(what);
    for (uint32_t i = 0u; i < c.sensors; ++i)
        r.wr32(c.at + kCounts + 4u * i, cal.count[c.first + i]);
    r.wr32(c.at + kMonCtl0, 0u);
    r.wr32(c.at + kSelect, 0x13121110u);
    r.wr32(c.at + kScale, 0x300u);
    say(kSingle);
    r.wr32(c.at + kMonCtl1, 0x00c00001u);
    r.wr32(c.at + kMonCtl2, 0x00010001u);
    r.wr32(c.at + kMsrCtl0, 0x492u);
    r.wr32(c.at + kMonInt, 0u);
    r.wr32(c.at + kMonCtl0, 0x200u | ((1u << c.sensors) - 1u));
    return true;
}

/* ---- Clocks ---- */

/* Rates in MHz with their dividers, fastest first, from MediaTek's tables */
struct Step {
    uint16_t mhz;
    uint8_t shift; /* the PLL runs at mhz << shift */
};
inline constexpr Step kSmall[] = {{2000, 0}, {1875, 0}, {1812, 0}, {1750, 0}, {1687, 0}, {1625, 0}, {1541, 1}, {1500, 1},
                                  {1358, 1}, {1181, 1}, {1075, 1}, {968, 1},  {862, 1},  {756, 1},  {650, 2},  {500, 2}};
inline constexpr Step kFast[] = {{2000, 0}, {1950, 0}, {1900, 0}, {1850, 0}, {1800, 0}, {1716, 0}, {1633, 0}, {1548, 1},
                                 {1383, 1}, {1258, 1}, {1175, 1}, {1091, 1}, {1008, 1}, {925, 1},  {841, 1},  {774, 1}};
inline constexpr Step kBus[] = {{1340, 1}, {1308, 1}, {1265, 1}, {1258, 1}, {1190, 1}, {1103, 1}, {1017, 1}, {960, 1},
                                {902, 1},  {873, 1},  {816, 1},  {730, 2},  {672, 2},  {615, 2},  {557, 2},  {500, 2}};
inline constexpr Step kGpu[] = {{748, 2}, {736, 2}, {724, 2}, {712, 2}, {700, 2}, {688, 2}, {667, 2}, {647, 2}, {626, 2}, {605, 2}, {585, 2}, {564, 2}, {543, 2},
                                {523, 2}, {502, 2}, {482, 2}, {461, 2}, {440, 2}, {420, 2}, {399, 2}, {378, 2}, {358, 3}};
/* The bus between the cores is as fast as the faster of these two asks for */
inline constexpr uint8_t kBusForSmall[] = {6, 7, 8, 9, 10, 10, 11, 11, 12, 13, 14, 15, 15, 15, 15, 15};
inline constexpr uint8_t kBusForFast[] = {6, 7, 7, 8, 8, 9, 10, 10, 12, 13, 13, 14, 15, 15, 15, 15};

inline constexpr uint32_t kRateBits = 0x073fffffu, kChange = 1u << 31;

constexpr uint32_t mhz_of(uint32_t con1) noexcept {
    const uint32_t pll = uint32_t((uint64_t{con1 & 0x3fffffu} * 26u + 8192u) >> 14);
    const uint32_t shift = con1 >> 24 & 7u;
    return (pll + ((1u << shift) >> 1)) >> shift;
}
constexpr uint32_t with_rate(uint32_t con1, Step s) noexcept {
    return (con1 & ~(kRateBits | kChange)) | uint32_t(s.shift) << 24 | uint32_t((uint64_t{s.mhz} << s.shift << 14) / 26u);
}

/* The fastest step that is not above `mhz`; the slowest, if all are */
template <uint32_t N> constexpr uint32_t step_for(const Step (&table)[N], uint32_t mhz) noexcept {
    uint32_t i = 0u;
    while (i + 1u < N && table[i].mhz > mhz)
        ++i;
    return i;
}

/* ---- Rules ---- */

inline constexpr int32_t kPassive = 85000, kHysteresis = 2000, kAlmost = 95000, kCritical = 100000, kHardware = 117000;

/* Where macOS is switched off. A test with a lower limit moves this one as far, so that nothing has to get hot for it */
constexpr int32_t critical_for(int32_t passive) noexcept {
    return passive + (kCritical - kPassive);
}

/* How many steps slower a part has to be. Looked at four times a second while it is hot: a step slower as long as it does not get cooler, at once
 * the slowest when it is almost too hot, and a step faster when it is cool again. */
struct Governor {
    uint32_t down = 0u, most = 0u;
    int32_t before = 0;

    constexpr bool look(int32_t now, int32_t passive) noexcept {
        const uint32_t old = down;
        if (now >= passive + (kAlmost - kPassive)) down = most;
        else if (now >= passive && now >= before && down < most) ++down;
        else if (now < passive - kHysteresis && down) --down;
        before = now;
        return down != old;
    }
    constexpr bool cool(int32_t now, int32_t passive) const noexcept { return !down && now < passive; }
};

} // namespace astro::thermal
