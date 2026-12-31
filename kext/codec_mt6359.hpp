// SPDX-License-Identifier: MIT
/* The codec in the MT6359P power chip, as lists of register changes: what the speaker needs, in the order it needs it. The speaker amplifier hangs on the
 * headphone outputs. The lists are made by the compiler, which also refuses to build if one of them leaves kAllowed: a bit there belongs to the codec, or to one
 * of its pins. No macOS and no access to the chip in here; sound_test.cpp runs the lists against a model and prints them.
 *
 * What the registers do and the order are facts from Linux 6.18's mt6359.c, with which this board's speakers have played; this is another implementation. */
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace astro::sound::codec {

struct Allowed {
    uint16_t reg, bits;
    const char *what;
};
inline constexpr Allowed kAllowed[] = {
    {0x0032, 0x3ff0, "SMT_CON1: Schmitt triggers of the audio pins"},
    {0x0088, 0x0e00, "GPIO_DIR0: direction of the three audio data pins"},
    {0x00da, 0x0fff, "GPIO_MODE2_SET: function of the audio clock and data pins"},
    {0x00dc, 0x0fff, "GPIO_MODE2_CLR: the same"},
    {0x00e0, 0x0007, "GPIO_MODE3_SET: function of the audio sync pin"},
    {0x00e2, 0x0007, "GPIO_MODE3_CLR: the same"},
    {0x07a8, 0x2000, "DCXO_CW12: 26 MHz to the codec, bit 13 only"},
    {0x230c, 0x0066, "AUD_TOP_CKPDN_CON0: the codec's clock gates"},
    {0x2388, 0x0001, "AFE_UL_DL_CON0: digital part on"},
    {0x238a, 0x0001, "AFE_DL_SRC2_CON0_L: playback filter on"},
    {0x2396, 0x00c5, "AUDIO_TOP_CON0: gates of the digital part"},
    {0x239a, 0xffff, "AFUNC_AUD_CON0: scrambler"},
    {0x239e, 0xffff, "AFUNC_AUD_CON2: modulator and its FIFO"},
    {0x24de, 0xffff, "AFE_NCP_CFG0: the codec's own negative supply"},
    {0x2536, 0x0003, "AUDENC_ANA_CON23: clock input"},
    {0x2588, 0xffff, "AUDDEC_ANA_CON0: headphone drivers, DACs, and what feeds the drivers"},
    {0x258a, 0xffff, "AUDDEC_ANA_CON1: headphone output stages"},
    {0x258c, 0xffff, "AUDDEC_ANA_CON2: pull-down, stability"},
    {0x2590, 0xffff, "AUDDEC_ANA_CON4: feedback capacitor"},
    {0x259a, 0xffff, "AUDDEC_ANA_CON9: common mode loops"},
    {0x259c, 0xffff, "AUDDEC_ANA_CON10: damping"},
    {0x259e, 0x0380, "AUDDEC_ANA_CON11: headphone driver bias"},
    {0x25a0, 0x01c3, "AUDDEC_ANA_CON12: bias currents"},
    {0x25a2, 0x0011, "AUDDEC_ANA_CON13: decoder clock, bias"},
    {0x25a4, 0x0015, "AUDDEC_ANA_CON14: the codec's own regulators"},
    {0x2608, 0xffff, "ZCD_CON0: zero crossing detector"},
    {0x260c, 0x0fff, "ZCD_CON2: headphone gain, left and right"},
};

/* Bits `mask` of `reg` become `value`; the others stay, so it is read first unless they are all given. Then a pause */
struct Step {
    uint16_t reg, mask, value, wait_us;
};

inline constexpr bool allowed(const Step &s) noexcept {
    if (s.value & ~s.mask) return false;
    for (const Allowed &a : kAllowed)
        if (a.reg == s.reg) return !(s.mask & ~a.bits);
    return false;
}
/* These react to ones only and have nothing to read */
inline constexpr bool set_or_clear(uint16_t reg) noexcept { return reg == 0x00da || reg == 0x00dc || reg == 0x00e0 || reg == 0x00e2; }

template <size_t Most> struct Steps {
    Step step[Most]{};
    size_t count = 0u;
    constexpr void bits(uint16_t reg, uint16_t mask, uint16_t value, uint16_t wait_us = 0u) { step[count++] = {reg, mask, value, wait_us}; } /* too many do not compile */
    constexpr void all(uint16_t reg, uint16_t value, uint16_t wait_us = 0u) { bits(reg, 0xffffu, value, wait_us); }
    constexpr bool good() const {
        for (size_t i = 0u; i < count; ++i)
            if (!allowed(step[i])) return false;
        return count != 0u;
    }
};

/* The gain's steps are 1 dB: 0 is +8 dB, 8 is 0 dB. The speakers' own software has 10, and more distorts */
inline constexpr uint16_t kGainQuiet = 30u, kGainOff = 31u, kGainSpeaker = 10u;
inline constexpr uint16_t both(uint16_t gain) noexcept { return uint16_t(gain << 7 | gain); }

/* Once, before the first start */
inline constexpr auto kInit = [] {
    Steps<8> s;
    s.bits(0x07a8, 0x2000, 0x2000);
    s.bits(0x2536, 0x0002, 0x0000);         /* clocked by the chip's own oscillator */
    s.bits(0x2588, 0x3000, 0x3000);         /* the drivers' short-circuit protection off, as the chip's maker has it: it trips on loud music */
    s.bits(0x0032, 0x3ff0, 0x3ff0);
    s.bits(0x00dc, 0x0ff8, 0x0ff8);         /* the data pins are inputs without a function while nothing plays */
    s.bits(0x0088, 0x0e00, 0x0000);
    s.all(0x2608, 0x0000);
    s.bits(0x07a8, 0x2000, 0x0000);
    return s;
}();

/* With the link running, and the amplifier off */
inline constexpr auto kStart = [] {
    Steps<128> s;
    /* The link's pins */
    s.bits(0x00dc, 0x0ffe, 0x0ffe);
    s.bits(0x00da, 0x0249, 0x0249);
    s.bits(0x00e2, 0x0006, 0x0006);
    s.bits(0x00e0, 0x0001, 0x0001);
    /* Clock and bias. The outputs are pulled down meanwhile */
    s.bits(0x07a8, 0x2000, 0x2000);
    s.bits(0x25a2, 0x0010, 0x0000);
    for (uint16_t i = 0u; i <= 7u; ++i) s.bits(0x258c, 0x7000, uint16_t(i << 12), 100u);
    s.bits(0x2536, 0x0001, 0x0001);
    s.bits(0x230c, 0x0064, 0x0000);
    s.bits(0x230c, 0x0002, 0x0000, 250u);
    /* The digital part */
    s.bits(0x2396, 0x0045, 0x0000);
    s.bits(0x2396, 0x0080, 0x0000, 250u);
    s.bits(0x239e, 0x0002, 0x0002);
    s.bits(0x239e, 0xfffd, 0x0004);
    s.all(0x239a, 0xcba1);
    s.bits(0x239e, 0xfffd, 0x0001);
    s.bits(0x239e, 0xfffd, 0x0009);
    s.all(0x24de, 0xc800);
    s.bits(0x24de, 0x0001, 0x0001);
    s.bits(0x2388, 0x0001, 0x0001);
    s.bits(0x238a, 0x0001, 0x0001);
    /* The analog supplies */
    s.bits(0x258c, 0x0100, 0x0100, 250u);
    s.bits(0x260c, 0x0fff, both(kGainQuiet));
    s.bits(0x25a4, 0x0004, 0x0004);
    s.bits(0x25a4, 0x0001, 0x0001);
    s.bits(0x25a4, 0x0010, 0x0010, 100u);
    s.bits(0x25a0, 0x0100, 0x0000);
    /* The drivers: first the small output stage, then the main one step by step, then the gain, so that nothing cracks */
    s.bits(0x259e, 0x0380, 0x0080);
    s.bits(0x25a0, 0x00c0, 0x0000);
    s.bits(0x25a0, 0x0003, 0x0000);
    s.all(0x259c, 0x0087);
    s.all(0x2590, 0x0000);
    s.all(0x258c, 0xf133);
    s.all(0x258a, 0x000c);
    s.all(0x258a, 0x003c);
    s.all(0x259a, 0x0c00);
    s.all(0x2588, 0x30c0);
    s.all(0x2588, 0x30f0);
    s.all(0x258a, 0x00fc);
    s.all(0x259a, 0x0e00);
    s.all(0x259a, 0x0200);
    s.all(0x258a, 0x00ff);
    for (uint16_t i = 0u; i <= 7u; ++i) s.bits(0x258a, 0x7700, uint16_t(i << 8 | i << 12), 600u);
    for (uint16_t i = 0u; i <= 15u; ++i) s.bits(0x259a, 0xf000, uint16_t(i << 12), 600u);
    s.all(0x258a, 0x77cf);
    for (uint16_t gain = kGainQuiet - 1u; gain >= kGainSpeaker; --gain) s.bits(0x260c, 0x0fff, both(gain), 600u);
    s.all(0x258a, 0x77c3);
    s.all(0x258a, 0x7703, 100u);
    /* The converters, and then their way to the drivers */
    s.bits(0x25a2, 0x0001, 0x0001);
    s.all(0x2588, 0x30ff);
    s.all(0x259a, 0xf200, 100u);
    s.all(0x2588, 0x32ff);
    s.all(0x2588, 0x3aff);
    for (uint16_t i = 8u; i--;) s.bits(0x258c, 0x7000, uint16_t(i << 12), 100u);
    return s;
}();

/* With the amplifier off, and the link still running */
inline constexpr auto kStop = [] {
    Steps<128> s;
    for (uint16_t i = 0u; i <= 7u; ++i) s.bits(0x258c, 0x7000, uint16_t(i << 12), 100u);
    s.bits(0x2588, 0x0f00, 0x0000);
    s.bits(0x259a, 0x0001, 0x0000);
    s.bits(0x2588, 0x000f, 0x0000);
    s.bits(0x25a2, 0x0001, 0x0000);
    s.all(0x258a, 0x77c3);
    s.all(0x258a, 0x77cf);
    for (uint16_t gain = kGainSpeaker + 1u; gain <= kGainQuiet; ++gain) s.bits(0x260c, 0x0fff, both(gain), 600u);
    s.all(0x258a, 0x77ff);
    for (uint16_t i = 16u; i--;) s.bits(0x259a, 0xf000, uint16_t(i << 12), 600u);
    for (uint16_t i = 8u; i--;) s.bits(0x258a, 0x7700, uint16_t(i << 8 | i << 12), 600u);
    s.bits(0x258a, 0x0003, 0x0000);
    s.all(0x259a, 0x0e01);
    s.all(0x259a, 0x0c01);
    s.bits(0x258a, 0x00c0, 0x0000);
    s.bits(0x2588, 0x0030, 0x0000);
    s.bits(0x2588, 0x00c0, 0x0000);
    s.all(0x259a, 0x0201);
    s.bits(0x258a, 0x0030, 0x0000);
    s.bits(0x258a, 0x000c, 0x0000);
    /* The supplies and the digital part, backwards */
    s.bits(0x25a0, 0x0100, 0x0100);
    s.bits(0x25a4, 0x0010, 0x0000);
    s.bits(0x25a4, 0x0001, 0x0000);
    s.bits(0x25a4, 0x0004, 0x0000);
    s.bits(0x260c, 0x0fff, both(kGainOff));
    s.all(0x259c, 0x0000);
    s.bits(0x258c, 0x0100, 0x0000);
    s.bits(0x238a, 0x0001, 0x0000);
    s.bits(0x2388, 0x0001, 0x0000);
    s.bits(0x24de, 0x0001, 0x0000);
    s.bits(0x239e, 0xfffd, 0x0000);
    s.all(0x239a, 0xcba0);
    s.bits(0x239e, 0x0002, 0x0000, 250u);
    s.bits(0x2396, 0x0080, 0x0080);
    s.bits(0x2396, 0x0045, 0x0045, 250u);
    s.bits(0x230c, 0x0002, 0x0002);
    s.bits(0x230c, 0x0064, 0x0064);
    s.bits(0x2536, 0x0001, 0x0000);
    for (uint16_t i = 8u; i--;) s.bits(0x258c, 0x7000, uint16_t(i << 12), 100u);
    s.bits(0x25a2, 0x0010, 0x0010);
    s.bits(0x07a8, 0x2000, 0x0000);
    s.bits(0x00dc, 0x0ff8, 0x0ff8);
    s.bits(0x0088, 0x0e00, 0x0000);
    return s;
}();

static_assert(kInit.good() && kStart.good() && kStop.good(), "a codec list leaves the codec's own registers");
static_assert([] {
    for (const Allowed &a : kAllowed) /* not the power key's reset, the keys, a converter or a regulator of the board */
        if (a.reg >= 0x0a00 && a.reg < 0x2300) return false;
    return true;
}());

/* Runs a list. `bus` has read(reg, value) and write(reg, value), false if that failed; nothing more is written after that */
template <class Bus, size_t Most> bool run(Bus &bus, const Steps<Most> &list) noexcept {
    for (size_t i = 0u; i < list.count; ++i) {
        const Step &s = list.step[i];
        if (!allowed(s)) return false;
        uint16_t value = s.value;
        if (s.mask != 0xffffu && !set_or_clear(s.reg)) {
            uint16_t old = 0u;
            if (!bus.read(s.reg, old)) return false;
            value = uint16_t((old & ~s.mask) | s.value);
        }
        if (!bus.write(s.reg, value)) return false;
        if (s.wait_us) bus.wait(s.wait_us);
    }
    return true;
}

} // namespace astro::sound::codec
