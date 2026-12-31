// SPDX-License-Identifier: MIT
#include "astro_i2c.hpp"
#include "irq_kernel.hpp"
#include "platform_helpers.hpp"

namespace astro::i2c {
using namespace malum;
namespace {

/* Where a controller is, and the gate of its clock. Those of several channels have the processor's at 0x100 */
struct Place {
    uint32_t number;
    const char *node;
    uint64_t registers, gate;
    uint32_t gate_bit;
};
constexpr Place kPlaces[] = {
    {0u, "/arm-io/i2c0", 0x11f00000u, 0x11f02000u, 0u},
    {5u, "/arm-io/i2c5", 0x11e00000u, 0x11e01000u, 0u},
    {8u, "/arm-io/i2c8", 0x11d01100u, 0x11d03000u, 1u},
};
constexpr uint32_t kBuses = sizeof(kPlaces) / sizeof(kPlaces[0]);

constexpr DeviceInterrupt::Limits kLimits{0u, 2000u, 20000u}; /* 8 bytes there and 8 back take 0.5 ms */

struct Registers {
    MmioRegion io;
    uint16_t get(uint32_t at) const noexcept { return io.rd16(at); }
    void set(uint32_t at, uint16_t value) const noexcept {
        io.wr16(at, value);
        if (at == kReset && value) udelay(10u);
    }
    uint8_t get_data() const noexcept { return *io.raw(); }
    void set_data(uint8_t value) const noexcept { *io.raw() = value; }
};

} // namespace

class Bus {
  public:
    Registers registers;
    IOLock *lock;
    DeviceInterrupt interrupt;
    uint64_t transfers, failed, interrupts;
    bool tried, ready;
};

namespace {

constinit Bus g_buses[kBuses]{};
IOLock *g_opening = nullptr;

void on_interrupt(OSObject *, void *context, IOService *, int) {
    Bus &bus = *static_cast<Bus *>(context);
    bus.registers.set(kMask, 0u); /* the thread reads the status */
    __atomic_add_fetch(&bus.interrupts, 1u, __ATOMIC_RELAXED);
    bus.interrupt.signal();
}

/* An access to a controller without its clocks blocks the core for ever. So from the outside in */
bool clock_on(const Place &place) noexcept {
    MmioRegion top, infra, gate;
    if (!top.map(0x10000000u, 0x1000u) || !infra.map(0x10001000u, 0x1000u)) return false;
    top.wr32(0xb8, 1u << 15); /* i2c_sel: a 1 opens it, and takes effect with the write to 0x08 */
    top.wr32(0x08, 1u << 10);
    infra.wr32(0x84, 1u << 11); /* infra_i2c0, which is for all of them */
    if (top.rd32(0xb0) & 1u << 15 || infra.rd32(0x90) & 1u << 11 || !gate.map(place.gate, 0x1000u)) return false;
    gate.wr32(0xe04, 1u << place.gate_bit);
    return !(gate.rd32(0xe00) & 1u << place.gate_bit);
}

bool start(Bus &bus, const Place &place) noexcept {
    IORegistryEntry *const entry = kpi_IOBSDRegistryEntryForDeviceTree(place.node); /* only where the hardware is */
    if (!entry) return false;
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(entry));
    if (!(bus.lock = kpi_IOLockAlloc()) || !clock_on(place) || !bus.registers.io.map(place.registers, 0x100u)) {
        klog("[ASTRO-I2C] %u: no clock\n", place.number);
        return false;
    }
    set_up(bus.registers);
    bus.registers.set(kStatus, kAllStatus);
    const bool taken = bus.interrupt.enable() && take_interrupt(place.node, 0, on_interrupt, &bus);
    if (!taken) bus.interrupt.disable();
    klog("[ASTRO-I2C] %u: ready, %s interrupt\n", place.number, taken ? "with its" : "WITHOUT an");
    return true;
}

} // namespace

Bus *open(uint32_t number) noexcept {
    if (!__atomic_load_n(&g_opening, __ATOMIC_ACQUIRE)) {
        IOLock *const made = kpi_IOLockAlloc();
        IOLock *none = nullptr;
        if (!made) return nullptr;
        if (!__atomic_compare_exchange_n(&g_opening, &none, made, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) kpi_IOLockFree(made);
    }
    platform::ScopedIoLock guard(g_opening);
    for (uint32_t i = 0u; i < kBuses; ++i) {
        if (kPlaces[i].number != number) continue;
        Bus &bus = g_buses[i];
        if (!bus.tried) bus.tried = true, bus.ready = start(bus, kPlaces[i]);
        return bus.ready ? &bus : nullptr;
    }
    return nullptr;
}

Result transfer(Bus *bus, uint8_t device, const uint8_t *out, uint32_t out_bytes, uint8_t *in, uint32_t in_bytes) noexcept {
    if (!bus) return Result::bad_request;
    platform::ScopedIoLock guard(bus->lock);
    const Result result = transfer(bus->registers, device, out, out_bytes, in, in_bytes, [bus](auto done) noexcept {
        return bus->interrupt.until(kLimits, done, [bus] { bus->registers.set(kMask, kComplete | kNoAnswer | kArbitrationLost); }, [bus] { bus->registers.set(kMask, 0u); });
    });
    ++bus->transfers;
    bus->failed += result != Result::good;
    return result;
}

Counts counts(const Bus *bus) noexcept {
    if (!bus) return {};
    return {bus->transfers, bus->failed, __atomic_load_n(&bus->interrupts, __ATOMIC_RELAXED), !bus->interrupt.enabled()};
}

} // namespace astro::i2c
