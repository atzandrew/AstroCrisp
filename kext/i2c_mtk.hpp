// SPDX-License-Identifier: MIT
/* One transfer on an I2C controller of the MT6873, without DMA: the controller has room for 8 bytes in each direction. No macOS in here
 * (i2c_test.cpp). The registers are those that Linux's i2c-mt65xx.c calls "v2"; this is another implementation. */
#pragma once
#include <stdint.h>

namespace astro::i2c {

constexpr uint32_t kFifo = 8u;

enum Register : uint32_t {
    kData = 0x00, kAddress = 0x04, kMask = 0x08, kStatus = 0x0c, kControl = 0x10, kLength = 0x14, kTransactions = 0x18, kTiming = 0x20, kStart = 0x24,
    kExtra = 0x28, kLowTiming = 0x2c, kHighSpeed = 0x30, kIo = 0x34, kFifoClear = 0x38, kDataTiming = 0x3c, kLengthBack = 0x44, kDivider = 0x48, kReset = 0x50,
};
enum : uint16_t { kComplete = 1u, kNoAnswer = 2u | 4u, kArbitrationLost = 8u, kAllStatus = 0x1ffu };

enum class Result { good, no_answer, lost, too_long, bad_request };

/* Registers has get(offset), set(offset, value), get_data() and set_data(byte) */
template <class Registers> void set_up(Registers &r) noexcept {
    r.set(kMask, 0u);
    r.set(kStart, 0u);
    r.set(kReset, 0x21u); /* the controller and its part for several channels */
    r.set(kReset, 0u);
    /* 400 kHz from a clock of 124.8 MHz, open drain: as Linux works it out */
    r.set(kIo, 3u);
    r.set(kDivider, 0u);
    r.set(kHighSpeed, 0u);
    r.set(kTiming, 0x419u);
    r.set(kLowTiming, 0x123u);
    r.set(kExtra, 0x5801u);
    r.set(kDataTiming, 0x100au);
}

/* Sends `out`, and then reads `in` after a repeated start. wait_for_end(done) comes back when done() is true, or false after too long */
template <class Registers, class Wait>
Result transfer(Registers &r, uint8_t device, const uint8_t *out, uint32_t out_bytes, uint8_t *in, uint32_t in_bytes, Wait wait_for_end) noexcept {
    if (device > 0x7fu || !out_bytes || out_bytes > kFifo || in_bytes > kFifo) return Result::bad_request;
    r.set(kControl, uint16_t(0x28u | (in_bytes ? 0x12u : 0u))); /* look for the acknowledge; a repeated start and a change of direction */
    r.set(kAddress, uint16_t(device << 1));
    r.set(kStatus, kAllStatus); /* a 1 clears it */
    r.set(kFifoClear, 1u);
    r.set(kLength, uint16_t(out_bytes));
    r.set(kLengthBack, uint16_t(in_bytes));
    r.set(kTransactions, in_bytes ? 2u : 1u);
    for (uint32_t i = 0u; i < out_bytes; ++i)
        r.set_data(out[i]);
    r.set(kStart, 1u);
    uint16_t status = 0u;
    const bool ended = wait_for_end([&]() noexcept { return ((status = r.get(kStatus)) & (kComplete | kNoAnswer | kArbitrationLost)) != 0u; });
    r.set(kMask, 0u);
    r.set(kStatus, status);
    if (ended && status & kComplete && !(status & (kNoAnswer | kArbitrationLost))) {
        for (uint32_t i = 0u; i < in_bytes; ++i)
            in[i] = r.get_data();
        return Result::good;
    }
    set_up(r); /* whatever it was in the middle of */
    return !ended ? Result::too_long : status & kArbitrationLost ? Result::lost : Result::no_answer;
}

} // namespace astro::i2c
