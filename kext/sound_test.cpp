// SPDX-License-Identifier: MIT
/* afe_hw.hpp and codec_mt6359.hpp on the computer, against models of the audio block and of the codec's registers.
 *   clang++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined sound_test.cpp && ./a.out        with an argument it prints the codec's lists */
#include "afe_hw.hpp"
#include "codec_mt6359.hpp"
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>
using namespace astro::sound;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

/* The chip around the block. An access to the block without power or a clock ends the test: on the Astro it would hang the bus */
struct Chip {
    std::map<uint32_t, uint32_t> spm{{0x354, 0x112}}, infra{{0x94, 1u << 25}, {0xac, 1u << 4}, {0x724, 1u << 4}}, top{{0x80, 0x85000000}, {0x90, 0x00000082}}, afe;
    bool stuck = false; /* the power switch */
    unsigned waited = 0u;
    bool powered() { return (spm[0x354] & 0x10c) == 0xc && spm[0x354] & 1 && !(spm[0x354] & 0x12); }
    bool reachable() { return powered() && !(infra[0x724] & 1u << 4) && !(infra[0x94] & 1u << 25) && !(infra[0xac] & 1u << 4) && !(top[0x80] & 0x83000000) && !(top[0x90] & 0x83); }
} chip;
void pass(unsigned us) { chip.waited += us; }

struct Region {
    int which = 0;
    uint32_t rd32(uint32_t reg) {
        if (which == 0) return chip.top[reg];
        if (which == 1) return chip.infra[reg];
        if (which == 2) {
            const uint32_t con = chip.spm[0x354];
            if (reg == 0x16c || reg == 0x170) return !chip.stuck && con & (reg == 0x16c ? 4u : 8u) ? 1u << 21 | 1u : 1u;
            return reg == 0x354 ? (con & ~(1u << 12)) | (con & 1u << 8) << 4 : chip.spm[reg];
        }
        CHECK(chip.reachable());
        CHECK(reg == 0 || !(chip.afe[0] & 4u));
        if (reg == 0x2ec) return chip.afe[0x10] & 1u;
        return chip.afe[reg];
    }
    void wr32(uint32_t reg, uint32_t v) {
        if (which == 0) {
            if (reg == 0x84 || reg == 0x94) chip.top[reg - 4] |= v;
            else if (reg == 0x88 || reg == 0x98) chip.top[reg - 8] &= ~v;
            else CHECK(reg == 0x08 && v == 3u);
        } else if (which == 1) {
            if (reg == 0x88) chip.infra[0x94] |= v;
            else if (reg == 0x8c) chip.infra[0x94] &= ~v;
            else if (reg == 0xa4) chip.infra[0xac] |= v;
            else if (reg == 0xa8) chip.infra[0xac] &= ~v;
            else if (reg == 0x714) chip.infra[0x724] |= v;
            else if (reg == 0x718) chip.infra[0x724] &= ~v;
            else CHECK(!"another register of infracfg");
        } else if (which == 2) {
            CHECK(reg == 0x354); /* no other domain's */
            chip.spm[reg] = v;
            if (!(v & 1u)) chip.afe = {{0x0, 0x9e0c0304}, {0x4c, 0x00330020}, {0xc50, 0x1000003f}, {0x3b4, 0u}}; /* reset; the values are made up */
        } else {
            CHECK(chip.reachable());
            CHECK(reg == 0 || !(chip.afe[0] & 4u));
            if (reg == 0x3a8) chip.afe[0x3a4] &= ~v;
            else chip.afe[reg] = v;
        }
    }
};

static Afe<Region> make() {
    Afe<Region> a{};
    a.top.which = 0, a.infra.which = 1, a.power.which = 2, a.regs.which = 3, a.delay_us = pass;
    return a;
}

static void test_stream() {
    auto a = make();
    const Stream s{0x1'8001'0000, 16384, 8, 4096, 48000}, m{0x8000'0000, 16384, 8, 4096, 48000};
    CHECK(!a.open(false) && !a.prepare(kPlay, s)); /* no power yet */
    CHECK(a.power_up() == Result::Ok);
    CHECK(a.power_up() == Result::Ok); /* on already */
    CHECK(a.open(false));
    CHECK(chip.afe[0x2c] == 0x20 && chip.afe[0x30] == 0x40 && chip.afe[0x470] == 8 && chip.afe[0x474] == 16);
    CHECK(a.prepare(kPlay, s));
    CHECK(chip.afe[0x50] == 1 && chip.afe[0x54] == 0x80010000 && chip.afe[0x60] == 1 && chip.afe[0x64] == 0x80010000 + 16384 * 8 - 1);
    CHECK(chip.afe[0x4c] == 0x0a330022); /* 48 kHz, 32 bits, two channels */
    CHECK(chip.afe[0x300] == 4096 && (chip.afe[0x2e4] & 15) == 10 && chip.afe[0x3b4] == 1);
    a.dac(48000);
    CHECK(chip.afe[0x108] == 0x83001803 && chip.afe[0x10c] == 0xf74f0000 && chip.afe[0xc50] == 0x1d && chip.afe[0xc74] == 0x80190000);
    CHECK(chip.afe[0x10] == 1 && !chip.afe[0x3a0]); /* not started yet */
    a.go(kPlay);
    CHECK(chip.afe[0x10] == 0x11 && chip.afe[0x3a0] == 1);
    CHECK(a.frame(kPlay, s) == 0); /* nothing fetched yet */
    chip.afe[0x5c] = 0x80010000 + 100 * 8;
    CHECK(a.frame(kPlay, s) == 100);
    /* Recording joins, and playing stops meanwhile */
    CHECK(a.prepare(kRecord, m));
    a.adc();
    a.go(kRecord);
    CHECK(chip.afe[0x374] == 0x0a000002 && chip.afe[0x37c] == 0x80000000 && chip.afe[0x38c] == 0x8001ffff && chip.afe[0x608] == 4096);
    CHECK((chip.afe[0x2e8] >> 20 & 15) == 10 && chip.afe[0x3b4] == 0x2001 && chip.afe[0x114] == 0x60401);
    CHECK(chip.afe[0x10] == 0x80000011 && chip.afe[0x3a0] == 0x2001 && !(chip.afe[0] & 0x07000000));
    chip.afe[0x3a4] = 0x2005;
    CHECK(a.take_interrupts() == 0x2005 && !chip.afe[0x3a4] && !a.take_interrupts());
    a.stop(kPlay);
    a.dac_off();
    CHECK(chip.afe[0x10] == 0x80000001 && chip.afe[0x3a0] == 0x2000 && !(chip.afe[0x108] & 1) && chip.afe[0x124] & 1 && (chip.afe[0] & 0x07000000) == 0x06000000);
    a.stop(kRecord);
    a.adc_off();
    a.adc_off();
    CHECK(!(chip.afe[0x114] & 1) && !(chip.afe[0x124] & 1));
    a.close();
    CHECK(!chip.afe[0x10] && !chip.afe[0x3a0]);
    CHECK(a.power_down() == Result::Ok && !chip.powered() && !a.on);
    CHECK(chip.top[0x80] & 1u << 31 && chip.top[0x90] & 1u << 7 && chip.infra[0x94] & 1u << 25 && chip.infra[0xac] & 1u << 4 && chip.infra[0x724] & 1u << 4);
    CHECK(a.power_up() == Result::Ok && a.open(true) && chip.afe[0x470] == 0x20 && chip.afe[0x474] == 0x40);
    CHECK(a.prepare(kPlay, {0x8000'0000, 16384, 4, 4096, 44100}));
    a.dac(44100);
    CHECK(chip.afe[0x4c] == 0x09330020 && chip.afe[0x108] == 0x73001803);
    a.dac_off();
    /* What it must not start */
    CHECK(!a.prepare(kPlay, {0x8000'0000, 16384, 8, 4096, 96000}));
    CHECK(!a.prepare(kPlay, {0x8000'0008, 16384, 8, 4096, 48000}));
    CHECK(!a.prepare(kPlay, {0x8000'0000, 16384, 6, 4096, 48000}));
    CHECK(!a.prepare(kPlay, {0xffff'0000, 16384, 8, 4096, 48000})); /* over 4 GB: the end would have other upper bits */
    CHECK(!a.prepare(kPlay, {0x4'0000'0000, 16384, 8, 4096, 48000}));
    CHECK(!a.prepare(kPlay, {0x8000'0000, 16384, 8, 0x40000, 48000}));
    a.close();
    CHECK(a.power_down() == Result::Ok);
    chip.stuck = true;
    CHECK(a.power_up() == Result::NoPower && !a.on);
    for (int32_t v = -0x800000; v < 0x800000; v += 12345) CHECK(std::bit_cast<float>(float_of(v)) == float(v) / 0x800000);
}

static void test_ring() {
    Ring r{16384, 4096};
    auto b = r.interrupt(4100, 4096);
    CHECK(!b.rounds && r.total == 4100);
    CHECK(!r.interrupt(8230, 4100).rounds);
    CHECK(!r.interrupt(12289, 4090).rounds);
    b = r.interrupt(16380, 4096); /* the position is a little behind: this is the round's beginning all the same */
    CHECK(b.rounds == 1 && b.ago == 0);
    b = r.interrupt(4096, 4096);
    CHECK(!b.rounds);
    b = r.interrupt(4120, 16384); /* three interrupts got lost, and the round began in one of them */
    CHECK(b.rounds == 1 && b.ago == 4096);
    b = r.interrupt(8200, 2 * 16384 + 4000);
    CHECK(b.rounds == 2 && b.ago == 8192);
    /* An hour with bursts, late interrupts and lost ones: no round is lost, none is told twice, and the time is as exact as the interrupt */
    Ring q{16384, 4096};
    srand(1);
    uint64_t n = 0, before = 0, rounds = 0;
    while (n < 48000ull * 3600 / 4096) {
        n += rand() % 100 ? 1 : 1 + rand() % 12;
        const uint64_t late = rand() % 60, at = n * 4096 + late;
        b = q.interrupt(uint32_t((at + rand() % 57) % 16384), at - before);
        before = at;
        rounds += b.rounds;
        CHECK(rounds == n / 4);
        CHECK(!b.rounds || b.ago == n % 4 * 4096);
    }
}

/* The codec's registers, all the chip's others, and what must never happen */
struct Bus {
    std::map<uint16_t, uint16_t> regs;
    std::vector<std::pair<uint16_t, uint16_t>> log;
    unsigned us = 0, fail_at = ~0u;
    bool read(uint16_t reg, uint16_t &v) { v = regs[reg]; return true; }
    bool write(uint16_t reg, uint16_t v) {
        if (log.size() == fail_at) return false;
        const uint16_t old = regs[reg];
        uint16_t bits = 0;
        for (const auto &a : codec::kAllowed) if (a.reg == reg) bits = a.bits;
        CHECK(bits);
        CHECK(reg != 0x0a12);
        if (codec::set_or_clear(reg)) {
            CHECK(!(v & ~bits));
            uint16_t &mode = regs[reg < 0xe0 ? 0xd8 : 0xde];
            mode = reg == 0xda || reg == 0xe0 ? mode | v : mode & ~v;
        } else {
            CHECK(!((old ^ v) & ~bits)); /* the other bits are as before */
            if (reg == 0x260c) CHECK((v & 0x7f) >= codec::kGainSpeaker && (v >> 7 & 0x1f) == (v & 0x7f)); /* never louder than the speakers' own gain */
            if (reg == 0x2588 && v & 0x0f00) CHECK((regs[0x260c] & 0x1f) >= codec::kGainSpeaker && regs[0x25a4] & 0x10); /* converters on only with supplies and gain */
            regs[reg] = v;
        }
        log.push_back({reg, v});
        return true;
    }
    void wait(uint16_t t) { us += t; }
};

static void test_codec() {
    using namespace codec;
    CHECK(!allowed({0x0a12, 0xffff, 0x21e0, 0}));
    CHECK(!allowed({0x1c9a, 1, 0, 0}) && !allowed({0x07a8, 0xffff, 0x2000, 0}) && !allowed({0x07a8, 0x2001, 0x2000, 0}) && !allowed({0x25a2, 0x0010, 0x0011, 0}));
    CHECK(allowed({0x07a8, 0x2000, 0x2000, 0}));
    Steps<1> bad;
    bad.bits(0x0a12, 1, 0);
    Bus none;
    CHECK(!run(none, bad) && none.log.empty());

    Bus b;
    for (const auto &a : kAllowed) b.regs[a.reg] = uint16_t(0x5a5a & ~a.bits); /* others' bits */
    b.regs[0xd8] = 0x7249, b.regs[0xde] = 0x0201;
    CHECK(run(b, kInit));
    const auto idle = b.regs;
    CHECK((idle.at(0x07a8) & 0x2000) == 0);
    CHECK(run(b, kStart));
    CHECK(b.regs[0x2588] == 0x3aff && b.regs[0x258a] == 0x7703 && b.regs[0x258c] == 0x8133 && b.regs[0x259a] == 0xf200 && (b.regs[0x260c] & 0xfff) == 0x050a);
    CHECK((b.regs[0x07a8] & 0x2000) && !(b.regs[0x230c] & 0x66) && !(b.regs[0x2396] & 0xc5) && b.regs[0x239e] == 0x000b && b.regs[0x24de] == 0xc801);
    CHECK((b.regs[0x25a4] & 0x15) == 0x15 && (b.regs[0x25a2] & 0x11) == 1 && (b.regs[0xd8] & 0xfff) == 0x249 && (b.regs[0xde] & 7) == 1);
    const unsigned start_us = b.us;
    CHECK(run(b, kStop));
    CHECK(!(b.regs[0x2588] & 0x0fff) && !(b.regs[0x258a] & 0xff) && (b.regs[0x260c] & 0xfff) == 0x0f9f && !(b.regs[0x25a4] & 0x15) && (b.regs[0x25a2] & 0x11) == 0x10);
    CHECK(!(b.regs[0x07a8] & 0x2000) && (b.regs[0x230c] & 0x66) == 0x66 && (b.regs[0x2396] & 0xc5) == 0xc5 && !(b.regs[0x24de] & 1) && !(b.regs[0x2536] & 1));
    const auto off = b.regs;
    CHECK(run(b, kStart) && run(b, kStop) && b.regs == off); /* a second time ends the same */
    printf("codec: %zu + %zu + %zu steps, start %u us of pauses\n", kInit.count, kStart.count, kStop.count, start_us);
    /* A bus that fails: nothing after it */
    Bus f;
    f.fail_at = 10;
    CHECK(!run(f, kStart) && f.log.size() == 10);
}

template <size_t N> static void print(const char *name, const codec::Steps<N> &list) {
    printf("\n%s\n", name);
    for (size_t i = 0; i < list.count; ++i) {
        const auto &s = list.step[i];
        printf("%3zu  %04x  bits %04x = %04x", i + 1, s.reg, s.mask, s.value);
        if (s.wait_us) printf("  then %u us", s.wait_us);
        printf("\n");
    }
}

int main(int argc, char **) {
    if (argc > 1) {
        printf("allowed registers and bits\n");
        for (const auto &a : codec::kAllowed) printf("%04x  %04x  %s\n", a.reg, a.bits, a.what);
        print("once", codec::kInit), print("start", codec::kStart), print("stop", codec::kStop);
        return 0;
    }
    test_stream(), test_ring(), test_codec();
    puts("sound_test: ok");
}
