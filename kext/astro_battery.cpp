// SPDX-License-Identifier: MIT
/* The battery and its charger as macOS's IOPMPowerSource, from which powerd has what the menu bar shows.
 *
 * What it says is all measured: voltage, current and temperature by the PMIC's converter (astro_pwrap.cpp), and whether there is power from
 * outside and what the charger does with it by the MT6360 at 0x34 of i2c5. The level comes from the voltage (battery_level.hpp). Without
 * a measurement there is no level. Then macOS gets no battery at all: one with a made-up level could make it switch off, or not switch off.
 *
 * Both chips could say with an interrupt that something has changed, but that has to be acknowledged with a write to them. So this measures
 * every 30 s, as often as a battery's level needs it, and looks every 5 s at what the port offers: the charger may then take more than the
 * 500 mA that Linux leaves (charger_input.hpp). That one register is all that is written to the charger. */
#include "astro_battery.hpp"
#include "astro_addresses.h" /* made by build.py */
#include "astro_i2c.hpp"
#include "astro_pwrap.hpp"
#include "astro_usb.hpp"
#include "battery_level.hpp"
#include "charger_input.hpp"
#include "vma2_kpi.hpp"

using namespace malum;

namespace astro {
namespace {

constexpr uint32_t kSlots = 273u, kMostBytes = 0x400u; /* of IOPMPowerSource. build.py checks the slots */
constexpr uint32_t kEveryMs = 30000u, kLookMs = 5000u, kMean = 4u; /* not more often: that is what the user has allowed */
constexpr uint8_t kCharger = 0x34u, kOutside = 0xe7u, kChargerState = 0x4au, kPort = 0x4eu;
constexpr int32_t kUnknownTime = 0xffff;

struct Charger {
    bool outside, charging, full;
};

CustomMetaClass g_meta{};
IOService *g_battery = nullptr;
i2c::Bus *g_bus = nullptr;

OSObject *no_object(const OSMetaClass *) noexcept {
    return nullptr;
}
void stays(void *) noexcept {}
const OSMetaClass *meta(const void *) noexcept {
    return g_meta.as_meta();
}

bool read_charger(Charger &now) noexcept {
    uint8_t outside = 0u, state = 0u;
    if (!i2c::read_register(g_bus, kCharger, kOutside, outside) || !i2c::read_register(g_bus, kCharger, kChargerState, state)) return false;
    now.outside = outside >> 4 & 1u;
    now.charging = now.outside && state >> 6 == 1u;
    now.full = now.outside && state >> 6 == 2u;
    return true;
}

/* The battery's current has its own limit in the charger, which stays. It also lowers its input by itself when the port's voltage sinks */
void set_input(bool outside, bool warm) noexcept {
    uint8_t role = 0u, seen = 0u, before = 0u, after = 0u;
    const bool known = i2c::read_register(g_bus, kPort, 0x1au, role) && i2c::read_register(g_bus, kPort, 0x1du, seen);
    if (!i2c::read_register(g_bus, kCharger, charger::kInput, before)) return;
    const uint32_t offered = known ? charger::best_offer(role, seen) : 0u;
    const uint8_t value = charger::input_value(before, charger::wanted_milliamperes(outside, offered, usb_port::used_by_computer(), warm));
    if (value == before || !charger::may_write(charger::kInput, before, value)) return;
    const bool good = i2c::write_register(g_bus, kCharger, charger::kInput, value) && i2c::read_register(g_bus, kCharger, charger::kInput, after) && after == value;
    klog("[ASTRO-BATTERY] the charger may take %u mA instead of %u mA from the port%s\n", charger::input_milliamperes(value), charger::input_milliamperes(before), good ? "" : ": NOT TAKEN");
}

template <typename Value> void say(uint64_t setter, Value value) noexcept {
    reinterpret_cast<void (*)(void *, Value)>(setter)(g_battery, value);
}

/* The functions of macOS's class collect what has changed, and the last one publishes it and tells powerd */
void publish(const Charger &charger, const pmic::BatteryReading &reading, int32_t tenths_celsius, int32_t percent, int32_t average_ma) noexcept {
    const int32_t have = kDesignMilliampereHours * percent / 100, missing = kDesignMilliampereHours - have;
    const bool empties = average_ma < -20, fills = average_ma > 20 && charger.charging;
    say<bool>(ASTRO_PS_EXTERNAL, charger.outside);
    say<bool>(ASTRO_PS_CHARGE_CAPABLE, charger.outside);
    say<bool>(ASTRO_PS_INSTALLED, true);
    say<bool>(ASTRO_PS_CHARGING, charger.charging);
    say<uint32_t>(ASTRO_PS_MAX, 100u);
    say<uint32_t>(ASTRO_PS_CURRENT, uint32_t(percent));
    say<uint32_t>(ASTRO_PS_VOLTAGE, uint32_t(reading.millivolts));
    say<int32_t>(ASTRO_PS_AMPERAGE, average_ma);
    say<int32_t>(ASTRO_PS_TIME, charger.full ? 0 : empties && !charger.outside ? have * 60 / -average_ma : fills ? missing * 60 / average_ma : kUnknownTime);
    kpi_IORegistryEntry_setPropU64(g_battery, "InstantAmperage", uint64_t(int64_t(reading.milliamperes)), 64u);
    kpi_IORegistryEntry_setPropU64(g_battery, "Temperature", uint32_t(tenths_celsius * 10), 32u); /* in 1/100 degree, as Apple's */
    kpi_IORegistryEntry_setPropBool(g_battery, "FullyCharged", charger.full);
    reinterpret_cast<void (*)(void *)>(ASTRO_PS_UPDATE)(g_battery);
}

bool create() noexcept {
    const auto *const parent = reinterpret_cast<const OSMetaClass *>(ASTRO_PS_META);
    const uint32_t bytes = kpi_OSMetaClass_getClassSize(parent);
    if (!bytes || bytes > kMostBytes) return false;
    void *const mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    const bool known = g_meta.init("AstroBattery", parent, bytes, no_object);
    if (mod) kpi_OSMetaClass_postModLoad(mod);
    uint64_t *const slots = known ? clone_vtable(reinterpret_cast<const uint64_t *>(ASTRO_PS_VTABLE), kSlots) : nullptr;
    void *const memory = slots ? kpi_IOMallocData(bytes) : nullptr;
    if (!memory) return false;
    set_vslot(slots, kpi::kSlotDtorD1, stays);
    set_vslot(slots, kpi::kSlotDtorD0, stays);
    set_vslot(slots, kpi::kSlotGetMetaClass, meta);
    mem_zero(memory, bytes);
    reinterpret_cast<void (*)(void *, const OSMetaClass *)>(ASTRO_PS_CTOR)(memory, g_meta.as_meta());
    install_vptr(memory, slots);
    kpi_OSMetaClass_instanceConstructed(g_meta.as_meta());
    if (!reinterpret_cast<bool (*)(void *)>(ASTRO_PS_INIT)(memory)) return false;
    g_battery = static_cast<IOService *>(memory);
    kpi_IORegistryEntry_setName(g_battery, "AstroBattery", nullptr);
    kpi_IORegistryEntry_setPropStr(g_battery, "IOClass", "AstroBattery");
    kpi_IORegistryEntry_setPropBool(g_battery, "built-in", true);
    kpi_IORegistryEntry_setPropU64(g_battery, "DesignCapacity", uint32_t(kDesignMilliampereHours), 32u);
    IOService *const resources = kpi_IOService_getResourceService();
    return resources && kpi_IOService_attach(g_battery, resources) && kpi_IOService_start(g_battery, resources);
}

void worker(void *) {
    static constinit Level level{};
    int32_t currents[kMean]{};
    bool shown = false, warm = true;
    for (uint32_t n = 0u;;) {
        Charger charger{};
        pmic::BatteryReading reading{};
        int32_t tenths = 0;
        if (read_charger(charger)) {
            if (!pmic::measure_battery(reading) || !thermistor(reading.thermistor_millivolts, tenths)) break;
            warm = charger::is_warm(warm, true, tenths);
            const int32_t percent = level.update(reading.millivolts, reading.milliamperes, tenths / 10);
            currents[n % kMean] = reading.milliamperes;
            const int32_t many = int32_t(n < kMean ? n + 1u : kMean);
            int32_t sum = 0;
            for (const int32_t one : currents)
                sum += one;
            if (level.settled()) publish(charger, reading, tenths, charger.full ? 100 : percent, sum / many);
            if (!shown && level.settled()) { /* powerd looks at a source once it is registered, so it has to be complete by then */
                shown = true;
                kpi_IOService_registerService(g_battery, 0u);
                klog("[ASTRO-BATTERY] %d percent, %d mV, %d mA, %d/10 degrees\n", percent, reading.millivolts, reading.milliamperes, tenths);
            }
            if (++n <= 10u) klog("[ASTRO-BATTERY] measurement %u: %d mV, %d mA, %d/10 degrees, so %d percent with %d milliohms\n", n, reading.millivolts, reading.milliamperes, tenths, percent, level.milliohms(tenths / 10));
        }
        for (uint32_t waited = 0u; waited < kEveryMs; waited += kLookMs) {
            uint8_t outside = 0u;
            const bool known = i2c::read_register(g_bus, kCharger, kOutside, outside);
            set_input(known && outside >> 4 & 1u, warm);
            kpi_IOSleep(kLookMs);
        }
    }
    set_input(false, true); /* without a temperature only what Linux allows */
    klog("[ASTRO-BATTERY] no measurement any more, so no battery for macOS\n");
    if (!shown) return;
    say<bool>(ASTRO_PS_INSTALLED, false);
    reinterpret_cast<void (*)(void *)>(ASTRO_PS_UPDATE)(g_battery);
}

void begin(void *) {
    Charger charger{};
    g_bus = i2c::open(5u);
    if (!g_bus || !read_charger(charger)) return klog("[ASTRO-BATTERY] the charger does not answer\n");
    klog("[ASTRO-BATTERY] power from outside: %s; the charger: %s\n", charger.outside ? "yes" : "no", charger.charging ? "charging" : charger.full ? "full" : "not charging");
    /* What the boot loader or Linux has set. Only the first of these limits ever changes (set_input) */
    uint8_t enabled = 0u, input = 0u, full = 0u, lowest = 0u, current = 0u, watchdog = 0u, port = 0u;
    if (i2c::read_register(g_bus, kCharger, 0x12u, enabled) && i2c::read_register(g_bus, kCharger, 0x13u, input) && i2c::read_register(g_bus, kCharger, 0x14u, full) &&
        i2c::read_register(g_bus, kCharger, 0x16u, lowest) && i2c::read_register(g_bus, kCharger, 0x17u, current) && i2c::read_register(g_bus, kCharger, 0x1du, watchdog) &&
        i2c::read_register(g_bus, kCharger, 0x27u, port))
        klog("[ASTRO-BATTERY] the charger takes up to %u mA and not below %u mV, gives the battery up to %u mA and %u mV; port type %u, its watchdog %s, control %x\n", 100u + (input >> 2) * 50u,
             3900u + (lowest >> 1) * 100u, 100u + (current >> 2) * 100u, 3900u + (full >> 1) * 10u, port >> 4 & 7u, watchdog >> 7 ? "on" : "off", enabled);
    /* The USB-C chip's two registers for the CC pins. What it sees there only means an offer of the other end if this side is the one that takes
     * power: with Rd on the pin in ROLE_CONTROL, or, if the chip looks for its role itself, with bit 4 of CC_STATUS */
    uint8_t role = 0u, seen = 0u;
    if (i2c::read_register(g_bus, kPort, 0x1au, role) && i2c::read_register(g_bus, kPort, 0x1du, seen)) {
        static constexpr const char *kOffers[] = {"nothing", "what USB itself allows", "1.5 A", "3 A"};
        const auto takes = [&](uint32_t pin) noexcept { return role >> 6 & 1u ? (seen >> 4 & 1u) != 0u : (role >> 2u * pin & 3u) == 2u; };
        const auto word = [&](uint32_t pin) noexcept { return takes(pin) ? kOffers[seen >> 2u * pin & 3u] : "unknown, as this side does not take power"; };
        klog("[ASTRO-BATTERY] USB-C, what the other end offers: CC1 %s, CC2 %s; role %x, status %x\n", word(0u), word(1u), role, seen);
    }
    if (!pmic::may_measure()) return klog("[ASTRO-BATTERY] no battery for macOS: its level needs a measurement, and that a write to the PMIC\n");
    if (!create() || !kpi_IOCreateThread(worker, nullptr)) klog("[ASTRO-BATTERY] macOS does not take the battery\n");
}

} // namespace

bool start_battery() noexcept {
    int enable = 0;
    if (!kpi_PE_parse_boot_argn("astro_power", &enable, sizeof(enable)) || enable != 1) return false;
    return kpi_IOCreateThread(begin, nullptr) != nullptr;
}

} // namespace astro
