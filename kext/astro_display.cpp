// SPDX-License-Identifier: MIT
/* The panel as macOS's display. macOS sees Malum's IOMobileFramebuffer service (build.py makes the copies), and the EL2
 * stub sends the pictures to the panel (boot/picture.h). This is what lies between: two pictures in RAM that macOS does
 * not manage, one on the panel and one to draw into, so that a GPU can draw into them, too.
 *
 * macOS has the Astro in landscape, as the keyboard wants it: its top is the panel's right edge. */
#include "astro_display.hpp"
#include "astro_addresses.h" /* made by build.py */
#include "../boot/picture.h"
#include "half_colour.hpp"
#include "platform_helpers.hpp"
#include "rk3588_iomfb.hpp"

namespace malum::rk3588_hdmi {
void show_console() noexcept;
namespace {

constexpr uint32_t kWidth = kMode.width, kHeight = kMode.height; /* as macOS sees it */
constexpr uint32_t kPanelBytes = kWidth * kHeight * 4u, kTile = 16u;
constexpr uint32_t kCached = 0x2u; /* VM_WIMG_COPYBACK */
static_assert(kPanelBytes <= PICTURE_BYTES && PICTURES == 2u);

IOLock *g_lock = nullptr;
uint32_t *g_pictures = nullptr;
uint32_t g_front = 0u; /* the last one that was shown */
bool g_timed = false;

uint32_t screen(uint64_t what) noexcept {
    register uint64_t x0 __asm__("x0") = what;
    __asm__ volatile("dsb sy\n\thvc %1" : "+r"(x0) : "i"(SCREEN_CALL) : "memory");
    return static_cast<uint32_t>(x0);
}

uint32_t *picture(uint32_t n) noexcept {
    return g_pictures + n * (PICTURE_BYTES / 4u);
}

/* The other picture is free as soon as the panel is on the last one. With the lock. */
bool wait_for_panel() noexcept {
    for (uint32_t ms = 0u; screen(SCREEN_ASK) & PICTURE_WAITS; ++ms) {
        if (ms >= 500u) return false;
        kpi_IOSleep(1u);
    }
    return true;
}

/* Turned by 90 degrees. In tiles, because a line of the one is a column of the other. The stride is in words, and HALF has two for
 * each pixel (half_colour.hpp). */
template <bool HALF>
void turn(uint32_t *to, const uint32_t *from, uint32_t stride) noexcept {
    for (uint32_t top = 0u; top < kHeight; top += kTile) {
        const uint32_t bottom = top + kTile < kHeight ? top + kTile : kHeight;
        for (uint32_t left = 0u; left < kWidth; left += kTile) {
            const uint32_t right = left + kTile < kWidth ? left + kTile : kWidth;
            for (uint32_t x = left; x < right; ++x) {
                uint32_t *out = to + x * kHeight + kHeight - bottom;
                const uint32_t *in = from + (bottom - 1u) * stride + (HALF ? 2u * x : x);
                for (uint32_t y = top; y < bottom; ++y, in -= stride)
                    *out++ = HALF ? astro::half_pixel(in[0], in[1]) : in[0];
            }
        }
    }
}

} // namespace

IOReturn present(const Frame &frame, uint64_t &ticks) noexcept {
    ticks = 0u;
    if (!frame.desktop.updated) return kIOReturnSuccess;
    platform::ScopedIoLock guard(g_lock);
    if (!wait_for_panel()) return kIOReturnBusy;
    const uint32_t back = 1u - g_front;
    uint32_t *to = picture(back);
    const uint64_t start = now_usec();
    const auto &in = frame.desktop;
    if (in.pixels)
        (in.half ? turn<true> : turn<false>)(to, in.pixels + uint64_t(in.from.y) * in.stride + in.from.x * (in.half ? 2 : 1), in.stride);
    else
        for (uint32_t i = 0u; i < kPanelBytes / 4u; ++i)
            to[i] = frame.background;
    cpu_cache_clean(to, kPanelBytes); /* the panel's DMA reads RAM */
    if (!g_timed) {
        g_timed = true;
        klog("[ASTRO-DISPLAY] the first picture took %llu us to copy\n", now_usec() - start);
    }
    (void)screen(PICTURES_PA + uint64_t(back) * PICTURE_BYTES);
    g_front = back;
    ticks = kpi_mach_absolute_time();
    return kIOReturnSuccess;
}

/* For a GPU that draws into the back picture itself. There is none yet. */
IOReturn offer(uint32_t, uint64_t &, uint64_t &) noexcept {
    return kIOReturnUnsupported;
}

void power_picture(bool on) noexcept {
    platform::ScopedIoLock guard(g_lock);
    (void)screen(on ? SCREEN_WAKE : SCREEN_SLEEP);
}

void show_console() noexcept {
    platform::ScopedIoLock guard(g_lock);
    (void)screen(SCREEN_CONSOLE);
}

} // namespace malum::rk3588_hdmi

namespace astro {
using namespace malum;

bool start_display() noexcept {
    const auto off = [](const char *why) noexcept {
        klog("[ASTRO-DISPLAY] no display: %s\n", why);
        return false;
    };
    namespace display = malum::rk3588_hdmi;
    if (display::screen(SCREEN_ASK) & PICTURE_NONE) return off("the EL2 stub has no panel");
    constexpr uint32_t kBytes = PICTURES * PICTURE_BYTES;
    display::g_pictures =
        reinterpret_cast<uint32_t *>(kpi_io_map(PICTURES_PA, kBytes, display::kCached, kVmProtReadWrite, 0u));
    if (!display::g_pictures) return off("cannot map the pictures");
    if (const uint32_t attribute = memory_attribute(display::g_pictures); attribute != 0xffu)
        klog("[ASTRO-DISPLAY] the pictures are not cached: %x\n", attribute);
    cpu_cache_clean_inv(display::g_pictures, kBytes);
    display::g_lock = kpi_IOLockAlloc();
    if (!display::g_lock) return off("no lock");
    if (!display::register_iomfb(kpi_IOService_getResourceService())) return off("cannot register it");
    klog("[ASTRO-DISPLAY] the panel is a display of %u x %u\n", display::kWidth, display::kHeight);
    return true;
}

} // namespace astro
