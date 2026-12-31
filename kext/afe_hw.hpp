// SPDX-License-Identifier: MIT
/* The MT6873's audio block (AFE, 0x11210000): its power domain and clocks, and two
 * stereo streams: from RAM (DL1) to the serial link to the codec (ADDA), and from there to RAM (VUL12).
 * No macOS in here, so sound_test.cpp can run it against a model.
 *
 * Everything runs from the board's 26 MHz oscillator, as the codec does, so there are no audio PLLs and no second clock to drift against. Between streams the
 * block has no power, and a register of it must not be touched then: that would hang the bus. Registers and values are those that Linux 6.18 uses at work
 * (mt8192-afe-pcm.c, mt8192-dai-adda.c, mtk-pm-domains.c); this is another implementation. */
#pragma once
#include <stdint.h>

namespace astro::sound {

inline constexpr uint64_t kTopPa = 0x10000000ull, kInfraPa = 0x10001000ull, kPowerPa = 0x10006000ull, kAfePa = 0x11210000ull;

enum class Result { Ok, NoPower, NoMemory, PowerStays, NotReady };

struct Rate {
    uint32_t hz, general, adda; /* its number for memory and interrupts, and for the ADDA */
};
inline constexpr Rate kRates[] = {{44100u, 9u, 7u}, {48000u, 10u, 8u}};

inline constexpr const Rate *find_rate(uint32_t hz) noexcept {
    for (const Rate &r : kRates)
        if (r.hz == hz) return &r;
    return nullptr;
}

/* What moves a stream between the ring and the rest of the block, with the interrupt that counts its frames */
struct Port {
    uint32_t con0, base_msb, base, cur, end_msb, end, on, interrupt, count, rate, rate_shift;
};
inline constexpr Port kPlay = {0x4cu, 0x50u, 0x54u, 0x5cu, 0x60u, 0x64u, 1u << 4, 1u << 0, 0x300u, 0x2e4u, 0u};
inline constexpr Port kRecord = {0x374u, 0x378u, 0x37cu, 0x384u, 0x388u, 0x38cu, 1u << 31, 1u << 13, 0x608u, 0x2e8u, 20u};

/* A stream of two channels, with 16 bits a sample or with 32, of which the codec has the upper 24 */
struct Stream {
    uint64_t pa;
    uint32_t frames, frame_bytes, period; /* an interrupt after every `period` frames */
    uint32_t hz;
};

template <class Region> struct Afe {
    Region top, infra, power, regs;
    void (*delay_us)(unsigned) = nullptr;
    bool on = false;

    static constexpr uint32_t kDomain = 1u << 21, kPwrCon = 0x354u, kProtect = 1u << 4;
    enum : uint32_t { TOP_CON0 = 0x0, DAC_CON0 = 0x10, CONN3 = 0x2c, CONN4 = 0x30, CONN_24BIT = 0x48, DL_SRC2_CON0 = 0x108, DL_SRC2_CON1 = 0x10c, UL_SRC_CON0 = 0x114,
                      ADDA_TOP_CON0 = 0x120, UL_DL_CON0 = 0x124, PREDIS_CON0 = 0x260, PREDIS_CON1 = 0x264, UL_IIR = 0x290, DAC_MON = 0x2ec, IRQ_CON0 = 0x3a0, IRQ_STATUS = 0x3a4,
                      IRQ_CLR = 0x3a8, IRQ_EN = 0x3b4, CONN21 = 0x470, CONN22 = 0x474, MEMIF_CON0 = 0x8cc, CONN_24BIT_1 = 0x994, SDM_DCCOMP = 0xc50, SDM_AUTO_RESET = 0xc74,
                      LINK_CFG0 = 0xe00, LINK_RX_CFG0 = 0xe20, LINK_PADS = 0xe40 };

    static void change(Region &r, uint32_t reg, uint32_t clear, uint32_t set) noexcept { r.wr32(reg, (r.rd32(reg) & ~clear) | set); }

    template <class Done> bool wait(Done done) noexcept {
        for (unsigned i = 0u; i < 1000u; ++i) {
            if (done()) return true;
            delay_us(10u);
        }
        return false;
    }
    /* Both status registers count */
    uint32_t powered() noexcept { return (power.rd32(0x16c) & kDomain ? 1u : 0u) + (power.rd32(0x170) & kDomain ? 1u : 0u); }

    /* The clocks outside of the block: both from the 26 MHz, and on. All of these registers have a set and a clear side, so other drivers' bits stay */
    void outer_clocks(bool run) noexcept {
        if (run) {
            infra.wr32(0x8c, 1u << 25);
            infra.wr32(0xa8, 1u << 4);
            top.wr32(0x88, 1u << 31 | 3u << 24);
            top.wr32(0x98, 1u << 7 | 3u);
            top.wr32(0x08, 3u);
        } else {
            top.wr32(0x94, 1u << 7);
            top.wr32(0x84, 1u << 31);
            infra.wr32(0xa4, 1u << 4);
            infra.wr32(0x88, 1u << 25);
        }
    }

    /* Also when it is on already, or half */
    Result power_up() noexcept {
        change(power, kPwrCon, 0u, 1u << 2);
        change(power, kPwrCon, 0u, 1u << 3);
        if (!wait([&] { return powered() == 2u; })) return Result::NoPower;
        change(power, kPwrCon, 1u << 4, 0u); /* clock */
        change(power, kPwrCon, 1u << 1, 0u); /* isolation */
        change(power, kPwrCon, 0u, 1u);      /* reset */
        outer_clocks(true);                  /* the memory needs the 26 MHz to come up */
        change(power, kPwrCon, 1u << 8, 0u);
        if (!wait([&] { return !(power.rd32(kPwrCon) & 1u << 12); })) return Result::NoMemory;
        infra.wr32(0x718, kProtect);
        if (!wait([&] { return !(infra.rd32(0x724) & kProtect); })) return Result::NotReady;
        change(regs, TOP_CON0, 1u << 2, 1u << 29); /* the block's own clock; idle parts stop theirs */
        on = true;
        return Result::Ok;
    }

    /* With no stream. If it does not go off it stays as it is, and power_up() can be called again */
    Result power_down() noexcept {
        if (on) change(regs, TOP_CON0, 0u, 1u << 2);
        on = false;
        infra.wr32(0x714, kProtect);
        if (!wait([&] { return (infra.rd32(0x724) & kProtect) != 0u; })) return Result::PowerStays;
        change(power, kPwrCon, 0u, 1u << 8);
        if (!wait([&] { return (power.rd32(kPwrCon) & 1u << 12) != 0u; })) return Result::PowerStays;
        change(power, kPwrCon, 0u, 1u << 1);
        change(power, kPwrCon, 0u, 1u << 4);
        change(power, kPwrCon, 1u, 0u);
        change(power, kPwrCon, 1u << 2, 0u);
        change(power, kPwrCon, 1u << 3, 0u);
        if (!wait([&] { return powered() == 0u; })) return Result::PowerStays;
        outer_clocks(false);
        return Result::Ok;
    }

    /* After power_up(): the block runs, with the ways between its parts, and nothing moves yet. With `loop` it records what it plays, instead of the codec */
    bool open(bool loop) noexcept {
        if (!on) return false;
        regs.wr32(IRQ_CON0, 0u);
        regs.wr32(IRQ_CLR, ~0u);
        change(regs, MEMIF_CON0, 1u << 1, 0u);
        regs.wr32(CONN_24BIT, ~0u);
        regs.wr32(CONN_24BIT_1, ~0u);
        regs.wr32(CONN3, 1u << 5); /* what is played, left and right, to the DAC */
        regs.wr32(CONN4, 1u << 6);
        regs.wr32(CONN21, loop ? 1u << 5 : 1u << 3); /* that, or the ADC's left and right, to what is recorded */
        regs.wr32(CONN22, loop ? 1u << 6 : 1u << 4);
        change(regs, DAC_CON0, 0u, 1u);
        return wait([&] { return (regs.rd32(DAC_MON) & 1u) != 0u; });
    }
    /* With no stream and no converter */
    void close() noexcept {
        delay_us(130u); /* a sample at the lowest rate */
        change(regs, DAC_CON0, 1u, 0u);
        (void)wait([&] { return !(regs.rd32(DAC_MON) & 1u); });
        regs.wr32(IRQ_CLR, ~0u);
    }

    /* All of a stream but its start */
    bool prepare(const Port &p, const Stream &s) noexcept {
        const Rate *rate = find_rate(s.hz);
        const uint32_t bytes = s.frames * s.frame_bytes;
        if (!on || !rate || (s.frame_bytes != 4u && s.frame_bytes != 8u) || !s.frames || s.pa & 15u || bytes & 15u || (s.pa + bytes - 1u) >> 34 || !s.period ||
            s.period > 0x3ffffu || s.pa >> 32 != (s.pa + bytes - 1u) >> 32)
            return false;
        regs.wr32(p.base_msb, uint32_t(s.pa >> 32));
        regs.wr32(p.base, uint32_t(s.pa));
        regs.wr32(p.end_msb, uint32_t(s.pa >> 32));
        regs.wr32(p.end, uint32_t(s.pa + bytes - 1u));
        change(regs, p.con0, 15u << 24 | 1u << 8 | 1u << 4 | 3u, rate->general << 24 | (s.frame_bytes == 8u ? 2u : 0u));
        regs.wr32(p.count, s.period);
        change(regs, p.rate, 15u << p.rate_shift, rate->general << p.rate_shift);
        change(regs, IRQ_EN, 0u, p.interrupt);
        return true;
    }
    void go(const Port &p) noexcept {
        change(regs, DAC_CON0, 0u, p.on);
        change(regs, IRQ_CON0, 0u, p.interrupt);
    }
    void stop(const Port &p) noexcept {
        change(regs, DAC_CON0, p.on, 0u);
        change(regs, IRQ_CON0, p.interrupt, 0u);
        regs.wr32(IRQ_CLR, p.interrupt);
    }

    /* The way to the codec. The link has a signal from here on, silence without a stream, which the codec needs before its converters go on */
    void dac(uint32_t hz) noexcept {
        change(regs, TOP_CON0, 3u << 25, 0u); /* clocks of the filter and of its predistortion */
        regs.wr32(PREDIS_CON0, 0u);
        regs.wr32(PREDIS_CON1, 0u);
        regs.wr32(DL_SRC2_CON0, find_rate(hz)->adda << 28 | 3u << 24 | 3u << 11 | 1u << 1); /* eight times oversampled, neither channel muted, with gain */
        regs.wr32(DL_SRC2_CON1, 0xf74fu << 16);                                           /* -0.3 dB, so that the filter has room */
        change(regs, SDM_DCCOMP, 1u << 28 | 0x3fu, 0x1du);
        regs.wr32(SDM_AUTO_RESET, 1u << 31 | 0x190000u);
        change(regs, UL_DL_CON0, 0u, 1u);
        change(regs, DL_SRC2_CON0, 0u, 1u);
        converters |= 1u;
    }
    /* The way from the codec, at 48 kHz: the analog microphones, less what is below 35 Hz */
    void adc() noexcept {
        static constexpr uint32_t kFilter[] = {0u, 0x00003fb8u, 0x3fb80000u, 0x3fb80000u, 0x0000c048u};
        change(regs, TOP_CON0, 1u << 24, 0u);
        regs.wr32(LINK_PADS, 0x30u);
        regs.wr32(LINK_CFG0, 0u);
        for (uint32_t i = 0u; i < 5u; ++i) regs.wr32(UL_IIR + 4u * i, kFilter[i]);
        regs.wr32(UL_SRC_CON0, 3u << 17 | 1u << 10);
        change(regs, ADDA_TOP_CON0, 1u, 0u);
        change(regs, LINK_RX_CFG0, 1u, 0u);
        change(regs, UL_DL_CON0, 0u, 1u);
        change(regs, UL_SRC_CON0, 0u, 1u);
        converters |= 2u;
    }
    void dac_off() noexcept { converter_off(1u, DL_SRC2_CON0, 3u << 25); }
    void adc_off() noexcept { converter_off(2u, UL_SRC_CON0, 1u << 24); }
    uint32_t converters = 0u;
    void converter_off(uint32_t which, uint32_t reg, uint32_t gates) noexcept {
        if (!(converters & which)) return;
        converters &= ~which;
        change(regs, reg, 1u, 0u);
        if (!converters) change(regs, UL_DL_CON0, 1u, 0u);
        delay_us(130u);
        change(regs, TOP_CON0, 0u, gates);
    }

    /* The Port::interrupt bits of those that came. They are level-triggered: they stay until they are cleared here */
    uint32_t take_interrupts() noexcept {
        const uint32_t status = regs.rd32(IRQ_STATUS);
        if (status) regs.wr32(IRQ_CLR, status);
        return status;
    }
    /* The frame that is read or written next. It moves by what the block takes at once */
    uint32_t frame(const Port &p, const Stream &s) noexcept {
        const uint32_t at = regs.rd32(p.cur) - uint32_t(s.pa);
        return at < s.frames * s.frame_bytes ? at / s.frame_bytes : 0u; /* before the first time the register is 0 */
    }
};

/* 24 bits as the number from -1 to 1 that macOS mixes with, in its bits: the kernel does not use the floating-point registers */
inline constexpr uint32_t float_of(int32_t sample) noexcept {
    if (!sample) return 0u;
    const uint32_t sign = sample < 0 ? 1u << 31 : 0u, size = sample < 0 ? 0u - uint32_t(sample) : uint32_t(sample);
    const uint32_t top = 31u - uint32_t(__builtin_clz(size)); /* 0 to 23 */
    return sign | (127u - 23u + top) << 23 | ((size << (23u - top)) & 0x7fffffu);
}
static_assert(float_of(-0x800000) == 0xbf800000u && float_of(0x400000) == 0x3f000000u && float_of(1) == 0x34000000u && float_of(0x7fffff) == 0x3f7ffffeu);

/* Where the stream is in its ring, and when a round began. The position moves in bursts of up to 56 frames, over a millisecond, which is too coarse for macOS's
 * clock. The interrupt counts single frames of the same clock: it gives the time, and the position only says which interrupt it was. */
struct Ring {
    uint32_t frames = 0u, period = 0u, last = 0u; /* a round is a whole number of periods */
    uint64_t total = 0u, rounds = 0u;

    struct Began {
        uint32_t rounds, ago; /* how many rounds began since the last call, and how many frames before this interrupt the latest did */
    };

    /* The position `now`, some `expected` frames after the last one by the clock: also right when it went round more than once in between */
    void advance(uint32_t now, uint64_t expected) noexcept {
        uint64_t moved = (now + frames - last) % frames;
        if (expected > moved) moved += (expected - moved + frames / 2u) / frames * frames;
        total += moved;
        last = now;
    }
    /* At an interrupt, less than half a period late */
    Began interrupt(uint32_t now, uint64_t expected) noexcept {
        advance(now, expected);
        const uint64_t at = (total + period / 2u) / period * period;
        const uint64_t round = at / frames;
        const Began b{round > rounds ? uint32_t(round - rounds) : 0u, uint32_t(at % frames)};
        if (b.rounds) rounds = round;
        return b;
    }
};

} // namespace astro::sound
