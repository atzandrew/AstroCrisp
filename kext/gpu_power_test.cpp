// SPDX-License-Identifier: MIT
/* gpu_power.hpp with a model of SPM, infracfg, topckgen and the PLLs, on the computer:
 *   clang++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined kext/gpu_power_test.cpp && ./a.out */
#include "gpu_power.hpp"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>

using namespace astro;

static uint32_t g_time = 0;
static std::string g_wrong;
static void wrong(const char *what) { if (g_wrong.empty()) g_wrong = what; }

struct Plls {
    std::map<uint32_t, uint32_t> r{{0x268, 0u}, {0x274, 2u}, {0x26c, 0x8215b13bu}};
    uint32_t since = 0;
    bool runs() const { return (r.at(0x268) & 1u) && (r.at(0x274) & 3u) == 1u && g_time - since >= 20u; }
    uint32_t rd32(uint32_t at) { return r.at(at); }
    void wr32(uint32_t at, uint32_t v) {
        if (at == 0x26c) wrong("the rate was written");
        if (at == 0x268 && v & 1u && (r[0x274] & 3u) != 1u) wrong("the PLL starts without power or isolated");
        if (at == 0x268 && v & ~r[at] & 1u) since = g_time;
        r[at] = v;
    }
};
struct Top {
    Plls &plls;
    uint32_t mux = 0;
    uint32_t rd32(uint32_t) { return mux << 18; }
    void wr32(uint32_t at, uint32_t v) {
        if (v != 1u << 18 || (at != 0x54 && at != 0x58)) return wrong("something else in topckgen");
        mux = at == 0x54 ? 1u : 0u;
        check();
    }
    void check() { if (mux && !plls.runs()) wrong("the switch is on a PLL that does not run"); }
};
struct Infra {
    std::map<uint32_t, uint32_t> r{{0x228, 0x600040u}, {0x258, 0x200000u}, {0x724, 0xe0u}};
    uint32_t rd32(uint32_t at) { return r.at(at); }
    void wr32(uint32_t at, uint32_t v) {
        switch (at) {
        case 0x2a0: r[0x228] |= v; break;
        case 0x2a4: r[0x228] &= ~v; break;
        case 0x2a8: r[0x258] |= v; break;
        case 0x2ac: r[0x258] &= ~v; break;
        case 0x714: r[0x724] |= v; break;
        case 0x718: r[0x724] &= ~v; break;
        default: wrong("something else in infracfg");
        }
    }
    bool open() { return !((r[0x228] & 0x600000u) | (r[0x258] & 0x200000u) | (r[0x724] & 0xe0u)); }
    bool closed() { return (r[0x228] & 0x600000u) == 0x600000u && r[0x258] & 0x200000u && (r[0x724] & 0xe0u) == 0xe0u; }
};
struct Spm {
    Infra &infra;
    Top &top;
    int stuck = -1; /* a domain that does not answer */
    uint32_t control[7] = {0x1112, 0x1112, 0x1112, 0x1112, 0x1112, 0x1112, 0x1112};
    static int index(uint32_t at) { return at >= 0x308 && at <= 0x320 ? int(at - 0x308) / 4 : -1; }
    bool on(int i) const { return (control[i] & 12u) == 12u; }
    uint32_t rd32(uint32_t at) {
        if (at == 0x16c || at == 0x170) {
            uint32_t s = 1u << 20; /* the display's */
            for (int i = 0; i < 7; ++i) s |= uint32_t(control[i] & (at == 0x16c ? 4u : 8u) && i != stuck) << (i + 2);
            return s;
        }
        if (index(at) < 0) return wrong("something else in SPM"), 0u;
        return control[index(at)];
    }
    void wr32(uint32_t at, uint32_t v) {
        const int i = index(at);
        if (i < 0) return wrong("something else in SPM");
        const uint32_t was = control[i], more = v & ~was;
        top.check();
        if (!top.mux) wrong("a domain without its clock");
        if (more & 4u && i && !(control[i > 1 ? 1 : 0] == 0xdu)) wrong("on before the domain around it");
        if (was & 4u && !(v & 4u))
            for (int k = i == 0 ? 1 : 2; i < 2 && k < 7; ++k) if (on(k)) wrong("off before the domains inside");
        if (more & 2u && !(was & 0x1000u)) wrong("isolated with its SRAM on");
        if (i == 1 && more & 2u && !infra.closed()) wrong("the bus was not told");
        control[i] = (v & ~0x1000u) | (v & 0x100u ? 0x1000u : 0u);
    }
};

static void check(bool ok, const char *what) {
    std::printf("%s %s%s%s\n", ok && g_wrong.empty() ? "ok  " : "FAIL", what, g_wrong.empty() ? "" : ": ", g_wrong.c_str());
    if (!ok || !g_wrong.empty()) std::exit(1);
}

int main() {
    const auto wait = [](uint32_t us) { g_time += us; };
    Plls plls;
    Top top{plls};
    Infra infra;
    Spm spm{infra, top};
    check(mfg::look(spm, infra, top, plls) == mfg::State::Off, "off, as before Linux");
    for (int round = 0; round < 3; ++round) {
        mfg::clock_on(top, plls, wait);
        check(top.mux && !mfg::domains_on(spm, infra, wait) && infra.open() && mfg::look(spm, infra, top, plls) == mfg::State::On, "on, from the outside to the inside, with the clock first");
        for (uint32_t c : spm.control) check(c == 0xdu, "a domain as Linux has it");
        check(!mfg::domains_off(spm, infra, wait), "off, the other way round");
        mfg::clock_off(top, plls, wait);
        check(!top.mux && !plls.runs() && infra.closed() && mfg::look(spm, infra, top, plls) == mfg::State::Off, "and the clock last");
        for (uint32_t c : spm.control) check(c == 0x1112u, "a domain as before Linux");
    }
    check((infra.r[0x228] & 0x40u) != 0u, "the other bits of the bus are as they were");
    mfg::clock_on(top, plls, wait);
    check(!mfg::domains_on(spm, infra, wait), "on once more");
    infra.r[0x258] |= 1u << 21;
    check(mfg::look(spm, infra, top, plls) == mfg::State::Mixed, "one bit that is not as Linux has it is noticed");
    check(!mfg::domains_off(spm, infra, wait), "off");
    spm.stuck = 3;
    check(mfg::domains_on(spm, infra, wait) && mfg::look(spm, infra, top, plls) == mfg::State::Mixed && spm.control[4] == 0x1112u, "one that does not come: it stops there and says so");
}
