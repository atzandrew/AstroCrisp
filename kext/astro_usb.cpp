// SPDX-License-Identifier: MIT
/* MediaTek's MTU3 USB controller, by interrupt. What it says on the bus is in boot/usb.h, which the EL2 stub uses as well.
 *
 * The interrupt handler only silences the controller and wakes the network's thread. That thread does the work: control transfers, the console
 * and the queues with which the controller itself moves the Ethernet frames. The startup disk hangs on it, so nothing here allocates memory or
 * waits for anything but the controller. */
#include "astro_usb.hpp"
#include "astro_addresses.h" /* made by build.py */
#include "irq_kernel.hpp"
#include "platform_helpers.hpp"
#include "vma2_kpi.hpp"

using namespace malum;

namespace {
uintptr_t g_usb = 0u, g_shared = 0u;

uint64_t counter() noexcept {
    uint64_t now = 0u;
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(now));
    return now;
}
} // namespace

#define USB_NOW() counter()
#define USB_DMA(at) (static_cast<uint32_t>((uintptr_t)(at) - g_shared + ASTRO_NET_PA))
#define USB_READ(at) (*reinterpret_cast<volatile uint32_t *>(g_usb + (at)))
#define USB_WRITE(at, v) (*reinterpret_cast<volatile uint32_t *>(g_usb + (at)) = (v))
#define USB_WRITE8(at, v) (*reinterpret_cast<volatile uint8_t *>(g_usb + (at)) = (v))
#include "../boot/net.h"
#define USB_NET (reinterpret_cast<struct net_area *>(g_shared))
#define USB_NET_AT g_shared
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wdeprecated-volatile"
#include "../boot/usb.h"
#pragma clang diagnostic pop

namespace astro::usb_port {
namespace {

constexpr uint32_t kIdleUs = 10000000u;
constexpr uint32_t kLocked = 0u, kWorker = 1u; /* usb.inside: with the lock of astro_net.cpp, and the worker without it */
uint64_t g_hz = 0u;
constinit DeviceInterrupt g_interrupt{};
uint32_t g_interrupts = 0u;
uint64_t g_taken_us = 0u, g_asked_us = 0u, g_longest_us = 0u, g_answers = 0u; /* g_asked_us: 0, nothing is asked */

/* The EL2 stub sets this interrupt as well, when the console has text. It may come after the stub has taken the port back: then the controller is
 * no longer this driver's */
void fired(OSObject *, void *, IOService *, int) {
    if (ours()) USB_WRITE(LV1IECR, ~0u);
    platform::dsb_sy();
    (void)__atomic_fetch_add(&g_interrupts, 1u, __ATOMIC_RELAXED);
    g_interrupt.signal();
}

void show(const char *what) noexcept {
    const uint32_t q = 0x10u * (NET_EP - 1u);
    const struct net_area *const net = USB_NET;
    klog("[ASTRO-USB] %s: owner %u, %u interrupts, %u passes, frames %u out %u in, link %u, resets %u\n", what, uint32_t(usb.owner), g_interrupts, uint32_t(usb.passes), uint32_t(usb.frames_out),
         uint32_t(usb.frames_in), uint32_t(net->link), uint32_t(usb.resets));
    klog("[ASTRO-USB] disk: %llu answers, the slowest after %llu us; to the computer put %u get %u given %u, from it put %u get %u given %u\n", g_answers, g_longest_us, uint32_t(net->to_host.put),
         uint32_t(net->to_host.get), uint32_t(usb.given_out), uint32_t(net->from_host.put), uint32_t(net->from_host.get), uint32_t(usb.given_in));
    if (ours())
        klog("[ASTRO-USB] level 1 %x of %x, endpoints %x, queues %x, bus %x, queue out %x in %x\n", uint32_t(USB_READ(DEV)), uint32_t(USB_READ(DEV + 4u)), uint32_t(USB_READ(EPISR)), uint32_t(USB_READ(QISR0)),
             uint32_t(USB_READ(COMMON_INTR)), uint32_t(USB_READ(TXQCSR + q)), uint32_t(USB_READ(RXQCSR + q)));
}

uint64_t call(uint64_t what) noexcept {
    register uint64_t x0 __asm__("x0") = what;
    __asm__ volatile("dsb sy\n\thvc %1" : "+r"(x0) : "i"(USB_CALL) : "memory");
    return x0;
}

/* The console starts half a second after somebody has opened it, which no interrupt says */
uint32_t until_console_us() noexcept {
    if (!usb.configured || !usb.open) return kIdleUs;
    const uint64_t wait = g_hz / 2u + 1u, since = counter() - usb.open_since;
    return since > wait ? kIdleUs : static_cast<uint32_t>((wait - since) * 1000000u / g_hz) + 1u;
}

} // namespace

bool wanted() noexcept {
    int enable = 1;
    return !kpi_PE_parse_boot_argn("astro_usb", &enable, sizeof(enable)) || enable != 0;
}

bool prepare(uintptr_t area) noexcept {
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(g_hz));
    g_shared = area;
    if (!g_usb) g_usb = kpi_ml_io_map(0x11200000u, 0x4000u);
    return g_usb && g_interrupt.enable() && take_interrupt("/arm-io/usb-device", 0, fired, nullptr);
}

bool ours() noexcept {
    return g_usb && usb.owner == USB_DRIVER;
}

bool used_by_computer() noexcept {
    return !ours() || usb.configured;
}

bool take() noexcept {
    if (call(USB_TAKE) != 1u || !usb_enter(kLocked)) return false;
    USB_WRITE(COMMON_INTR_ENABLE, BUS_RESET);
    USB_WRITE(EPIECR, ~0u);
    USB_WRITE(EPIESR, 1u | SETUPEND | usb_bit(DATA_EP) | usb_bit(0x80u | DATA_EP) | usb_bit(0x80u | NET_NOTICE_EP));
    USB_WRITE(QIECR0, ~0u);
    USB_WRITE(QIESR0, usb_bit(NET_EP) | usb_bit(0x80u | NET_EP));
    usb_leave(kLocked);
    g_taken_us = now_usec();
    return true;
}

bool pass() noexcept {
    if (!usb_enter(kLocked)) return false;
    const uint32_t setups = usb.setups, typed = usb.in_to, printed = usb.out_from;
    usb.passes = usb.passes + 1u;
    usb_poll(counter(), g_hz);
    const bool more = usb.setups != setups || usb.in_to != typed || usb.out_from != printed;
    usb_leave(kLocked);
    return more;
}

void disk_asked() noexcept {
    uint64_t none = 0u;
    (void)__atomic_compare_exchange_n(&g_asked_us, &none, now_usec(), false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
}

void disk_answered() noexcept {
    const uint64_t asked = __atomic_exchange_n(&g_asked_us, uint64_t(0u), __ATOMIC_RELAXED), now = now_usec();
    ++g_answers;
    if (g_taken_us && asked && now - asked > g_longest_us) g_longest_us = now - asked;
}

void look() noexcept {
    static constexpr uint32_t kAfter[] = {0u, 1u, 5u, 30u, 120u}; /* seconds */
    static uint32_t shown = 0u, complaints = 0u;
    if (!g_taken_us) return;
    const uint64_t now = now_usec(), asked = __atomic_load_n(&g_asked_us, __ATOMIC_RELAXED);
    if (shown < sizeof(kAfter) / sizeof(kAfter[0]) && now - g_taken_us >= kAfter[shown] * 1000000ull) {
        ++shown;
        show("since the port is macOS's");
    }
    static uint64_t last = 0u;
    if (asked && now > asked + 1000000u && asked != last && complaints < 6u) {
        last = asked, ++complaints;
        show("NO ANSWER from the disk's server for a second");
    }
}

void frames() noexcept {
    if (!usb_enter(kLocked)) return;
    usb_net();
    usb_leave(kLocked);
}

uint32_t ticket() noexcept {
    return g_interrupt.ticket();
}

void sleep(uint32_t ticket) noexcept {
    if (!usb_enter(kWorker)) return;
    USB_WRITE(LV1IESR, LV1_USED);
    usb_leave(kWorker);
    (void)g_interrupt.sleep(ticket, until_console_us());
}

} // namespace astro::usb_port
