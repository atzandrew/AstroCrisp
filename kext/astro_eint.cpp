// SPDX-License-Identifier: MIT
/* The external interrupts at 0x1000b000: a bit for each pin in every register, with a register for setting bits and one for clearing them.
 * Pin and interrupt have the same number. What the registers do is described in Linux's mtk-eint.c; this is another implementation. */
#include "astro_eint.hpp"
#include "irq_kernel.hpp"
#include "platform_helpers.hpp"
#include "vma2_kpi.hpp"

using namespace malum;

namespace astro::eint {
namespace {

constexpr uint32_t kPins = 224u, kMost = 8u;
constexpr uint32_t kStatus = 0x000u, kAck = 0x040u, kMask = 0x0c0u, kUnmask = 0x100u, kLevel = 0x180u, kEdge = 0x1c0u, kHigh = 0x340u, kLow = 0x380u, kNoDebounce = 0x700u, kSoft = 0x240u, kNotSoft = 0x280u;
constexpr uint32_t kPinInput = 0x200u; /* of the pins' own block, 0x10 bytes for 32 pins */

struct Slot {
    uint32_t pin;
    Handler handler; /* set last */
    void *context;
};

enum : uint32_t { untried, starting, ready, absent };
uint32_t g_state = untried;
uintptr_t g_eint = 0u, g_pins = 0u;
IOLock *g_lock = nullptr;
constinit Slot g_slots[kMost]{};

/* The write to the device has to be there before the interrupt ends */
void set(uint32_t what, uint32_t pin) noexcept {
    *reinterpret_cast<volatile uint32_t *>(g_eint + what + pin / 32u * 4u) = 1u << pin % 32u;
    platform::dsb_sy();
}

void fired(OSObject *, void *, IOService *, int) {
    for (const Slot &slot : g_slots) {
        const Handler handler = __atomic_load_n(&slot.handler, __ATOMIC_ACQUIRE);
        if (!handler || !(*reinterpret_cast<volatile uint32_t *>(g_eint + kStatus + slot.pin / 32u * 4u) & 1u << slot.pin % 32u)) continue;
        set(kMask, slot.pin);
        set(kAck, slot.pin);
        handler(slot.context);
    }
}

bool begin() noexcept {
    g_lock = kpi_IOLockAlloc();
    g_eint = kpi_ml_io_map(0x1000b000u, 0x1000u);
    g_pins = kpi_ml_io_map(0x10005000u, 0x1000u);
    if (!g_lock || !g_eint || !g_pins) return false;
    for (uint32_t at = 0u; at < kPins; at += 32u) /* those that Linux had on */
        *reinterpret_cast<volatile uint32_t *>(g_eint + kMask + at / 32u * 4u) = ~0u;
    platform::dsb_sy();
    if (take_interrupt("/arm-io/pio", 0, fired, nullptr)) return true;
    klog("[ASTRO-EINT] macOS does not give the pins an interrupt\n");
    return false;
}

/* Which driver comes first is not known */
bool start() noexcept {
    uint32_t expected = untried;
    if (__atomic_compare_exchange_n(&g_state, &expected, uint32_t(starting), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        __atomic_store_n(&g_state, begin() ? uint32_t(ready) : uint32_t(absent), __ATOMIC_RELEASE);
    while (__atomic_load_n(&g_state, __ATOMIC_ACQUIRE) == starting)
        kpi_IOSleep(1u);
    return __atomic_load_n(&g_state, __ATOMIC_ACQUIRE) == ready;
}

} // namespace

bool attach(uint32_t pin, Trigger trigger, Handler handler, void *context) noexcept {
    if (pin >= kPins || !handler || !start()) return false;
    const platform::ScopedIoLock guard(g_lock);
    Slot *free = nullptr;
    for (Slot &slot : g_slots) {
        if (slot.handler && slot.pin == pin) return false;
        if (!slot.handler && !free) free = &slot;
    }
    if (!free) return false;
    set(kMask, pin);
    if (pin < 32u) { /* only these have it. The drivers wait themselves, which does not depend on what Linux has set */
        *reinterpret_cast<volatile uint32_t *>(g_eint + kNoDebounce + pin / 4u * 4u) = 0xffu << pin % 4u * 8u;
        platform::dsb_sy();
    }
    set(trigger == Trigger::high || trigger == Trigger::rising ? kHigh : kLow, pin);
    set(trigger == Trigger::low || trigger == Trigger::high ? kLevel : kEdge, pin);
    set(kAck, pin);
    free->pin = pin;
    free->context = context;
    __atomic_store_n(&free->handler, handler, __ATOMIC_RELEASE);
    return true;
}

void arm(uint32_t pin) noexcept {
    set(kUnmask, pin);
}

void arm_change(uint32_t pin, bool at) noexcept {
    set(at ? kLow : kHigh, pin);
    set(kAck, pin); /* what the change of polarity itself may have left. A level comes again */
    set(kUnmask, pin);
}

void raise(uint32_t pin) noexcept {
    for (const Slot &slot : g_slots) {
        if (!__atomic_load_n(&slot.handler, __ATOMIC_ACQUIRE) || slot.pin != pin) continue;
        set(kSoft, pin);
        kpi_IODelay(20u);
        set(kNotSoft, pin);
    }
}

bool level(uint32_t pin) noexcept {
    return *reinterpret_cast<volatile uint32_t *>(g_pins + kPinInput + pin / 32u * 0x10u) >> pin % 32u & 1u;
}

} // namespace astro::eint
