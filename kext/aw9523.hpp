// SPDX-License-Identifier: MIT
/* The keyboard's matrix of 8 rows and 7 columns on an AW9523B, which is an I2C chip with 16 pins. No macOS in here (keyboard_test.cpp).
 *
 * While nobody types all columns are low, so that any key pulls a row low, and the chip then pulls its interrupt line low. As long as a key is
 * down the matrix has to be read again and again: a second key in the same row changes nothing that the chip could notice. One column is an
 * output and low, and the rows that are low, too, have a key down there.
 *
 * The keys have no diodes, so three keys at the corners of a rectangle look like four. Then the state from before stays until it is clear
 * again. Ctrl and the left Shift are in one column, so Ctrl+Shift with a key in one of their rows is always such a case. There the key next to
 * Shift is taken for the pressed one where that is Z, X, C or V, as Planet's own driver does it, unless its neighbour was down already. */
#pragma once
#include <stdint.h>

namespace astro {

struct Matrix {
    static constexpr uint32_t kColumns = 7u;
    static constexpr uint32_t kShiftRow = 3u, kCtrlRow = 4u, kBothColumn = 6u, kLettersZXCV = 1u << 0 | 1u << 1 | 1u << 3 | 1u << 4;
    enum Register : uint8_t { kRows = 0x00, kColumnsIn = 0x01, kRowsOut = 0x02, kColumnsOut = 0x03, kRowsAreInputs = 0x04, kColumnsAreInputs = 0x05, kRowsQuiet = 0x06, kColumnsQuiet = 0x07, kId = 0x10, kReset = 0x7f };
    static constexpr uint8_t kIdValue = 0x23u;
    enum class Look { good, unclear, no_answer };

    uint64_t down{}; /* a byte for each column, a bit for each row */

    /* Chip has read(register, uint8_t &value) and write(register, value), which are false if it does not answer */
    template <class Chip> static bool set_up(Chip &&chip) noexcept {
        uint8_t id = 0u;
        return chip.read(kId, id) && id == kIdValue && chip.write(kReset, 0u) && chip.write(kRowsAreInputs, 0xffu) && chip.write(kColumnsOut, 0u) &&
               chip.write(kColumnsAreInputs, 0u) && chip.write(kColumnsQuiet, 0xffu) && chip.write(kRowsQuiet, 0xffu);
    }

    template <class Chip> Look look(Chip &&chip) noexcept {
        if (!chip.write(kRowsQuiet, 0xffu)) return Look::no_answer; /* the line stays quiet while the columns change */
        uint8_t now[kColumns];
        for (uint32_t c = 0u; c < kColumns; ++c) {
            uint8_t rows = 0u;
            if (!chip.write(kColumnsAreInputs, uint8_t(0x7fu & ~(1u << c))) || !chip.read(kRows, rows)) return Look::no_answer;
            now[c] = uint8_t(~rows);
        }
        constexpr uint8_t kBoth = 1u << kShiftRow | 1u << kCtrlRow;
        if ((now[kBothColumn] & kBoth) == kBoth)
            for (uint32_t c = 0u; c < kBothColumn; ++c) {
                if (!(kLettersZXCV >> c & 1u) || (now[c] & kBoth) != kBoth) continue;
                const bool neighbour = (down >> 8u * c & kBoth) == 1u << kCtrlRow;
                now[c] = uint8_t(now[c] & ~(1u << (neighbour ? kShiftRow : kCtrlRow)));
            }
        for (uint32_t a = 0u; a < kColumns; ++a)
            for (uint32_t b = a + 1u; b < kColumns; ++b) {
                const uint32_t both = now[a] & now[b];
                if (both & (both - 1u)) return Look::unclear;
            }
        down = 0u;
        for (uint32_t c = 0u; c < kColumns; ++c)
            down |= uint64_t(now[c]) << 8u * c;
        return Look::good;
    }

    /* Lets the chip watch for a key. `quiet` is false if one is down already. Reading both halves of the pins lets go of the interrupt line */
    template <class Chip> static bool watch(Chip &&chip, bool &quiet) noexcept {
        uint8_t columns = 0u, rows = 0u;
        if (!chip.write(kColumnsAreInputs, 0u) || !chip.write(kRowsQuiet, 0u) || !chip.read(kColumnsIn, columns) || !chip.read(kRows, rows)) return false;
        quiet = rows == 0xffu;
        return true;
    }
};

} // namespace astro
