// SPDX-License-Identifier: MIT
/* The pictures of macOS's desktop, on their way to the panel. macOS hands them over through its IOMobileFramebuffer service (astro_framebuffer.cpp), they are
 * drawn into one of the panel's pictures in RAM, and the panel's driver shows that (astro_panel.cpp).
 *
 * macOS has the Astro in landscape, as the keyboard wants it: its top is the panel's right edge. */
#include "astro_display.hpp"
#include "astro_framebuffer.hpp"
#include "astro_panel.hpp"
#include "astro_trace.hpp"
#include "../boot/picture.h"
#include "half_colour.hpp"
#include "platform_helpers.hpp"

namespace astro::display {
using namespace malum;
namespace {

constexpr uint32_t kPanelBytes = PANEL_LONG * PICTURE_PITCH, kTile = 16u;
constexpr IOReturn kIOReturnTimeout = static_cast<IOReturn>(0xe00002d6u);
constexpr uint32_t kCached = 0x2u; /* VM_WIMG_COPYBACK */
static_assert(kPanelBytes <= PICTURE_BYTES);

IOLock *g_lock = nullptr;
uint32_t *g_pictures = nullptr;
bool g_timed = false;
uint32_t g_fail = 0u; /* astro_fail=N: every Nth picture counts as failed, to test what happens then */

uint32_t *picture(uint32_t n) noexcept {
    return g_pictures + n * (PICTURE_BYTES / 4u);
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
 * WindowServer swaps to a surface. If the Metal plug-in in it waits for swaps, it gets the surface first and draws it into a free picture
 * (gpu/metal/present.c). The swap ends when that has begun, so that WindowServer can go on, and the next swap waits until it is done and there is
 * a picture for it. If the plug-in does not take the surface, or if the drawing fails, the CPU copies: keep() in astro_framebuffer.cpp holds the last surface for
 * that. The states are Malum's (rk3588_scanout.hpp), and so is the order of things (rk3588_display.cpp). */
namespace {

constexpr uint64_t kOfferNs = 250000000u; /* for the plug-in to begin. It may have to wait for a core */
constinit Desktop g_desktop{};
uint32_t g_waiters = 0u, g_by_gpu = 0u, g_by_cpu = 0u;
uint64_t g_presenter_until = 0u, g_count_from = 0u; /* the plug-in has asked for swaps lately */
int g_plane = -1;                                   /* the picture that is being drawn, */
panel::Swap g_offered{}, g_drawing{};               /* and the swaps that asked for the next one and for this one */

uint64_t in_ticks(uint64_t ns) noexcept {
    uint64_t ticks = 0u;
    kpi_nanoseconds_to_absolutetime(ns, &ticks);
    return ticks;
}

/* What became of the offer, for the swap that waits in offer(). With the lock */
void reply(Offer::State state) noexcept {
    if (g_desktop.reply(state)) kpi_IOLockWakeup(g_lock, &g_desktop.asked, false);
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

/* Waits until no picture is being drawn. False if that takes too long: then it is not shown any more. With the lock */
bool drawn() noexcept {
    const uint64_t deadline = kpi_mach_absolute_time() + 10u * in_ticks(kOfferNs);
    while (g_desktop.held) {
        if (g_desktop.taken == UINT64_MAX) return false; /* abandoned */
        if (kpi_mach_absolute_time() >= deadline) {
            g_desktop.abandon();
            return false;
        }
        (void)kpi_IOLockSleepDeadline(g_lock, &g_desktop.held, deadline, kThreadUnint);
    }
    return true;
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
    const int plane = panel::reserve(); /* offer() has waited for it */
    if (plane < 0) return kIOReturnTimeout;
    const uint64_t ticket = g_desktop.reserve(swap);
    if (!ticket) {
        panel::cancel(plane);
        return kIOReturnAborted;
    }
    trace::mark(trace::kDraw, trace::kBegin, swap);
    g_plane = plane;
    g_drawing = g_offered;
    if (g_desktop.answers(ticket)) reply(Offer::State::shown); /* WindowServer goes on while the GPU draws */
    back = {ticket, PICTURES_PA + uint64_t(plane) * PICTURE_BYTES, PICTURE_BYTES, uint32_t(plane), PANEL_SHORT, PANEL_LONG, PICTURE_PITCH};
    return kIOReturnSuccess;
}

IOReturn release_back(uint64_t ticket, bool show) noexcept {
    bool lost = false;
    uint64_t turn = 0u;
    IOReturn rc = kIOReturnSuccess;
    {
        platform::ScopedIoLock guard(g_lock);
        if (!ticket || ticket != g_desktop.held) return kIOReturnBadArgument;
        trace::mark(trace::kDraw, trace::kEnd, show);
        if (static uint32_t n; g_fail && ++n % g_fail == 0u) show = false;
        const bool current = g_desktop.current(ticket);
        if (show && !current) rc = kIOReturnAborted;
        if (show && !rc) {
            panel::queue(g_plane, g_drawing);
            count(g_by_gpu);
        } else
            panel::cancel(g_plane);
        g_plane = -1;
        turn = g_desktop.swap;
        lost = !show && current && turn == g_desktop.taken; /* its swap has returned, and there is no newer one */
        g_desktop.held = 0u;
        kpi_IOLockWakeup(g_lock, &g_desktop.held, false);
    }
    if (lost) copy_kept(turn);
    return rc;
}

/* Called for each swap. kIOReturnUnsupported: the caller copies it, with `turn` */
IOReturn offer(uint32_t surface, uint64_t &turn, const panel::Swap &swap) noexcept {
    const uint64_t patience = in_ticks(kOfferNs);
    Offer mine{};
    platform::ScopedIoLock guard(g_lock);
    if (kpi_mach_absolute_time() >= g_presenter_until) return kIOReturnUnsupported;
    trace::mark(trace::kSwap, trace::kBegin, surface);
    if (!drawn() || !panel::wait_for_room()) return kIOReturnUnsupported;
    reply(Offer::State::gone);
    g_offered = swap;
    turn = g_desktop.begin_offer(surface, mine);
    if (g_waiters) kpi_IOLockWakeup(g_lock, &g_desktop, false);
    const uint64_t deadline = kpi_mach_absolute_time() + patience;
    while (mine.state == Offer::State::open) {
        if (kpi_mach_absolute_time() >= deadline) reply(Offer::State::declined);
        else (void)kpi_IOLockSleepDeadline(g_lock, &g_desktop.asked, deadline, kThreadUnint);
    }
    trace::mark(trace::kSwap, trace::kEnd, uint32_t(mine.state));
    return mine.state == Offer::State::shown ? kIOReturnSuccess : mine.state == Offer::State::declined ? kIOReturnUnsupported : kIOReturnAborted;
}

/* For the GPU's buffer of a picture (astro_vm.cpp) */
uint8_t *picture_memory(uint64_t n, uint64_t &pa) noexcept {
    if (!g_pictures || n >= PICTURES) return nullptr;
    pa = PICTURES_PA + n * PICTURE_BYTES;
    return reinterpret_cast<uint8_t *>(picture(uint32_t(n)));
}

IOReturn present(const Frame &frame, const panel::Swap &swap) noexcept {
    if (!frame.desktop.updated) return kIOReturnSuccess;
    platform::ScopedIoLock guard(g_lock);
    if (!drawn()) return kIOReturnBusy;
    if (frame.turn && frame.turn != g_desktop.swap) return kIOReturnAborted; /* there is a newer one */
    const int plane = panel::reserve();
    if (plane < 0) return kIOReturnBusy;
    uint32_t *to = picture(uint32_t(plane));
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
    const uint64_t turn = g_desktop.begin_swap();
    panel::queue(plane, swap);
    g_desktop.end_swap(turn, 0u);
    count(g_by_cpu);
    return kIOReturnSuccess;
}

/* ---- The pointer ----
 * macOS gives it a layer of its own (CursorPlane in astro_framebuffer.cpp), and so does the panel's driver. It is turned like the pictures. A pointer that only
 * moves keeps its image. */
namespace {

panel::Pointer g_pointer{};                 /* the last one */
uint32_t g_pointer_width = 0u, g_pointer_height = 0u; /* of its image */

/* The pixel of the image in line `line` and column `column` of the panel */
uint32_t pointer_pixel(const Layer &in, uint32_t line, uint32_t column, uint32_t width, uint32_t height) noexcept {
    const uint32_t x = uint32_t(in.from.x) + line * uint32_t(in.from.width) / height;
    const uint32_t y = uint32_t(in.from.y) + (width - 1u - column) * uint32_t(in.from.height) / width;
    const uint32_t *const at = in.pixels + uint64_t(y) * in.stride + x * (in.half ? 2u : 1u);
    return in.half ? astro::half_pixel_alpha(at[0], at[1]) : at[0];
}

uint32_t *pointer_image(int n) noexcept {
    return g_pictures + (PICTURES * PICTURE_BYTES + uint32_t(n) * POINTER_BYTES) / 4u;
}

/* True if image N is this already */
bool same_pointer(int n, const Layer &in, uint32_t width, uint32_t height) noexcept {
    if (n < 0 || width != g_pointer_width || height != g_pointer_height) return false;
    const uint32_t *line = pointer_image(n);
    for (uint32_t y = 0u; y < height; ++y, line += POINTER_SIDE)
        for (uint32_t x = 0u; x < width; ++x)
            if (line[x] != pointer_pixel(in, y, x, width, height)) return false;
    return true;
}

} // namespace

void present_pointer(const Layer &in, const Rect &to, uint32_t space_width, uint32_t space_height, const panel::Swap &swap) noexcept {
    platform::ScopedIoLock guard(g_lock);
    panel::Pointer next{};
    if (in.pixels && space_width && space_height && to.width > 0 && to.height > 0) {
        /* On the panel: macOS's x goes down, and its y to the left. The numbers are a program's, and may be any: 64 bits hold them */
        const auto on_long = [&](int64_t v) noexcept { return v * int64_t(PANEL_LONG) / int64_t(space_width); };
        const auto on_short = [&](int64_t v) noexcept { return v * int64_t(PANEL_SHORT) / int64_t(space_height); };
        const int64_t height = on_long(to.width), width = on_short(to.height), top = on_long(to.x), left = int64_t(PANEL_SHORT) - on_short(to.y) - width;
        const int64_t above = top < 0 ? -top : 0, before = left < 0 ? -left : 0;
        const int64_t below = top + height > int64_t(PANEL_LONG) ? top + height - int64_t(PANEL_LONG) : 0, after = left + width > int64_t(PANEL_SHORT) ? left + width - int64_t(PANEL_SHORT) : 0;
        if (width <= 0 || height <= 0 || width > int64_t(POINTER_SIDE) || height > int64_t(POINTER_SIDE)) {
            static bool logged;
            if (!logged) klog("[ASTRO-DISPLAY] a pointer of %d x %d does not fit its layer\n", int32_t(height), int32_t(width));
            logged = true;
        } else if (above + below < height && before + after < width) {
            next.image = g_pointer.image;
            if (!same_pointer(next.image, in, uint32_t(width), uint32_t(height))) {
                next.image = panel::pointer_room();
                uint32_t *const image = pointer_image(next.image);
                for (uint32_t y = 0u; y < uint32_t(height); ++y)
                    for (uint32_t x = 0u; x < uint32_t(width); ++x)
                        image[y * POINTER_SIDE + x] = pointer_pixel(in, y, x, uint32_t(width), uint32_t(height));
                cpu_cache_clean(image, uint32_t(height) * POINTER_SIDE * 4u);
                if (!g_pointer_width) klog("[ASTRO-DISPLAY] the pointer has a layer: %d x %d at %d %d\n", int32_t(height), int32_t(width), int32_t(top), int32_t(left));
                g_pointer_width = uint32_t(width);
                g_pointer_height = uint32_t(height);
            }
            next.skip = (uint32_t(above) * POINTER_SIDE + uint32_t(before)) * 4u;
            next.x = uint32_t(left + before);
            next.y = uint32_t(top + above);
            next.width = uint32_t(width - before - after);
            next.height = uint32_t(height - above - below);
        }
    }
    if (next.image >= 0) g_pointer = next;
    panel::pointer(next, swap);
}

void show_console() noexcept {
    platform::ScopedIoLock guard(g_lock);
    if (g_desktop.held) g_desktop.abandon(); /* a picture that is being drawn must not cover the text */
    panel::give_back();
}

} // namespace astro::display

namespace astro {
using namespace malum;

bool start_display() noexcept {
    const auto off = [](const char *why) noexcept {
        klog("[ASTRO-DISPLAY] no display: %s\n", why);
        return false;
    };
    constexpr uint32_t kBytes = PICTURES_ALL;
    display::g_pictures =
        reinterpret_cast<uint32_t *>(kpi_io_map(PICTURES_PA, kBytes, display::kCached, kVmProtReadWrite, 0u));
    if (!display::g_pictures) return off("cannot map the pictures");
    if (const uint32_t attribute = memory_attribute(display::g_pictures); attribute != 0xffu)
        klog("[ASTRO-DISPLAY] the pictures are not cached: %x\n", attribute);
    cpu_cache_clean_inv(display::g_pictures, kBytes);
    (void)kpi_PE_parse_boot_argn("astro_fail", &display::g_fail, sizeof(display::g_fail));
    display::g_lock = kpi_IOLockAlloc();
    if (!display::g_lock) return off("no lock");
    if (!panel::start()) return off("the panel does not start");
    if (!display::register_iomfb(kpi_IOService_getResourceService())) return off("cannot register it");
    klog("[ASTRO-DISPLAY] the panel is a display of %u x %u\n", display::kWidth, display::kHeight);
    return true;
}

} // namespace astro
