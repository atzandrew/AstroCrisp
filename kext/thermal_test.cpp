// SPDX-License-Identifier: MIT
/* thermal.hpp on the computer: clang++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined thermal_test.cpp */
#include "thermal.hpp"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>

using namespace astro::thermal;

static void check(bool ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) exit(1);
}

struct Model {
    std::map<uint32_t, uint32_t> reg;
    std::vector<uint32_t> said;
    uint32_t id = 0x81;
    uint32_t rd32(uint32_t r) { return (r & 0xff) == kId ? id : reg[r]; }
    void wr32(uint32_t r, uint32_t v) {
        reg[r] = v;
        if ((r & 0xff) == kCommand) said.push_back(v);
    }
};

template <uint32_t N> static void table(const Step (&t)[N], const char *name) {
    bool good = true;
    for (uint32_t i = 0; i < N; ++i) {
        const uint32_t con = with_rate(0x80000000u, t[i]), pll = uint32_t(t[i].mhz) << t[i].shift;
        good = good && mhz_of(con) == t[i].mhz && step_for(t, t[i].mhz) == i && pll >= 1500 && pll <= 3800 && !(con & kChange) && (!i || t[i].mhz < t[i - 1].mhz);
    }
    check(good, name);
}

int main() {
    uint32_t words[kSensors + 1u]{50u << 24}; /* made-up numbers, not a real chip's */
    for (uint32_t i = 1; i <= kSensors; ++i) words[i] = 0x05000000u | (35000u + i);
    Calibration cal;
    check(calibrate(words, cal) && cal.golden == 50 && cal.count[0] == 35001 && cal.count[16] == 35017, "calibration");
    words[3] = 0;
    Calibration bad;
    check(!calibrate(words, bad), "a sensor without calibration is refused");
    words[0] = 0;
    check(!calibrate(words, bad), "a chip without calibration is refused");

    bool good = true;
    for (int32_t t = 0; t < 120000; t += 777) good = good && abs(degrees(raw_of(t, 50), 50) - t) < 40;
    check(good, "degrees there and back");
    check(raw_of(85000, 50) < raw_of(30000, 50), "a smaller number is warmer");
    check(critical_for(kPassive) == 100000 && critical_for(22000) == 37000 && critical_for(kPassive) < kHardware, "switched off at 100 degrees, and a test's limit moves it");

    uint32_t seen = 0, next = 0;
    for (const auto &c : kControllers) {
        good = good && c.first == next && c.sensors <= 4;
        next += c.sensors;
        for (uint32_t i = 0; i < c.sensors; ++i) seen |= 1u << (c.first + i);
    }
    check(good && next == kSensors && seen == 0x1ffff, "each sensor has one controller");

    Model m;
    m.id = 0x83;
    check(start(m, kControllers[2], cal, [](unsigned) {}) && m.reg[0x200 + kMonCtl0] == 0x20f && m.reg[0x200 + kCounts + 12] == cal.count[7] && m.said.size() == 14 &&
              m.said.back() == kSingle && m.reg[0x200 + kMsrCtl0] == 0x492,
          "start of a controller");
    m.id = 0x00;
    check(!start(m, kControllers[2], cal, [](unsigned) {}), "a controller that does not answer");
    check(high_bits(4) == 0x02002108, "interrupt bits");

    table(kSmall, "steps of the small cores");
    table(kFast, "steps of the fast cores");
    table(kBus, "steps of the bus");
    table(kGpu, "steps of the GPU");
    check(mhz_of(0x8114AC4E) == 1075 && mhz_of(0x010EE276) == 774 && mhz_of(0x821C13B1) == 730 && mhz_of(0x031B89D8) == 358, "rates as Linux read them");
    check(step_for(kFast, 1600) == 7 && step_for(kFast, 100) == 15, "a rate between two steps");

    Governor g;
    g.most = 8;
    check(!g.look(84000, kPassive) && g.look(85000, kPassive) && g.down == 1 && g.look(86000, kPassive) && g.down == 2, "slower while it gets hotter");
    check(!g.look(85500, kPassive) && !g.look(84000, kPassive) && g.look(82900, kPassive) && g.down == 1, "waits while it cools, then faster");
    check(g.look(95000, kPassive) && g.down == 8 && !g.look(99000, kPassive), "the slowest when almost too hot");
    for (int i = 0; i < 8; ++i) g.look(60000, kPassive);
    check(g.down == 0 && g.cool(60000, kPassive), "back to full speed");
    puts("ALL OK");
}
