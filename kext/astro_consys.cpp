// SPDX-License-Identifier: MIT
#include "astro_consys.hpp"

namespace astro::connac {
namespace {

/* The power domain, in SPM */
constexpr uint32_t kSpmClock = 0x0u, kSpmKey = 0x0B160001u, kStatus = 0x16Cu, kStatus2nd = 0x170u, kConn = 1u << 1;
constexpr uint32_t kControl = 0x304u, kRunning = 1u << 0, kIsolated = 1u << 1, kOn = 1u << 2, kOn2nd = 1u << 3, kClockOff = 1u << 4;
/* infracfg: clock gates and the bus's guards against a chip that is off */
constexpr uint32_t kGate0Set = 0x80u, kGate0Clear = 0x84u, kGate0State = 0x90u, kGate3Clear = 0xC4u, kGateConn = 1u << 3, kGateBtif = 1u << 31, kGateCcif4 = 1u << 28;
constexpr uint32_t kGuardSet = 0x2A0u, kGuardClear = 0x2A4u, kGuardState = 0x228u, kGuard1Set = 0x2A8u, kGuard1Clear = 0x2ACu, kGuard1State = 0x258u;
constexpr uint32_t kGuardFirst = 0x42000u, kGuardSecond = 0x4000u, kGuardThird = 0x400u;
constexpr uint32_t kEmiMap = 0x380u, kPeriMap = 0x388u, kMapMask = 0xFFFFu; /* where the chip's view of RAM and of 0x10003000 leads */
constexpr uint32_t kReset = 0x18u, kResetKey = 0x88000000u, kResetConn = 1u << 12;
constexpr uint32_t kPeriConfig = 0x314u, kCcifAck = 0x14u;
/* The chip itself */
constexpr uint32_t kMcu = 0x2000u, kIdle = kMcu + 0x600u, kIdleValue = 0x1D1Eu, kBtEntry = kMcu + 0x504u, kWifiEntry = kMcu + 0x508u, kBusTimeout = kMcu + 0x440u;
constexpr uint32_t kVersion = 0xB1010u, kVersionValue = 0x10070000u, kFront = 0xB3000u, kEmiMode = 0xC1168u, kRadioChip = 0xC1130u, kClock = 0xC1200u;
/* BTIF */
constexpr uint32_t kData = 0x0u, kInterrupts = 0x4u, kFifo = 0x8u, kLine = 0xCu, kState = 0x14u, kDma = 0x4Cu, kLevels = 0x60u, kWake = 0x64u, kHandshake = 0x6Cu;
constexpr uint32_t kHasData = 1u << 0, kEmpty = 1u << 6, kFifoBytes = 16u, kSettle = 4u;

constexpr uint32_t kProgramHead = 48u, kPatchHead = 30u, kEmiBytesMax = 0x400000u;
constexpr uint32_t kDumpAt = 0x68000u, kDumpBytes = 0xA0000u; /* where the chip's programs leave state and, after a crash, a dump */

uint32_t word(const uint8_t *p) noexcept { return p[0] | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

uint16_t sum(const uint8_t *data, uint32_t length) noexcept { /* CRC-16, 0xA001 */
    uint32_t c = 0;
    while (length--) {
        c ^= *data++;
        for (int bit = 0; bit < 8; ++bit) c = c >> 1 ^ (c & 1u ? 0xA001u : 0u);
    }
    return uint16_t(c);
}

} // namespace

bool Consys::poll(uintptr_t at, uint32_t mask, uint32_t value, uint32_t us) const noexcept {
    for (uint32_t t = 0;; t += 10u) {
        if ((get(at) & mask) == value) return true;
        if (t >= us) break;
        h.wait_us(10u);
    }
    h.log("[CONSYS] register %x stays at %x, wanted %x of %x\n", uint32_t(at & 0xFFFu), get(at), value, mask);
    return false;
}

bool Consys::powered() const noexcept {
    return (get(h.spm + kStatus) & get(h.spm + kStatus2nd) & kConn) && (get(h.spm + kControl) & 0x1Fu) == (kRunning | kOn | kOn2nd);
}

bool Consys::power_off() noexcept {
    put(h.infra + kGuardSet, kGuardFirst);
    if (!poll(h.infra + kGuardState, kGuardFirst, kGuardFirst, 10000u)) return false;
    put(h.infra + kGuardSet, kGuardSecond);
    if (!poll(h.infra + kGuardState, kGuardSecond, kGuardSecond, 10000u)) return false;
    put(h.infra + kGuard1Set, kGuardThird);
    if (!poll(h.infra + kGuard1State, kGuardThird, kGuardThird, 10000u)) return false;
    const uintptr_t control = h.spm + kControl;
    change(control, 0u, kIsolated);
    change(control, 0u, kClockOff);
    change(control, kRunning, 0u);
    change(control, kOn2nd, 0u);
    change(control, kOn, 0u);
    if (!poll(h.spm + kStatus, kConn, 0u, 10000u) || !poll(h.spm + kStatus2nd, kConn, 0u, 10000u)) return false;
    put(h.infra + kGate0Set, kGateConn);
    h.wait_us(100u);
    put(h.ccif + kCcifAck, 0xFFu);
    return true;
}

bool Consys::power_on() noexcept {
    change(h.infra + kEmiMap, kMapMask, 0x6000u);
    change(h.infra + kPeriMap, kMapMask, 0x1000u);
    change(h.pins + 0x450u, 0xFFFF0000u, 0x11110000u);
    change(h.pins + 0x460u, 0x0FFFFFFFu, 0x01111111u);
    change(h.drive, 0x3FFFF000u, 0x01209000u);
    change(h.drive + 0x10u, 0x7FFFu, 0u);
    change(h.watchdog + kReset, 0xFF000000u, kResetKey | kResetConn);
    put(h.spm + kSpmClock, kSpmKey);

    put(h.infra + kGate3Clear, kGateCcif4);
    put(h.infra + kGate0Clear, kGateConn);
    const uintptr_t control = h.spm + kControl;
    change(control, 0u, kOn);
    change(control, 0u, kOn2nd);
    if (!poll(h.spm + kStatus, kConn, kConn, 10000u) || !poll(h.spm + kStatus2nd, kConn, kConn, 10000u)) return false;
    change(control, kClockOff, 0u);
    change(control, kIsolated, 0u);
    change(control, 0u, kRunning);
    put(h.infra + kGuard1Clear, kGuardThird);
    if (!poll(h.infra + kGuard1State, kGuardThird, 0u, 10000u)) return false;
    put(h.infra + kGuardClear, kGuardSecond);
    if (!poll(h.infra + kGuardState, kGuardSecond, 0u, 10000u)) return false;
    put(h.infra + kGuardClear, kGuardFirst);
    if (!poll(h.infra + kGuardState, kGuardFirst, 0u, 10000u)) return false;
    put(h.peri + kPeriConfig, 1u);
    h.wait_us(10000u);
    if (!poll(h.chip + kVersion, ~0u, kVersionValue, 200000u)) return false;
    h.log("[CONSYS] on: hardware %x, ROM %x\n", get(h.chip + kMcu), get(h.chip + kMcu + 4u));
    return true;
}

/* Code that the chip runs from the RAM it shares with us: 0xF0000000 in its view */
bool Consys::load(const Code &code) noexcept {
    if (code.length <= kProgramHead) return false;
    const uint32_t address = word(code.data + 24) & ~0xFFu, at = address & 0x0FFFFFFFu, length = code.length - kProgramHead;
    if (address >> 28 != 0xFu || at + length > kEmiBytesMax) return h.log("[CONSYS] a program for %x?\n", address), false;
    const uint8_t *from = code.data + kProgramHead;
    for (uint32_t n = 0; n < length; n += 4u) { /* aligned words: the RAM is mapped as Device memory */
        uint32_t w = 0u;
        for (uint32_t k = 0; k < 4u && n + k < length; ++k) w |= uint32_t(from[n + k]) << 8u * k;
        *reinterpret_cast<volatile uint32_t *>(h.emi + at + n) = w;
    }
    h.log("[CONSYS] %x bytes of code at %x\n", length, address);
    return true;
}

/* The analogue part, the clock it shares with the phone and the lines to the radio chip (MT6635): values of MediaTek's for this SoC */
void Consys::radio_front() noexcept {
    change(h.chip + kEmiMode, 0u, 1u);
    static constexpr uint32_t kValues[][2] = {{0x10u, 0u}, {0x18u, 0x144B0160u}, {0x40u, 0x10990C13u}, {0x58u, 0xCD258051u},
                                              {0x78u, 0xC5258251u}, {0x94u, 0xC5258251u}, {0x100u, 0x10990C13u}};
    for (const auto &v : kValues) put(h.chip + kFront + v[0], v[1]);
    put(h.chip + kBtEntry, 0xF0110000u);
    put(h.chip + kWifiEntry, 0xF01D0000u);
    const uintptr_t clock = h.chip + kClock;
    for (uint32_t at = 0x44u; at <= 0x5Cu; at += 8u) {
        put(clock + at, 0x02080706u);
        change(clock + at + 4u, 1u << 16, 0u);
    }
    for (uint32_t source = 0x1010u; source <= 0x8080u; source <<= 1) change(clock + 0x40u, 0u, source);
    change(clock + 0x40u, 1u << 8, 0u);
    change(h.chip + kRadioChip, 1u << 8, 0u);
    change(h.pins + 0x50u, 0u, 1u << 20);
    change(h.pins + 0x150u, 0u, 1u << 20);
    change(h.pins + 0x460u, 0x70000u, 0u); /* a pin of ours, high, until the chip runs */
    put(h.chip + kBusTimeout, 0x90000002u);
}

void Consys::port_open() noexcept {
    put(h.infra + kGate0Clear, kGateBtif);
    put(h.btif + kLine, 0u);
    put(h.btif + kHandshake, 1u);
    for (uint32_t which = 1u << 1; which <= 1u << 2; which <<= 1) put(h.btif + kFifo, which), put(h.btif + kFifo, 0u);
    put(h.btif + kLevels, 0x18u); /* 8 to send, 1 to receive, no loopback */
    put(h.btif + kDma, 1u << 2); /* no DMA */
    put(h.btif + kInterrupts, 0u);
    have = 0u;
}

bool Consys::port_write(const uint8_t *data, uint32_t length) noexcept {
    for (uint32_t idle = 0; length;) {
        const uint32_t room = get(h.btif + kState) & kEmpty ? kFifoBytes : 0u;
        if (!room) {
            if (++idle > 100000u) return h.log("[CONSYS] the port takes nothing, state %x, %u bytes left\n", get(h.btif + kState), length), false;
            h.wait_us(1u);
            ++waited;
            continue;
        }
        idle = 0u;
        for (uint32_t n = 0; n < room && length; ++n, --length) *reinterpret_cast<volatile uint8_t *>(h.btif + kData) = *data++;
        __asm__ volatile("dsb sy" ::: "memory");
        h.wait_us(kSettle); /* "empty" may still be what it was before these bytes. They take 16 us, so this costs nothing */
        waited += kSettle;
    }
    return true;
}

/* Until rx has that many bytes */
bool Consys::port_read(uint32_t length, uint32_t us) noexcept {
    if (length > sizeof(rx)) return false;
    for (uint32_t t = 0; have < length;) {
        if (get(h.btif + kState) & kHasData) {
            rx[have++] = *reinterpret_cast<volatile uint8_t *>(h.btif + kData);
        } else {
            if (t >= us) return false;
            const uint32_t pause = t < 5000u ? 5u : 2000u; /* the long ones sleep. The port holds 16 bytes and the handshake stops the chip then */
            h.wait_us(pause);
            t += pause;
        }
    }
    return true;
}

/* 0x80 | number << 3 | the last one seen; type << 4 | length, 12 bits; sum of these three; data; CRC-16 */
bool Consys::packet(const uint8_t *data, uint32_t length) noexcept {
    uint8_t p[40];
    if (length + 6u > sizeof(p)) return false;
    p[0] = uint8_t(0x80u | (checked ? sent << 3 | seen : 0u));
    p[1] = uint8_t(4u << 4 | length >> 8);
    p[2] = uint8_t(length);
    p[3] = checked ? uint8_t(p[0] + p[1] + p[2]) : 0u;
    for (uint32_t n = 0; n < length; ++n) p[4u + n] = data[n];
    const uint16_t crc = checked ? sum(data, length) : 0u;
    p[4u + length] = uint8_t(crc);
    p[5u + length] = uint8_t(crc >> 8);
    if (checked) sent = (sent + 1u) & 7u;
    return port_write(p, length + 6u);
}

/* Sends a command and waits for its event, whose first bytes have to be the expected ones */
bool Consys::ask(const uint8_t *question, uint32_t length, const uint8_t *expect, uint32_t expect_length, uint32_t us) noexcept {
    if (!packet(question, length)) return false;
    for (uint32_t packets = 0; packets < 8u; ++packets) {
        have = 0u;
        if (!port_read(4u, us)) return h.log("[CONSYS] no answer to command %x/%x\n", question[0], question[1]), state("[CONSYS] then\n"), false;
        const uint32_t bytes = uint32_t(rx[1] & 0xFu) << 8 | rx[2], number = rx[0] >> 3 & 7u;
        if (checked && uint8_t(rx[0] + rx[1] + rx[2]) != rx[3]) return h.log("[CONSYS] a packet with a wrong sum: %x %x %x %x\n", rx[0], rx[1], rx[2], rx[3]), false;
        if (!bytes) continue; /* only says that it has our packet */
        if (!port_read(4u + bytes + 2u, 100000u)) return h.log("[CONSYS] only %u of %u bytes came\n", have, bytes + 6u), false;
        if (checked) {
            if (sum(rx + 4, bytes) != (rx[4u + bytes] | rx[5u + bytes] << 8)) return h.log("[CONSYS] a packet with a wrong CRC\n"), false;
            seen = uint8_t(number);
            const uint8_t got[4] = {uint8_t(0x80u | seen), 0u, 0u, uint8_t(0x80u | seen)};
            if (!port_write(got, sizeof(got))) return false;
        }
        if (bytes >= expect_length) {
            uint32_t same = 0;
            while (same < expect_length && rx[4u + same] == expect[same]) ++same;
            if (same == expect_length) return true;
        }
        h.log("[CONSYS] command %x/%x: unexpected answer %x, %x bytes\n", question[0], question[1], word(rx + 4), bytes);
        if (rx[4] != 2u || rx[5] == question[1]) return false; /* the answer, but another one */
    }
    return false;
}

void Consys::state(const char *when) const noexcept {
    const uint32_t gates = get(h.infra + kGate0State);
    h.log(when);
    h.log("[CONSYS]   processor at %x, idle %x, %x; clock gates %x, %x\n", get(h.chip + 0x7104u), get(h.chip + kIdle), get(h.chip + kMcu + 0x16Cu), gates, get(h.infra + 0xD8u));
    if (gates & kGateBtif) return h.log("[CONSYS]   the port has no clock\n"); /* and its registers would not answer */
    h.log("[CONSYS]   port: state %x, interrupts %x/%x, DMA %x, levels %x\n", get(h.btif + kState), get(h.btif + kInterrupts), get(h.btif + kFifo), get(h.btif + kDma), get(h.btif + kLevels));
    h.log("[CONSYS]   port: wake %x, handshake %x, line %x, %u bytes came\n", get(h.btif + kWake), get(h.btif + kHandshake), get(h.btif + kLine), have);
}

void Consys::look() const noexcept {
    state("[CONSYS] as it was left\n");
    if (!(get(h.infra + kGate0State) & kGateBtif)) return;
    put(h.infra + kGate0Clear, kGateBtif);
    state("[CONSYS] the same, the port with a clock\n");
    put(h.infra + kGate0Set, kGateBtif);
}

/* The first question: which hardware. The ROM may not listen yet, or sleep */
bool Consys::hello() noexcept {
    static constexpr uint8_t kAsk[] = {1, 8, 16, 0, 2, 1, 0, 1, 8, 0, 0, 0x80, 0, 0, 0, 0, 0xFF, 0xFF, 0, 0}, kTold[] = {2, 8, 12, 0, 0};
    for (uint32_t n = 0; n < 5u; ++n) {
        if (ask(kAsk, sizeof(kAsk), kTold, sizeof(kTold), 200000u)) {
            h.log("[CONSYS] the ROM answers, try %u\n", n + 1u);
            return true;
        }
        change(h.btif + kWake, 1u, 0u); /* low for more than one tick of its 32 kHz clock */
        h.wait_us(150u);
        change(h.btif + kWake, 0u, 1u);
        h.wait_us(20000u);
        port_open();
    }
    return false;
}

bool Consys::patch_rom(const Code &patch) noexcept {
    if (patch.length <= kPatchHead) return false;
    const uint32_t address = word(patch.data + 24) & ~0xFFu, length = patch.length - kPatchHead, all = length + 12u;
    uint8_t start[21] = {1, 1, 17, 0, 0};
    for (uint32_t n = 0; n < 4u; ++n) start[5u + n] = uint8_t(address >> 8u * n), start[9u + n] = uint8_t(length >> 8u * n);
    start[17] = 0x2Fu, start[18] = 2u, start[19] = 2u;
    static constexpr uint8_t kStarted[] = {2, 1, 1, 0, 0};
    if (!ask(start, sizeof(start), kStarted, sizeof(kStarted), 1000000u)) return false;
    /* The patch itself goes without packets */
    const uint8_t head[12] = {uint8_t(all), uint8_t(all >> 8), uint8_t(all >> 16), uint8_t(all >> 24)};
    waited = 0u;
    if (!port_write(head, sizeof(head)) || !port_write(patch.data + kPatchHead, length)) return false;
    h.log("[CONSYS] the patch went out: %u bytes, %u us of waiting\n", length, waited); /* about 1 byte in a microsecond, or some are lost */
    static constexpr uint8_t kRestart[] = {1, 7, 1, 0, 4}, kRestarted[] = {2, 7, 1, 0, 0};
    if (!ask(kRestart, sizeof(kRestart), kRestarted, sizeof(kRestarted), 1000000u)) return false;
    h.log("[CONSYS] the ROM is patched: %u bytes at %x\n", length, address);
    return true;
}

bool Consys::set_up() noexcept {
    static constexpr uint8_t kGetPort[] = {1, 4, 1, 0, 4}, kPort[] = {2, 4, 6, 0, 0, 4};
    static constexpr uint8_t kSetPort[] = {1, 4, 5, 0, 3, 0xDB, 0x0E, 0x68, 1}, kPortSet[] = {2, 4, 2, 0, 0, 3};
    if (!ask(kGetPort, sizeof(kGetPort), kPort, sizeof(kPort), 1000000u) || !ask(kSetPort, sizeof(kSetPort), kPortSet, sizeof(kPortSet), 1000000u)) return false;
    h.wait_us(15000u);
    checked = true, sent = 0u, seen = 7u;
    static constexpr uint8_t kSoc[] = {1, 2, 5, 0, 0x11, 0x73, 0x68, 0, 0}, kRadio[] = {1, 2, 1, 0, 0x12}, kAntenna[] = {1, 2, 4, 0, 0x10, 3, 0xE7, 0x0E};
    static constexpr uint8_t kGood[] = {2, 2, 1, 0, 0}, kIsRadio[] = {2, 2, 5, 0, 0};
    if (!ask(kGetPort, sizeof(kGetPort), kPort, sizeof(kPort), 1000000u) || !ask(kSoc, sizeof(kSoc), kGood, sizeof(kGood), 1000000u) ||
        !ask(kRadio, sizeof(kRadio), kIsRadio, sizeof(kIsRadio), 1000000u)) return false;
    h.log("[CONSYS] radio chip %x\n", word(rx + 9));
    if (!ask(kAntenna, sizeof(kAntenna), kGood, sizeof(kGood), 1000000u)) return false;
    /* It measures its own radio: a second */
    static constexpr uint8_t kCalibrate[] = {1, 0x14, 1, 0, 1}, kCalibrated[] = {2, 0x14};
    if (!ask(kCalibrate, sizeof(kCalibrate), kCalibrated, sizeof(kCalibrated), 5000000u)) return false;
    h.log("[CONSYS] calibrated: %x\n", word(rx + 8));
    static constexpr uint8_t kShare[] = {2, 0x10, 1, 0, 0}, kFm[] = {1, 5, 2, 0, 2, 2}, kFmSet[] = {2, 5, 2, 0, 0, 2};
    for (uint8_t which = 0x1Eu; which <= 0x20u; ++which) { /* how Wi-Fi and Bluetooth share the antenna: MediaTek's defaults */
        const uint8_t share[] = {1, 0x10, 4, 0, which, 0, 0, 0};
        if (!ask(share, sizeof(share), kShare, sizeof(kShare), 1000000u)) return false;
    }
    return ask(kFm, sizeof(kFm), kFmSet, sizeof(kFmSet), 1000000u);
}

bool Consys::start(const Code (&programs)[3], const Code &patch) noexcept {
    const uint32_t status = get(h.spm + kStatus);
    if ((status & kConn) && !power_off()) return false;
    h.log("[CONSYS] off: %x\n", get(h.spm + kStatus));
    if (!power_on()) return false;
    for (uint32_t at = 0; at < kDumpBytes; at += 4u) *reinterpret_cast<volatile uint32_t *>(h.emi + kDumpAt + at) = 0u; /* nothing of an earlier run */
    for (const Code &program : programs)
        if (!load(program)) return false;
    radio_front();
    state("[CONSYS] before the reset ends\n");
    change(h.watchdog + kReset, 0xFF000000u | kResetConn, kResetKey);
    if (!poll(h.chip + kIdle, ~0u, kIdleValue, 300000u)) return false;
    change(h.pins + 0x460u, 0x70000u, 0x10000u);
    h.wait_us(20000u);
    port_open();
    checked = false;
    state("[CONSYS] before the first question\n");
    return hello() && patch_rom(patch) && set_up();
}

} // namespace astro::connac
