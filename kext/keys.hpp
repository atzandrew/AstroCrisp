// SPDX-License-Identifier: MIT
/* From the keys of the Astro's matrix (boot/keyboard.h) to what a USB keyboard would say. No macOS in here (keys_test.cpp).
 *
 * macOS thinks it is a US keyboard and picks the characters. Where Planet has printed something else on a key, the report has the key
 * and the modifiers that a US keyboard needs for it. macOS lives on Command, which Planet's keyboard does not have: Alt is Command here,
 * and Fn+Alt is Option. Fn+B and Fn+N are the panel's brightness and Fn+G its greys, which the EL2 stub sees to: macOS does not hear of them. */
#pragma once
#include <stdint.h>

namespace astro {

struct Keys {
    static constexpr uint32_t kRows = 8u, kColumns = 7u, kReportBytes = 8u, kMost = 6u;
    enum : uint8_t { kCtrl = 1u, kShift = 2u, kOption = 4u, kCommand = 8u }; /* as in the report's first byte */
    enum : char { kAlt = 1, kFn, kShiftKey, kCtrlKey, kLeft, kDown, kUp, kRight };

    /* The report, or false if it is the same as the last one. `down` has a byte for each column and a bit for each row. */
    bool look(uint64_t down, uint8_t *report) noexcept {
        const uint64_t went_down = down & ~down_;
        down_ = down;
        const bool fn = held(kFn), shift = held(kShiftKey);
        if (!held(kAlt)) alt_ = 0u;
        else if (!alt_) alt_ = fn ? kOption : kCommand; /* what it was when it went down, so that Fn can be let go */
        for (uint32_t at = 0u; at < 8u * kColumns; ++at) {
            const char c = label(at);
            if (!(went_down >> at & 1u) || !c || c == kAlt || c == kFn || c == kShiftKey || c == kCtrlKey) continue;
            if (fn && !alt_ && (c == 'b' || c == 'n' || c == 'g')) continue;
            const Press p = press(c, fn, shift);
            for (uint32_t i = 0u; i < kMost; ++i) {
                if (used_[i].usage) continue;
                used_[i] = {uint8_t(at), p.usage};
                latest_ = uint8_t(i), press_ = p;
                break;
            }
        }
        for (auto &u : used_)
            if (u.usage && !(down >> u.at & 1u)) u = {};
        uint8_t modifiers = uint8_t(alt_ | (shift ? +kShift : 0) | (held(kCtrlKey) ? +kCtrl : 0));
        if (used_[latest_].usage) modifiers = uint8_t((modifiers & ~press_.without) | press_.with);
        uint8_t now[kReportBytes] = {modifiers, 0u};
        for (uint32_t i = 0u; i < kMost; ++i)
            now[2u + i] = used_[i].usage;
        bool same = true;
        for (uint32_t i = 0u; i < kReportBytes; ++i) {
            same = same && now[i] == last_[i];
            report[i] = last_[i] = now[i];
        }
        return !same;
    }

  private:
    struct Press {
        uint8_t usage, with, without; /* modifiers that it needs and that it must not have */
    };
    struct Used {
        uint8_t at, usage;
    };
    uint64_t down_{};
    uint8_t alt_{}, latest_{}, last_[kReportBytes]{};
    Press press_{};
    Used used_[kMost]{};

    static constexpr char label(uint32_t at) noexcept {
        constexpr char keys[kRows][kColumns + 1u] = {
            "1234567", "uwyteqr", "sd\tfgah", "zcnxvb\3", {',', kAlt, 'm', kFn, ' ', '.', kCtrlKey},
            {'\\', kLeft, kDown, kShiftKey, kUp, kRight, 'l'}, {'8', '9', 0x7f, 'p', 'o', '\r', '0'}, {'j', 'k', 'i'},
        };
        return keys[at % 8u][at / 8u];
    }
    bool held(char c) const noexcept {
        for (uint32_t at = 0u; at < 8u * kColumns; ++at)
            if (down_ >> at & 1u && label(at) == c) return true;
        return false;
    }
    static constexpr uint32_t find(const char *in, char c) noexcept {
        for (uint32_t i = 0u; in[i]; ++i)
            if (in[i] == c) return i;
        return ~0u;
    }
    /* The key of a US keyboard for a character */
    static constexpr Press us(char c) noexcept {
        constexpr char plain[] = "abcdefghijklmnopqrstuvwxyz1234567890\r\033\177\t -=[]\\\1;'`,./";
        constexpr char shifted[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()\2\2\2\2\2_+{}|\2:\"~<>?";
        if (const uint32_t i = find(plain, c); i != ~0u) return {uint8_t(4u + i), 0u, kShift};
        const uint32_t i = find(shifted, c);
        return {uint8_t(4u + i), kShift, 0u};
    }
    static constexpr Press press(char c, bool fn, bool shift) noexcept {
        constexpr uint8_t arrows[] = {0x50, 0x51, 0x52, 0x4f}, far[] = {0x4a, 0x4e, 0x4b, 0x4d}; /* Home, Page Down, Page Up, End */
        if (c >= kLeft && c <= kRight) return {(fn ? far : arrows)[c - kLeft], 0u, 0u};
        if (fn) {
            if (c == '3') return {0x20u, kOption, kShift}; /* pound: Option+3 */
            if (c == '4') return {0x1fu, kOption | kShift, 0u}; /* euro: Option+Shift+2 */
            constexpr char from[] = "12567890iopjkl\\m\t", to[] = "~`<>[]{}+-=_;\":'\033";
            if (const uint32_t i = find(from, c); i != ~0u) {
                Press p = us(to[i]);
                if (c == '\t') p.without = 0u; /* Escape, with whatever is held */
                return p;
            }
        } else if (shift) {
            if (c == ',') return us('/');
            if (c == '.') return us('?');
            if (c == 0x7f) return {0x4cu, 0u, kShift}; /* Delete forwards */
        }
        Press p = us(c);
        p.without = 0u; /* Shift does with it what macOS thinks */
        return p;
    }
};

} // namespace astro
