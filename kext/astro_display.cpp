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
#include "rk3588_display.hpp"
#include "rk3588_iomfb.hpp"
#include "rk3588_scanout.hpp"

namespace malum::rk3588_hdmi {
void show_console() noexcept;
namespace {

constexpr uint32_t kWidth = kMode.width, kHeight = kMode.height; /* as macOS sees it */
constexpr uint32_t kPanelBytes = PANEL_LONG * PICTURE_PITCH, kTile = 16u;
constexpr IOReturn kIOReturnTimeout = static_cast<IOReturn>(0xe00002d6u);
constexpr uint32_t kCached = 0x2u; /* VM_WIMG_COPYBACK */
static_assert(kPanelBytes <= PICTURE_BYTES && PICTURES == 2u && kWidth == DESKTOP_W && kHeight == DESKTOP_H);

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

/* Turned by 90 degrees and fitted to the panel, each pixel of the panel from the nearest one of the desktop. In tiles, because a line of the one
 * is a column of the other. The stride is in words, and HALF has two for each pixel (half_colour.hpp). */
template <bool HALF>
void turn(uint32_t *to, const uint32_t *from, uint32_t stride, uint32_t width, uint32_t height) noexcept {
    for (uint32_t top = 0u; top < PANEL_SHORT; top += kTile) {
        const uint32_t bottom = top + kTile < PANEL_SHORT ? top + kTile : PANEL_SHORT;
        for (uint32_t left = 0u; left < PANEL_LONG; left += kTile) {
            const uint32_t right = left + kTile < PANEL_LONG ? left + kTile : PANEL_LONG;
            for (uint32_t x = left; x < right; ++x) {
                uint32_t *out = to + x * (PICTURE_PITCH / 4u) + PANEL_SHORT - bottom;
                const uint32_t *const column = from + x * width / PANEL_LONG * (HALF ? 2u : 1u);
                for (uint32_t y = bottom; y-- > top;) {
                    const uint32_t *const in = column + y * height / PANEL_SHORT * stride;
                    *out++ = HALF ? astro::half_pixel(in[0], in[1]) : in[0];
                }
            }
        }
    }
}

} // namespace

/* ---- Pictures that the GPU draws ----
 * WindowServer swaps to a surface. If the Metal plug-in in it waits for swaps, it gets the surface first: it draws it into the back
 * picture (gpu/metal/present.c), and the swap ends when that is shown. If it does not, or takes too long, the CPU copies. The states
 * are Malum's (rk3588_scanout.hpp), and so is the order of things (rk3588_display.cpp). */
namespace {

constexpr uint64_t kOfferNs = 250000000u; /* for the plug-in to begin. It may have to wait for a core */
constinit Desktop g_desktop{};
uint32_t g_waiters = 0u, g_by_gpu = 0u, g_by_cpu = 0u;
uint64_t g_presenter_until = 0u, g_count_from = 0u; /* the plug-in has asked for swaps lately */

uint64_t in_ticks(uint64_t ns) noexcept {
    uint64_t ticks = 0u;
    kpi_nanoseconds_to_absolutetime(ns, &ticks);
    return ticks;
}

/* What became of the offer, for the swap that waits in offer(). With the lock */
void reply(Offer::State state, uint64_t ticks = 0u) noexcept {
    if (g_desktop.reply(state, ticks)) kpi_IOLockWakeup(g_lock, &g_desktop.asked, false);
}

/* A line for each of the first times, with the lock */
void count(uint32_t &which) noexcept {
    static uint32_t lines;
    ++which;
    const uint64_t now = now_usec();
    if (!g_count_from) g_count_from = now;
    if (now - g_count_from < 10000000u || lines >= 30u) return;
    ++lines;
    klog("[ASTRO-DISPLAY] in %llu ms: %u pictures by the GPU, %u by the CPU\n", (now - g_count_from) / 1000u, g_by_gpu, g_by_cpu);
    g_count_from = now;
    g_by_gpu = g_by_cpu = 0u;
}

} // namespace

IOReturn wait_swap(uint64_t previous, uint32_t timeout_us, uint64_t *out) noexcept {
    if (!g_lock) return kIOReturnOffline;
    const uint64_t deadline = kpi_mach_absolute_time() + in_ticks(uint64_t(timeout_us) * 1000u), until = deadline + in_ticks(kOfferNs);
    platform::ScopedIoLock guard(g_lock);
    if (until > g_presenter_until) g_presenter_until = until;
    if (g_desktop.unclaimed(previous)) reply(Offer::State::declined); /* it asks for the next one without having drawn this one */
    for (;;) {
        if (g_desktop.newer(previous)) {
            out[0] = g_desktop.swap;
            out[1] = g_desktop.surface;
            return kIOReturnSuccess;
        }
        if (kpi_mach_absolute_time() >= deadline) return kIOReturnTimeout;
        ++g_waiters;
        (void)kpi_IOLockSleepDeadline(g_lock, &g_desktop, deadline, kThreadUnint);
        --g_waiters;
    }
}

IOReturn reserve_back(uint64_t swap, BackBuffer &back) noexcept {
    if (!g_lock) return kIOReturnOffline;
    platform::ScopedIoLock guard(g_lock);
    if (g_desktop.busy(swap)) return kIOReturnBusy;
    if (!g_desktop.matches(swap)) return kIOReturnAborted;
    if (!wait_for_panel()) return kIOReturnTimeout;
    const uint64_t ticket = g_desktop.reserve(swap);
    if (!ticket) return kIOReturnAborted;
    const uint32_t plane = 1u - g_front;
    back = {ticket, PICTURES_PA + uint64_t(plane) * PICTURE_BYTES, PICTURE_BYTES, plane, PANEL_SHORT, PANEL_LONG, PICTURE_PITCH};
    return kIOReturnSuccess;
}

IOReturn release_back(uint64_t ticket, bool show) noexcept {
    platform::ScopedIoLock guard(g_lock);
    if (!ticket || ticket != g_desktop.held) return kIOReturnBadArgument;
    IOReturn rc = kIOReturnSuccess;
    if (show && !g_desktop.current(ticket)) rc = kIOReturnAborted;
    if (show && !rc) {
        g_desktop.surface = 0u;
        const uint32_t back = 1u - g_front;
        (void)screen(PICTURES_PA + uint64_t(back) * PICTURE_BYTES);
        g_front = back;
        count(g_by_gpu);
    }
    if (g_desktop.answers(ticket)) reply(show && !rc ? Offer::State::shown : Offer::State::declined, kpi_mach_absolute_time());
    g_desktop.held = 0u;
    return rc;
}

/* Called for each swap. kIOReturnUnsupported: the caller copies it, with `turn` */
IOReturn offer(uint32_t surface, uint64_t &turn, uint64_t &ticks) noexcept {
    const uint64_t patience = in_ticks(kOfferNs);
    Offer mine{};
    platform::ScopedIoLock guard(g_lock);
    if (kpi_mach_absolute_time() >= g_presenter_until || g_desktop.held) return kIOReturnUnsupported;
    reply(Offer::State::gone);
    turn = g_desktop.begin_offer(surface, mine);
    if (g_waiters) kpi_IOLockWakeup(g_lock, &g_desktop, false);
    const uint64_t start = kpi_mach_absolute_time();
    while (mine.state == Offer::State::open) {
        const uint64_t deadline = start + (g_desktop.held ? 10u : 1u) * patience; /* once it draws it may take longer */
        if (kpi_mach_absolute_time() >= deadline) {
            if (g_desktop.held) {
                g_desktop.abandon();
                reply(Offer::State::gone);
                return kIOReturnTimeout;
            }
            reply(Offer::State::declined);
        } else
            (void)kpi_IOLockSleepDeadline(g_lock, &g_desktop.asked, deadline, kThreadUnint);
    }
    ticks = mine.ticks;
    return mine.state == Offer::State::shown ? kIOReturnSuccess : mine.state == Offer::State::declined ? kIOReturnUnsupported : kIOReturnAborted;
}

/* For the GPU's buffer of a picture (astro_vm.cpp) */
uint8_t *picture_memory(uint64_t n, uint64_t &pa) noexcept {
    if (!g_pictures || n >= PICTURES) return nullptr;
    pa = PICTURES_PA + n * PICTURE_BYTES;
    return reinterpret_cast<uint8_t *>(picture(uint32_t(n)));
}

IOReturn present(const Frame &frame, uint64_t &ticks) noexcept {
    ticks = 0u;
    if (!frame.desktop.updated) return kIOReturnSuccess;
    platform::ScopedIoLock guard(g_lock);
    if (g_desktop.held || !wait_for_panel()) return kIOReturnBusy;
    if (frame.turn && frame.turn != g_desktop.swap) return kIOReturnAborted; /* there is a newer one */
    const uint32_t back = 1u - g_front;
    uint32_t *to = picture(back);
    const uint64_t start = now_usec();
    const auto &in = frame.desktop;
    if (in.pixels)
        (in.half ? turn<true> : turn<false>)(to, in.pixels + uint64_t(in.from.y) * in.stride + in.from.x * (in.half ? 2 : 1), in.stride, uint32_t(in.from.width), uint32_t(in.from.height));
    else
        for (uint32_t i = 0u; i < kPanelBytes / 4u; ++i)
            to[i] = frame.background;
    cpu_cache_clean(to, kPanelBytes); /* the panel's DMA reads RAM */
    if (!g_timed) {
        g_timed = true;
        klog("[ASTRO-DISPLAY] the first picture took %llu us to copy\n", now_usec() - start);
    }
    reply(Offer::State::gone);
    const uint64_t swap = g_desktop.begin_swap();
    (void)screen(PICTURES_PA + uint64_t(back) * PICTURE_BYTES);
    g_front = back;
    g_desktop.end_swap(swap, 0u);
    count(g_by_cpu);
    ticks = kpi_mach_absolute_time();
    return kIOReturnSuccess;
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
