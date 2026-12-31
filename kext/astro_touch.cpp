// SPDX-License-Identifier: MIT
/* The touchscreen: a Goodix GT9897 at 0x5d of i2c0, with GPIO21 as its interrupt. Linux has switched its supply on; the reset is
 * ours. What it says is described in Linux's goodix_berlin_core.c; this is another implementation.
 *
 * For macOS it is a mouse that says where it is (astro_touch=1; a tap is never quite still, so the pointer stays until the finger has clearly
 * moved), or a touch screen with all its fingers (astro_touch=2). */
#include "astro_touch.hpp"
#include "astro_eint.hpp"
#include "astro_framebuffer.hpp"
#include "astro_hid.hpp"
#include "astro_i2c.hpp"
#include "astro_keyboard.hpp"
#include "astro_panel.hpp"
#include "../boot/picture.h"
#include "gt9897.hpp"
#include "irq_kernel.hpp"
#include "keys.hpp"
#include "platform_helpers.hpp"
#include "vma2_kpi.hpp"

using namespace malum;

namespace astro {
namespace {

constexpr uint32_t kChunk = 8u;
constexpr uint32_t kInfo = 0x10068u, kInfoMost = 512u;
constexpr uint32_t kMostFailures = 50u;
constexpr uint32_t kBus = 0u, kLine = 21u, kResetPin = 20u; /* GPIO21 falls when the chip has something to say */
constexpr uint8_t kChip = 0x5du;
int g_kind = 0; /* 1: a mouse, 2: a touch screen */

i2c::Bus *g_bus = nullptr;
uint32_t g_touches = 0u; /* where the chip says what it feels */
Hid g_hid{};
constinit DeviceInterrupt g_line{};

void on_line(void *) {
    g_line.signal();
}

/* The chip's addresses have four bytes, the highest first */
bool transfer(uint32_t address, uint32_t out, uint8_t *data, uint32_t in) noexcept {
    const uint8_t bytes[5] = {uint8_t(address >> 24), uint8_t(address >> 16), uint8_t(address >> 8), uint8_t(address), 0u};
    return i2c::transfer(g_bus, kChip, bytes, 4u + out, data, in) == i2c::Result::good;
}

bool read(uint32_t address, uint8_t *data, uint32_t bytes) noexcept {
    for (uint32_t at = 0u; at < bytes; at += kChunk)
        if (!transfer(address + at, 0u, data + at, bytes - at < kChunk ? bytes - at : kChunk)) return false;
    return true;
}

/* The chip's description of itself: fixed parts, five lists of 16-bit numbers, and then addresses */
uint32_t find_touches() noexcept {
    static uint8_t info[kInfoMost];
    if (!read(kInfo, info, kChunk)) return 0u;
    const uint32_t bytes = u16(info);
    if (bytes < 64u || bytes > kInfoMost || !read(kInfo, info, bytes) || !sum_is_right(info, bytes)) return 0u;
    uint32_t at = 2u + 16u + 10u + 4u;
    for (uint32_t list = 0u; list < 5u && at < bytes; ++list)
        at += 1u + 2u * info[at];
    at += 44u; /* touch_data_addr in struct goodix_berlin_ic_info_misc */
    return at + 4u > bytes ? 0u : u16(info + at) | u16(info + at + 2u) << 16;
}

/* Buttons, x and y from 0 to 32767, a wheel that never turns: what QEMU's tablet says, too, and macOS knows it */
constexpr uint8_t kDescriptor[] = {0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00,                                     /* a mouse with a pointer */
                                   0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02, /* 3 buttons */
                                   0x95, 0x01, 0x75, 0x05, 0x81, 0x03,                                                             /* 5 bits of nothing */
                                   0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x00, 0x26, 0xff, 0x7f, 0x35, 0x00, 0x46, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02,
                                   0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x35, 0x00, 0x45, 0x00, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0xc0, 0xc0};
constexpr uint32_t kReportBytes = 6u;

void say(bool button, uint32_t x, uint32_t y) noexcept {
    const uint8_t report[kReportBytes] = {button, uint8_t(x), uint8_t(x >> 8), uint8_t(y), uint8_t(y >> 8), 0u};
    g_hid.send(report);
}

/* The chip starts from the beginning, as after switching it on; its settings are its own. Nobody has to touch it to see whether it moves its line
 * and whether that arrives */
bool reset_chip() noexcept {
    MmioRegion pins;
    if (!pins.map(0x10005000u, 0x1000u)) return false;
    const auto fires = [](uint32_t us) noexcept {
        const uint32_t before = g_line.ticket();
        eint::arm(kLine);
        return g_line.sleep(before, us);
    };
    (void)fires(2000u); /* what Linux may have left */
    uint32_t before = g_line.ticket();
    eint::arm(kLine);
    eint::raise(kLine);
    const bool raised = g_line.sleep(before, 5000u);
    (void)fires(2000u); /* what that may have left */
    const bool quiet = !fires(2000u), rest = eint::level(kLine);
    before = g_line.ticket(); /* and it is armed */
    pins.wr32(0x108, 1u << kResetPin);
    kpi_IOSleep(2u);
    const bool held = eint::level(kLine), at_once = g_line.ticket() != before;
    pins.wr32(0x104, 1u << kResetPin);
    uint32_t low = 0u;
    for (uint32_t ms = 0u; ms < 120u; ++ms) {
        low += !eint::level(kLine);
        kpi_IOSleep(1u);
    }
    klog("[ASTRO-TOUCH] the line: %s; raised by hand: %s; at rest %s, in reset %s%s, then low in %u of 120 looks: interrupt %s\n", !quiet ? "NOT quiet, so what follows says nothing" : "quiet", raised ? "came" : "did NOT come",
         rest ? "high" : "low", held ? "high" : "low", at_once ? " (fired)" : "", low, g_line.ticket() != before ? "came" : "did NOT come");
    return true;
}

void worker(bool screen) noexcept {
    static constinit Fingers fingers{};
    static constinit Mouse mouse{};
    struct Chip {
        bool read(uint32_t at, uint8_t *data, uint32_t bytes) const noexcept { return astro::read(g_touches + at, data, bytes); }
        bool seen() const noexcept { return transfer(g_touches, 1u, nullptr, 0u); }
    };
    const auto tell = [screen]() noexcept {
        if (!screen)
            return mouse.look(fingers, [](bool button, uint32_t x, uint32_t y) noexcept {
                static bool was = false;
                if (button && !was) kpi_IOSleep(4u); /* the pointer is there first */
                say(was = button, x, y);
            });
        static uint8_t report[kScreenBytes];
        write(fingers, report);
        g_hid.send(report);
    };
    uint32_t failed = 0u, shown = 0u;
    for (;;) {
        /* First the line, then the chip: what happens in between wakes the thread again */
        const uint32_t before = g_line.ticket();
        eint::arm(kLine);
        const Look now = look(Chip{}, fingers);
        if (now == Look::fingers) {
            if (shown < 8u) ++shown, klog("[ASTRO-TOUCH] %u fingers, interrupt %u\n", fingers.down, before);
            tell();
        }
        if (now == Look::fingers || now == Look::nothing) {
            failed = 0u;
            if (now == Look::nothing)
                while (g_line.ticket() == before)
                    (void)g_line.sleep(before, 0xffffffffu);
            continue;
        }
        if (++failed == kMostFailures) {
            klog("[ASTRO-TOUCH] the chip does not answer\n");
            for (Finger &f : fingers.at)
                f.down = false;
            fingers.down = 0u;
            tell();
        }
        kpi_IOSleep(failed < kMostFailures ? 2u : 1000u);
    }
}

/* ---- The keyboard, as long as astro_keyboard.cpp is not switched on ----
 * The EL2 stub reads it, for the console. While the desktop is on the panel, the keys are the desktop's */

Hid g_keyboard{};

/* What every USB keyboard says when it starts: modifiers, a byte of nothing, six keys */
constexpr uint8_t kKeyboardDescriptor[] = {0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
                                           0x95, 0x01, 0x75, 0x08, 0x81, 0x03, 0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00, 0xc0};

/* The keys for the panel's brightness and greys are the stub's, too: what they have set by now */
uint32_t panel_settings() noexcept {
    register uint64_t x0 __asm__("x0") = SCREEN_SETTINGS;
    __asm__ volatile("hvc %1" : "+r"(x0) : "i"(SCREEN_CALL) : "memory");
    return uint32_t(x0);
}

uint64_t keys_down() noexcept {
    register uint64_t x0 __asm__("x0") = 0u;
    __asm__ volatile("hvc %1" : "+r"(x0) : "i"(KEYS_CALL) : "memory");
    return x0;
}

void keyboard(void *) {
    static constinit Keys keys{};
    uint8_t report[Keys::kReportBytes];
    uint16_t media = 0u; /* the stub sees to the brightness */
    uint32_t brightness = panel_settings() & 0xffffu;
    for (;;) {
        kpi_IOSleep(10u);
        if (keys.look(keys_down(), report, media).report) g_keyboard.send(report);
        const uint32_t now = panel_settings();
        if ((now & 0xffffu) != brightness) panel::brightness(brightness = now & 0xffffu); /* macOS sets it, too: only what the keys have changed */
        panel::tone(now >> 16);
    }
}

void begin(void *) {
    if (start_keyboard()) {
    } else if (g_keyboard.publish({"AstroKeyboard", "Astro Slide keyboard", 0x27c6u, 0x9523u, 6u, kKeyboardDescriptor, sizeof(kKeyboardDescriptor), Keys::kReportBytes}) &&
        kpi_IOCreateThread(keyboard, nullptr))
        klog("[ASTRO-KEYS] macOS has the keyboard\n");
    else klog("[ASTRO-KEYS] macOS does not take the keyboard\n");
    const auto off = [](const char *why) noexcept {
        klog("[ASTRO-TOUCH] no touchscreen: %s\n", why);
    };
    if (!(g_bus = i2c::open(kBus))) return off("no bus");
    if (!g_line.enable() || !eint::attach(kLine, eint::Trigger::falling, on_line, nullptr)) return off("no interrupt");
    if (!reset_chip()) return off("cannot reset the chip");
    for (uint32_t i = 0u; i < 5u && !g_touches; ++i)
        g_touches = find_touches();
    if (!g_touches) return off("the chip does not say where its touches are");
    const bool screen = g_kind == 2;
    if (!g_hid.publish(screen ? HidKind{"AstroTouch", "Astro Slide touchscreen", 0x27c6u, 0x9897u, 4u, kScreenDescriptor, sizeof(kScreenDescriptor), kScreenBytes, 0x0du, display::kPanelUuid}
                              : HidKind{"AstroTouch", "Astro Slide touchscreen", 0x27c6u, 0x9897u, 2u, kDescriptor, sizeof(kDescriptor), kReportBytes}))
        return off("macOS does not take it");
    klog("[ASTRO-TOUCH] the touchscreen is a %s, with its interrupt (now %s); touches at %x\n", screen ? "touch screen" : "mouse", eint::level(kLine) ? "high" : "low", g_touches);
    worker(screen);
}

} // namespace

/* Only where the panel is: QEMU has nothing at these addresses */
bool start_touch() noexcept {
    if (!kpi_PE_parse_boot_argn("astro_touch", &g_kind, sizeof(g_kind)) || (g_kind != 1 && g_kind != 2)) return false;
    return kpi_IOCreateThread(begin, nullptr) != nullptr;
}

} // namespace astro
