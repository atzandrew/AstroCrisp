// SPDX-License-Identifier: MIT
/* The Astro's own panel: an SH8802B AMOLED of 1080 x 2340 on DSI0, in command mode. It has a memory of its own and starts to show a picture as it
 * arrives, which takes 16 ms. Without one it repeats the last, so it has no beat that a driver could follow. This driver gives it one, as
 * for a display that is read out all the time: pictures only start at the ticks of a clock of 60 Hz, and macOS is told at which. What is drawn
 * in time for a tick is seen at that tick.
 *
 * The way of a picture: OVL0 reads it from RAM, GAMMA0 corrects its greys, and MUTEX0 starts them together with DSI0, which says with an interrupt when the
 * panel has all of it. Registers and values are those of the astro-linux618 kernel at work (mtk_disp_ovl.c, mtk_dsi.c); this is another implementation.
 * With macOS's display sleep the panel loses its power, and it starts from nothing afterwards (boot/panel.h). The first start and the clocks of the display
 * path are still Linux's (linux/keep_display.c), and the EL2 stub shows the console until start(). */
#include "astro_panel.hpp"
#include "astro_framebuffer.hpp"
#include "../boot/picture.h"
#include "../boot/tones.h"
#include "astro_trace.hpp"
#include "irq_kernel.hpp"
#include "platform_helpers.hpp"

namespace astro::panel {
using namespace malum;
namespace {

constexpr uint64_t kPeriodNs = 16666667u;
constexpr uint32_t kBusy = 1u << 31, kDone = 2u;

MmioRegion g_ovl, g_gamma, g_mutex, g_dsi, g_pins;

uint32_t panel_get(uint32_t at) noexcept { return g_dsi.rd32(at); }
void panel_put(uint32_t at, uint32_t value) noexcept { g_dsi.wr32(at, value); }
void panel_pin(uint32_t pin, uint32_t high) noexcept { g_pins.wr32(0x100u + pin / 32u * 16u + (high ? 4u : 8u), 1u << pin % 32u); }
#include "../boot/panel.h"

bool g_hardware = false, g_interrupt = false;
uint64_t g_done = 0u; /* interrupts: transfers that have ended */

struct Waiting {
    int picture;
    Swap swap;
};
IOLock *g_lock = nullptr;
/* With the lock */
bool g_used[PICTURES]{};
Waiting g_ready[PICTURES]{};
uint32_t g_waiting = 0u;
int g_front = -1;  /* on the panel, or on its way */
bool g_on = true, g_lit = true, g_switching = false; /* as macOS wants the panel, as it is, and on the way */
bool g_ours = false, g_again = false; /* again: the same picture once more, black or not */
Pointer g_pointer{}; /* as it has to be; on_panel is the image that was sent last */
int g_pointer_on_panel = -1;
Swap g_moved[4]{}; /* the swaps that only moved the pointer, until the next tick */
uint32_t g_moves = 0u;
uint32_t g_brightness = 0u, g_tone = 0u, g_new_brightness = 0u, g_new_tone = 0u, g_dark = 0u;
uint64_t g_tick = 0u, g_started = 0u; /* the last one that was used; when the last transfer began */
struct {
    uint64_t from;
    uint32_t pictures, missed, busy, lines;
} g_count{};

uint64_t ticks_of(uint64_t ns) noexcept {
    uint64_t t = 0u;
    kpi_nanoseconds_to_absolutetime(ns, &t);
    return t;
}

uint64_t stub(uint64_t what) noexcept {
    register uint64_t x0 __asm__("x0") = what;
    __asm__ volatile("dsb sy\n\thvc %1" : "+r"(x0) : "i"(SCREEN_CALL) : "memory");
    return x0;
}

void on_interrupt(OSObject *, void *, IOService *, int) {
    if (!(g_dsi.rd32(0x0c) & kDone)) return;
    g_dsi.wr32(0x0c, ~kDone); /* a 0 clears it */
    __atomic_add_fetch(&g_done, 1u, __ATOMIC_RELEASE);
    (void)kpi_thread_wakeup_prim(&g_done, false, kThreadAwakened);
}

/* ---- The link. With the lock, and only while it is idle ---- */

bool busy() noexcept {
    return g_hardware && g_dsi.rd32(0x0c) & kBusy;
}

void start_link(uint32_t words) noexcept {
    g_dsi.wr32(0x60, (g_dsi.rd32(0x60) & ~0xffu) | words);
    g_dsi.wr32(0x00, 0u);
    g_dsi.wr32(0x00, 1u);
}

bool wait_for_link() noexcept {
    const uint64_t deadline = kpi_mach_absolute_time() + ticks_of(100000000u);
    while (busy()) {
        const uint64_t now = kpi_mach_absolute_time();
        if (now >= deadline) return false;
        (void)kpi_IOLockSleepDeadline(g_lock, &g_done, now + ticks_of(g_interrupt ? 2000000u : 250000u), kThreadUnint);
    }
    return true;
}

void send(int picture) noexcept {
    if (!g_hardware || !g_lit) return;
    const bool black = g_dark;
    g_ovl.wr32(0xf40, uint32_t(PICTURES_PA + uint64_t(picture) * PICTURE_BYTES));
    g_ovl.wr32(0x44, PICTURE_PITCH);
    g_ovl.wr32(0x38, PANEL_LONG << 16 | PANEL_SHORT);
    const bool with_pointer = g_pointer.image >= 0;
    if (with_pointer) { /* layer 1, with straight alpha */
        g_ovl.wr32(0x50, 0x21ffu);
        g_ovl.wr32(0x58, g_pointer.height << 16 | g_pointer.width);
        g_ovl.wr32(0x5c, g_pointer.y << 16 | g_pointer.x);
        g_ovl.wr32(0x64, POINTER_SIDE * 4u);
        g_ovl.wr32(0xe0, 1u);
        g_ovl.wr32(0xe8, g_ovl.rd32(0xc8)); /* how eagerly it reads: as layer 0 */
        g_ovl.wr32(0xf60, uint32_t(PICTURES_PA + PICTURES * uint64_t{PICTURE_BYTES} + uint32_t(g_pointer.image) * POINTER_BYTES + g_pointer.skip));
    }
    g_ovl.wr32(0x2c, black ? 0u : with_pointer ? 3u : 1u); /* without its layers it is black */
    g_mutex.wr32(0x20, 0u);
    g_mutex.wr32(0x20, 1u);
    g_dsi.wr32(0x200, 0x002c3909u); /* DCS write_memory_start, with the picture */
    platform::dsb_sy();
    start_link(1u);
}

void set_brightness(uint32_t level) noexcept {
    g_brightness = level;
    if (!g_hardware || !g_lit) return;
    g_dsi.wr32(0x204, 0x51u | (level & 0x3ffu) << 8); /* DCS 51h, a long packet */
    g_dsi.wr32(0x200, 3u << 16 | 0x3902u);
    start_link(2u);
    (void)wait_for_link();
}

void set_tone(uint32_t tone) noexcept {
    g_tone = tone;
    if (!g_hardware) return;
    if (tone)
        for (uint32_t i = 0u; i < 512u; ++i)
            g_gamma.wr32(0x700u + 4u * i, tone_entry(tone, i));
    g_gamma.wr32(0x20, tone ? (g_gamma.rd32(0x20) & ~5u) | 2u : (g_gamma.rd32(0x20) & ~2u) | 1u);
    g_again = true;
}

void command(uint32_t dcs) noexcept {
    g_dsi.wr32(0x200, dcs << 16 | 0x0500u); /* a short packet without a parameter */
    start_link(1u);
    (void)wait_for_link();
}

void pause(uint32_t ms) noexcept {
    const uint64_t end = kpi_mach_absolute_time() + ticks_of(uint64_t{ms} * 1000000u);
    while (kpi_mach_absolute_time() < end)
        (void)kpi_IOLockSleepDeadline(g_lock, &g_switching, end, kThreadUnint);
}

void run(uint32_t (*step)(panel_steps *)) noexcept {
    panel_steps steps{};
    for (;;) {
        const uint32_t us = step(&steps);
        if (us == PANEL_READY) return;
        (void)wait_for_link();
        if (us) pause((us + 999u) / 1000u);
    }
}

/* The panel's own word on its state (DCS 0Ah): 9c if it is awake and lit. 0 without an answer */
uint32_t power_mode() noexcept {
    g_dsi.wr32(0x200, 0x0a0604u); /* a read: the panel may answer afterwards */
    g_dsi.wr32(0x0c, ~3u);
    start_link(1u);
    const uint64_t deadline = kpi_mach_absolute_time() + ticks_of(20000000u);
    while (!(g_dsi.rd32(0x0c) & 1u))
        if (kpi_mach_absolute_time() >= deadline) return 0u;
    const uint32_t answer = g_dsi.rd32(0x74);
    g_dsi.wr32(0x84, 1u); /* heard */
    (void)wait_for_link();
    return answer >> 8 & 0xffu;
}

void switch_panel() noexcept {
    const bool on = g_on;
    const uint64_t from = now_usec();
    uint32_t state = 0u;
    g_switching = true;
    if (g_hardware && on) {
        run(panel_on);
        g_lit = true;
        set_brightness(g_new_brightness);
        if (g_front >= 0) send(g_front);
        (void)wait_for_link();
        command(0x29u);
        pause(10u);
        state = power_mode();
    } else if (g_hardware) {
        run(panel_off);
    }
    g_lit = on;
    g_again = on;
    g_switching = false;
    kpi_IOLockWakeup(g_lock, &g_switching, false);
    static uint32_t lines;
    if (lines++ < 20u) klog("[ASTRO-PANEL] %s, in %llu ms; its state %x\n", on ? "on" : "off", (now_usec() - from) / 1000u, state);
}

/* ---- The clock ---- */

void count(bool missed, bool was_busy) noexcept {
    const uint64_t now = now_usec();
    ++g_count.pictures;
    g_count.missed += missed;
    g_count.busy += was_busy;
    if (g_count.from && now - g_count.from < 10000000u) return;
    if (g_count.from && g_count.lines < 200u && g_count.pictures > 100u) {
        ++g_count.lines;
        klog("[ASTRO-PANEL] in %llu ms: %u pictures, a tick without one in between %u times, the link still busy at a tick %u times, interrupts %llu\n",
             (now - g_count.from) / 1000u, g_count.pictures, g_count.missed, g_count.busy, __atomic_load_n(&g_done, __ATOMIC_ACQUIRE));
    }
    g_count.from = now;
    g_count.pictures = g_count.missed = g_count.busy = 0u;
}

void clock(void *) {
    (void)make_current_thread_realtime(16667u, 500u);
    const uint64_t period = ticks_of(kPeriodNs);
    kpi_IOLockLock(g_lock);
    for (;;) {
        const bool change = g_new_brightness != g_brightness || g_new_tone != g_tone;
        if (!g_ours || (!g_waiting && !g_again && !change && g_on == g_lit)) {
            (void)kpi_IOLockSleep(g_lock, &g_ready, kThreadUnint);
            continue;
        }
        /* The next tick. The clock goes on in a pause, as macOS counts on, too */
        uint64_t now = kpi_mach_absolute_time(), tick = g_tick ? g_tick + period : now;
        if (tick + period / 16u < now) tick += (now - tick + period - 1u) / period * period; /* a little late still counts */
        if (now < tick) {
            (void)kpi_IOLockSleepDeadline(g_lock, &g_tick, tick, kThreadUnint);
            if (!g_ours) continue;
        }
        const bool was_busy = busy();
        const bool ended = !was_busy || wait_for_link(); /* gives the lock away for a while, as do the next ones */
        if (!g_ours) continue;
        if (!ended) {
            klog("[ASTRO-PANEL] the link does not end a transfer: status %x\n", g_dsi.rd32(0x0c));
            g_ours = false; /* the stub can try the console */
            g_lit = true;
            kpi_IOLockUnlock(g_lock);
            (void)stub(SCREEN_CONSOLE);
            kpi_IOLockLock(g_lock);
            continue;
        }
        if (g_on != g_lit) {
            switch_panel();
            continue;
        }
        if (g_new_tone != g_tone) set_tone(g_new_tone);
        if (g_new_brightness != g_brightness) set_brightness(g_new_brightness);
        if (!g_ours || (!g_waiting && !g_again)) continue;

        Swap swap{};
        int next = g_front;
        if (g_waiting) {
            next = g_ready[0].picture;
            swap = g_ready[0].swap;
            for (uint32_t i = 1u; i < g_waiting; ++i)
                g_ready[i - 1u] = g_ready[i];
            --g_waiting;
        }
        g_again = false;
        if (next < 0) continue;
        const uint64_t last = g_tick;
        send(next);
        g_pointer_on_panel = g_pointer.image;
        Swap moved[4];
        const uint32_t moves = g_moves;
        for (uint32_t i = 0u; i < moves; ++i)
            moved[i] = g_moved[i];
        g_moves = 0u;
        g_started = kpi_mach_absolute_time();
        g_tick = tick;
        if (g_front >= 0 && g_front != next) g_used[g_front] = false; /* its transfer is over */
        g_front = next;
        count(last && tick - last > period + period / 2u && tick - last < 6u * period, was_busy);
        astro::trace::mark(astro::trace::kShown, astro::trace::kAt, tick, g_started, uint64_t(next));
        kpi_IOLockWakeup(g_lock, &g_used, false);
        kpi_IOLockUnlock(g_lock);
        for (uint32_t i = 0u; i < moves; ++i)
            display::note_frame(moved[i].client, moved[i].id, moved[i].requested, tick);
        if (swap.client) display::note_frame(swap.client, swap.id, swap.requested, tick);
        kpi_IOLockLock(g_lock);
    }
}

bool room() noexcept {
    for (bool used : g_used)
        if (!used) return true;
    return false;
}

bool wait_locked() noexcept {
    const uint64_t deadline = kpi_mach_absolute_time() + ticks_of(500000000u);
    while (!room()) {
        if (kpi_mach_absolute_time() >= deadline) return false;
        (void)kpi_IOLockSleepDeadline(g_lock, &g_used, deadline, kThreadUnint);
    }
    return true;
}

/* The panel is the EL2 stub's while the console is on it */
void take() noexcept {
    if (g_ours) return;
    for (uint32_t ms = 0u; ms < 200u; ++ms) {
        const uint64_t answer = stub(SCREEN_TAKE);
        if (!(answer & PICTURE_WAITS)) {
            g_hardware = answer & PICTURE_HARDWARE && g_dsi.valid();
            break;
        }
        kpi_IOSleep(1u);
    }
    const uint32_t now = uint32_t(stub(SCREEN_SETTINGS));
    g_new_brightness = g_brightness = now & 0xffffu;
    g_new_tone = g_tone = now >> 16;
    if (g_hardware) {
        g_dsi.wr32(0x0c, ~kDone);
        g_dsi.wr32(0x08, g_interrupt ? kDone : 0u);
    }
    g_ours = true;
}

} // namespace

bool start() noexcept {
    g_lock = kpi_IOLockAlloc();
    if (!g_lock) return false;
    (void)kpi_PE_parse_boot_argn("astro_dark", &g_dark, sizeof(g_dark)); /* the panel stays black for tests, and its link is as busy as ever */
    if (g_dark) (void)stub(SCREEN_SLEEP);
    if (auto *entry = kpi_IOBSDRegistryEntryForDeviceTree("/arm-io/dsi0")) { /* only where the hardware is */
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(entry));
        if (!g_ovl.map(0x14005000u, 0x1000u) || !g_gamma.map(0x1400c000u, 0x1000u) || !g_mutex.map(0x14001000u, 0x1000u) || !g_dsi.map(0x14010000u, 0x1000u) || !g_pins.map(0x10005000u, 0x1000u)) return false;
        g_interrupt = take_interrupt("/arm-io/dsi0", 0, on_interrupt, nullptr) != nullptr;
        klog("[ASTRO-PANEL] ovl %x, dsi mode %x, status %x; %s interrupt\n", g_ovl.rd32(0x2c), g_dsi.rd32(0x14), g_dsi.rd32(0x0c), g_interrupt ? "with its" : "WITHOUT an");
    }
    return kpi_IOCreateThread(clock, nullptr) != nullptr;
}

bool wait_for_room() noexcept {
    platform::ScopedIoLock guard(g_lock);
    return wait_locked();
}

int reserve() noexcept {
    platform::ScopedIoLock guard(g_lock);
    if (!wait_locked()) return -1;
    for (uint32_t n = 0u; n < PICTURES; ++n)
        if (!g_used[n]) return g_used[n] = true, int(n);
    return -1;
}

void queue(int picture, const Swap &swap) noexcept {
    platform::ScopedIoLock guard(g_lock);
    take();
    g_ready[g_waiting++] = {picture, swap};
    kpi_IOLockWakeup(g_lock, &g_ready, false);
}

void cancel(int picture) noexcept {
    platform::ScopedIoLock guard(g_lock);
    g_used[picture] = false;
    kpi_IOLockWakeup(g_lock, &g_used, false);
}

void pointer(const Pointer &to, const Swap &swap) noexcept {
    platform::ScopedIoLock guard(g_lock);
    g_pointer = to;
    if (!swap.client) return; /* it comes along with the picture of its swap */
    if (g_moves < 4u) g_moved[g_moves++] = swap;
    else g_moved[3] = swap;
    g_again = true;
    kpi_IOLockWakeup(g_lock, &g_ready, false);
}

int pointer_room() noexcept {
    platform::ScopedIoLock guard(g_lock);
    int n = 0;
    while (n == g_pointer.image || n == g_pointer_on_panel)
        ++n;
    return n;
}

void power(bool on) noexcept {
    platform::ScopedIoLock guard(g_lock);
    if (g_on == on) return;
    g_on = on;
    kpi_IOLockWakeup(g_lock, &g_ready, false);
}

void brightness(uint32_t level) noexcept {
    platform::ScopedIoLock guard(g_lock);
    if (!g_ours || level == g_new_brightness) return;
    g_new_brightness = level < kBrightest ? level : kBrightest;
    kpi_IOLockWakeup(g_lock, &g_ready, false);
}

uint32_t brightness() noexcept {
    platform::ScopedIoLock guard(g_lock);
    return g_new_brightness;
}

void tone(uint32_t curve) noexcept {
    platform::ScopedIoLock guard(g_lock);
    if (!g_ours || curve == g_new_tone) return;
    g_new_tone = curve;
    kpi_IOLockWakeup(g_lock, &g_ready, false);
}

void give_back() noexcept {
    platform::ScopedIoLock guard(g_lock);
    while (g_switching)
        (void)kpi_IOLockSleep(g_lock, &g_switching, kThreadUnint);
    if (g_ours) {
        (void)wait_for_link();
        if (g_hardware) g_dsi.wr32(0x08, 0u);
        g_ours = false;
        for (uint32_t i = 0u; i < g_waiting; ++i)
            g_used[g_ready[i].picture] = false;
        g_waiting = 0u;
        g_again = false;
        kpi_IOLockWakeup(g_lock, &g_used, false);
        kpi_IOLockWakeup(g_lock, &g_tick, false);
    }
    (void)stub(SCREEN_CONSOLE); /* it switches the panel on, too */
    g_lit = true;
    if (g_dark) (void)stub(SCREEN_SLEEP);
}

} // namespace astro::panel
