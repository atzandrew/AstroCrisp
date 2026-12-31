// SPDX-License-Identifier: MIT
/* What a GT9897 touchscreen says, and how it is told to macOS as a touch screen or as a mouse. No macOS in here (touch_test.cpp) */
#pragma once
#include <stdint.h>

namespace astro {

constexpr uint32_t kPanelWidth = 1080u, kPanelHeight = 2340u, kFingers = 10u;
constexpr uint32_t kStill = 32u; /* 2 mm in the panel's pixels */

inline uint32_t u16(const uint8_t *p) noexcept {
    return p[0] | uint32_t(p[1]) << 8;
}

/* The last two bytes are the sum of the others */
inline bool sum_is_right(const uint8_t *data, uint32_t bytes) noexcept {
    uint32_t sum = 0u;
    for (uint32_t i = 0u; i < bytes - 2u; ++i)
        sum += data[i];
    return (sum & 0xffffu) == u16(data + bytes - 2u);
}

constexpr uint32_t scale(uint32_t at, uint32_t size) noexcept {
    return (at < size ? at : size - 1u) * 32767u / (size - 1u);
}
static_assert(scale(0u, kPanelWidth) == 0u && scale(kPanelWidth, kPanelWidth) == 32767u && scale(kPanelHeight - 1u, kPanelHeight) == 32767u);

constexpr bool far(uint32_t ax, uint32_t ay, uint32_t bx, uint32_t by) noexcept {
    const uint32_t dx = ax > bx ? ax - bx : bx - ax, dy = ay > by ? ay - by : by - ay;
    return dx * dx + dy * dy > kStill * kStill;
}
static_assert(!far(100u, 100u, 120u, 80u) && far(100u, 100u, 100u, 60u) && far(0u, 0u, 33u, 0u));

/* What the chip feels: up to ten fingers, each with a number that it keeps while it is down */
struct Finger {
    uint32_t x, y; /* on the picture as macOS has it, 2340 x 1080 */
    bool down;
    bool finger; /* the chip has called it one, not a pen; stays when it is lifted, as its place does */
};
struct Fingers {
    Finger at[kFingers];
    uint32_t down;
};

/* Chip has read(offset in what it feels, data, bytes) and seen(), which are false if it does not answer */
enum class Look { nothing, fingers, unclear, no_answer };

/* Header: what happened, how many fingers, and the sum of those; then the fingers and their sum. Asked only when the chip pulls its line */
template <class Chip> Look look(Chip &&chip, Fingers &fingers) noexcept {
    uint8_t head[8], all[kFingers * 8u + 2u];
    if (!chip.read(0u, head, sizeof(head))) return Look::no_answer;
    if (!head[0]) return Look::nothing;
    if (!sum_is_right(head, sizeof(head))) return Look::unclear;
    const uint32_t count = head[2] & 0xfu;
    const bool touch = head[0] & 0x80u;
    if (touch && count) {
        if (count > kFingers) return Look::unclear;
        if (!chip.read(8u, all, count * 8u + 2u)) return Look::no_answer;
        if (!sum_is_right(all, count * 8u + 2u)) return Look::unclear;
    }
    if (touch) {
        for (Finger &f : fingers.at)
            f.down = false; /* and where it was stays */
        fingers.down = 0u;
        for (uint32_t i = 0u; i < count; ++i) {
            const uint8_t *const one = all + i * 8u;
            const uint32_t id = one[0] >> 4;
            if (id >= kFingers || (one[0] & 0xfu) == 1u || (one[0] & 0xfu) == 3u) continue; /* a pen: there is none */
            /* the chip has x along the panel's short side, from the right: macOS's y, from the top */
            const uint32_t x = u16(one + 4), y = u16(one + 2);
            fingers.at[id] = {x < kPanelHeight ? x : kPanelHeight - 1u, y < kPanelWidth ? y : kPanelWidth - 1u, true, true};
            ++fingers.down;
        }
    }
    if (!chip.seen()) return Look::no_answer; /* seen: the chip may say the next thing */
    return touch ? Look::fingers : Look::nothing;
}

/* ---- As a mouse (astro_touch=1): only the finger that came first */
class Mouse {
    uint32_t finger_ = kFingers, x_ = 0u, y_ = 0u, first_x_ = 0u, first_y_ = 0u;
    bool moves_ = false;

  public:
    /* say(button, x, y): the pointer there */
    template <class Say> void look(const Fingers &now, Say &&say) noexcept {
        if (finger_ < kFingers) {
            const Finger &f = now.at[finger_];
            if (!f.down) {
                say(false, x_, y_);
                finger_ = now.down ? kFingers + 1u : kFingers; /* the others do not count */
            } else if (moves_ = moves_ || far(f.x, f.y, first_x_, first_y_); moves_) {
                say(true, x_ = scale(f.x, kPanelHeight), y_ = scale(f.y, kPanelWidth));
            }
        } else if (!now.down) {
            finger_ = kFingers;
        } else if (finger_ == kFingers) {
            for (finger_ = 0u; !now.at[finger_].down;)
                ++finger_;
            first_x_ = now.at[finger_].x, first_y_ = now.at[finger_].y, moves_ = false;
            x_ = scale(first_x_, kPanelHeight), y_ = scale(first_y_, kPanelWidth);
            say(false, x_, y_); /* the pointer goes there first */
            say(true, x_, y_);
        }
    }
};

/* ---- As what it is (astro_touch=2): a touch screen of the standard's digitizer page. Taps and gestures are macOS's business */
/* Without the third bit (Confidence) macOS takes each contact for a hand laid down, and the Dock does not listen to those.
   The chip tells fingers from pens; it has no known sign for a palm */
/* The size is that of 6.39 inches with square pixels. Linux says 129 x 64 mm, which does not fit 2340 x 1080 */
#define FINGER \
    0x05, 0x0d, 0x09, 0x22, 0xa1, 0x02,                                                     /* a finger */ \
    0x09, 0x42, 0x09, 0x32, 0x09, 0x47, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x03, 0x81, 0x02, /* it touches, it is there, it is a finger */ \
    0x95, 0x05, 0x81, 0x03,                                                                 /* 5 bits of nothing */ \
    0x09, 0x51, 0x25, 0x09, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02,                             /* its number */ \
    0x05, 0x01, 0x55, 0x0e, 0x65, 0x11, 0x75, 0x10,                                         /* x and y, 0.1 mm */ \
    0x09, 0x30, 0x26, 0x23, 0x09, 0x35, 0x00, 0x46, 0xc2, 0x05, 0x81, 0x02,                 /* 0 to 2339, 147.4 mm */ \
    0x09, 0x31, 0x26, 0x37, 0x04, 0x46, 0xa8, 0x02, 0x81, 0x02, 0x45, 0x00, 0x65, 0x00, 0x55, 0x00, 0xc0 /* 0 to 1079, 68.0 mm */
constexpr uint8_t kScreenDescriptor[] = {0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01, FINGER, FINGER, FINGER, FINGER, FINGER, FINGER, FINGER, FINGER, FINGER, FINGER,
                                         0x05, 0x0d, 0x09, 0x54, 0x15, 0x00, 0x25, 0x0a, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02, 0xc0}; /* how many count */
#undef FINGER
constexpr uint32_t kFingerBytes = 6u, kScreenBytes = kFingers * kFingerBytes + 1u;

/* Each finger has the place of its number, so that lifting it is said there, too */
inline void write(const Fingers &now, uint8_t (&report)[kScreenBytes]) noexcept {
    for (uint32_t i = 0u; i < kFingers; ++i) {
        const Finger &f = now.at[i];
        uint8_t *const to = report + i * kFingerBytes;
        to[0] = uint8_t((f.down ? 3u : 0u) | (f.finger ? 4u : 0u)), to[1] = uint8_t(i);
        to[2] = uint8_t(f.x), to[3] = uint8_t(f.x >> 8), to[4] = uint8_t(f.y), to[5] = uint8_t(f.y >> 8);
    }
    report[kScreenBytes - 1u] = kFingers;
}

} // namespace astro
