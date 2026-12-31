// SPDX-License-Identifier: MIT
/* What a picture of macOS's desktop consists of, and who has it at the moment. From Malum's service for the RK3588 (rk3588_scanout.hpp and
 * rk3588_pointer.hpp). */
#pragma once
#include <stdint.h>

namespace astro::display {

struct Rect {
    int32_t x, y, width, height;
};

// A retained and mapped linear IOSurface, valid only while a swap is handed over
struct Layer {
    bool updated = false;
    const uint32_t *pixels = nullptr; // null: nothing but the background
    uint32_t stride = 0;              // in words
    bool half = false;                // two words a pixel, half_colour.hpp
    Rect from{};

    bool valid(unsigned width, unsigned height, uint64_t bytes) const noexcept {
        if (!pixels || reinterpret_cast<uintptr_t>(pixels) % 4 || !width || !height || width > 4096 || height > 2560 ||
            stride < width * (half ? 2u : 1u) || uint64_t(stride) * 4 * height > bytes)
            return false;
        return from.x >= 0 && from.y >= 0 && from.width > 0 && from.height > 0 && int64_t(from.x) + from.width <= width &&
               int64_t(from.y) + from.height <= height;
    }
};

struct Frame {
    Layer desktop;
    uint64_t turn = 0;       // of a desktop that the GPU did not take
    uint32_t background = 0; // BGRA, for a frame without a desktop
};

// The masks at +0x14c and +0x150 of a 26B131 swap. SwapSetLayer uses bits 0 to 3 and sets both bits to turn a layer off.
// SwapSetBackgroundColor sets bit 31 in both and puts 0xffBBGGRR at +0x154. The panel has the two layers that we tell macOS of.
constexpr uint32_t kBackgroundUpdate = 1u << 31;
constexpr bool supported(uint32_t updates, uint32_t disabled) noexcept {
    return !(updates & ~(kBackgroundUpdate | 0xfu)) && !(updates & ~disabled & 0xcu);
}
constexpr uint32_t background_pixel(uint32_t color) noexcept {
    return 0xff000000u | (color & 0xffu) << 16 | (color & 0xff00u) | (color >> 16 & 0xffu);
}

// SwapSetColorMatrix, selector 69 with 0x88 bytes on 26B131: byte 0 set for no matrix, from +8 three
// offsets, the 3x3 matrix and three more offsets in 32.32 fixed point. WindowServer sends one per frame.
constexpr uint32_t kColorMatrixBytes = 0x88;
constexpr bool leaves_colors_alone(const uint64_t (&in)[kColorMatrixBytes / 8]) noexcept {
    if (in[0] & 0xff) return true;
    for (unsigned i = 0; i < 15; ++i)
        if (in[1 + i] != (i == 3 || i == 7 || i == 11 ? 1ULL << 32 : 0)) return false;
    return true;
}

// A frame that the GPU may draw before the CPU has to copy it. Lives on the stack of the one who waits for the answer.
struct Offer {
    enum class State : uint8_t { open, shown, declined, gone } state{};
};

// Display lock. A mode or power transition invalidates a ticket but must
// leave the bank reserved until the GPU has lost access to it.
struct Desktop {
    uint64_t serial{}, held{}, epoch{}, acquired{}, swap{}, taken{};
    uint32_t surface{};
    bool loading{};
    Offer *asked{}; // about `swap`

    void invalidate() noexcept {
        ++epoch;
        end_swap(begin_swap(), 0); // retire a declined offer still preparing its CPU copy
    }
    uint64_t begin_swap() noexcept {
        surface = 0;
        loading = true;
        if (!++swap) ++swap;
        return swap;
    }
    void end_swap(uint64_t sequence, uint32_t id) noexcept {
        if (!loading || sequence != swap) return;
        loading = false;
        surface = id;
    }
    bool newer(uint64_t previous) const noexcept { return surface && previous != swap; }
    bool matches(uint64_t expected) const noexcept { return !expected || (surface && expected == swap); }
    bool busy(uint64_t expected) const noexcept { return loading || held || (!expected && asked); }
    uint64_t reserve(uint64_t expected) noexcept {
        if (busy(expected) || !matches(expected) || serial == UINT64_MAX) return 0;
        if (!expected) end_swap(begin_swap(), 0); // a direct presenter takes the next turn
        acquired = epoch;
        taken = expected;
        return held = ++serial;
    }
    uint64_t begin_offer(uint32_t id, Offer &offer) noexcept {
        end_swap(begin_swap(), id);
        asked = &offer;
        return swap;
    }
    // True if somebody waited for it.
    bool reply(Offer::State state) noexcept {
        if (!asked) return false;
        asked->state = state;
        asked = nullptr;
        surface = 0;
        return true;
    }
    bool unclaimed(uint64_t sequence) const noexcept { return asked && sequence == swap && !held; }
    bool answers(uint64_t ticket) const noexcept { return asked && ticket == held && taken == swap; }
    // The bank stays reserved until its owner returns it, but can't be shown any more.
    void abandon() noexcept { taken = acquired = UINT64_MAX; }
    bool current(uint64_t ticket) const noexcept { return ticket && ticket == held && acquired == epoch; }
};

// SwapBegin issues one ticket at a time per user client. Polling can ask about the
// preceding 16 tickets. A cancelled or failed submission never gets a receipt.
struct Receipts {
    uint32_t issued, accepted;
    uint16_t history;
    bool open;
    uint32_t begin() noexcept {
        if (open) return 0;
        if (!++issued) {
            issued = 1;
            accepted = history = 0;
        }
        history = static_cast<uint16_t>(history << 1);
        open = true;
        return issued;
    }
    bool claim(uint64_t id) noexcept {
        if (!open || id != issued) return false;
        open = false;
        return true;
    }
    void complete() noexcept {
        accepted = issued;
        history |= 1;
    }
    bool ready(uint64_t id, uint64_t flags) const noexcept {
        if (!id || id > issued || flags > UINT32_MAX) return false;
        if (!(flags & 0x80000000u)) return id == accepted;
        return issued - id < 16 && (history & (1u << (issued - id)));
    }
};
} // namespace astro::display
