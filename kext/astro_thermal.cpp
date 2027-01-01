// SPDX-License-Identifier: MIT
/* The MT6873's 17 temperature sensors, and what keeps it cool. macOS gets each sensor as Apple's own chips have theirs: an IOHIDEventService that
 * answers with a temperature (what macOS needs for one is after Malum's smc_pi5.cpp). The driver sleeps until a sensor's interrupt says that it is
 * hot. Then it slows down the cores and the GPU step by step, tells macOS's power management, and goes back to full speed when it is cool again.
 *
 * Clocks only ever go down from what they were at the start, and back up to that. So the voltages, which belong to that start, are always enough,
 * and nothing here touches the power chips.
 *
 * thermal.hpp has the registers and the rules. */
#include "astro_thermal.hpp"
#include "astro_addresses.h"
#include "astro_gpu.hpp"
#include "astro_gpu_power.hpp"
#include "astro_smc.hpp"
#include "irq_kernel.hpp"
#include "platform_helpers.hpp"
#include "thermal.hpp"
#include "vma2_kpi.hpp"
#include "vma2_kpi_slots.hpp"

using namespace malum;

namespace astro {
namespace {
using namespace thermal;

constexpr uint64_t kApPa = 0x1100b000u, kMcuPa = 0x11278000u, kTopPa = 0x10000000u, kInfraPa = 0x10001000u, kWatchdogPa = 0x10007000u, kPllPa = 0x1000c000u,
                   kFusesPa = 0x11c10000u, kCoresPa = 0x0c530000u;
constexpr uint32_t kHotUs = 250000u, kCoolUs = 60000000u, kGpuIdleUs = 100000u, kGpuRestUs = 50000u; /* the second as in Linux */

MmioRegion g_blocks[2], g_top, g_pll, g_cores;
Calibration g_cal;
IOService *g_nub = nullptr;
DeviceInterrupt g_wake; /* a sensor, or the GPU, has something for the driver's thread */
DeviceInterrupt g_looked; /* once: the thread has looked at the clocks, or will not */

/* ---- Clocks ---- */

/* A clock and the switch that takes its place while the PLL changes. The switch goes to 26 MHz, as in Linux */
struct Clock {
    const char *name;
    const Step *steps;
    uint32_t con1, mux;
    uint32_t first, count; /* its step at the start, and how many there are */
    uint32_t start;        /* the register at the start */
    uint32_t now;          /* its step now */
    uint32_t mhz() const noexcept { return now == first ? mhz_of(start) : steps[now].mhz; }
    uint32_t percent() const noexcept { return mhz() * 100u / mhz_of(start); }
};
enum { kFastClock, kSmallClock, kBusClock, kGpuClock, kClocks };
constinit Clock g_clocks[kClocks] = {{"fast cores", kFast, 0x21cu, 0xa2a4u, 0u, 16u, 0u, 0u},
                                     {"small cores", kSmall, 0x20cu, 0xa2a0u, 0u, 16u, 0u, 0u},
                                     {"bus", kBus, 0x25cu, 0xa2e0u, 0u, 16u, 0u, 0u},
                                     {"GPU", kGpu, 0x26cu, 0x50u, 0u, 22u, 0u, 0u}};
bool g_clocks_ours = false;
constexpr uint32_t kGpuFromPll = 1u << 18, kCoreMux = 3u << 9, kCoreFromPll = 1u << 9;

/* True if the clock is as we think: from its PLL, which is on, at a rate of the table or a little above one */
bool look_at(Clock &c, uint32_t mux) noexcept {
    const uint32_t con0 = g_pll.rd32(c.con1 - 4u);
    c.start = g_pll.rd32(c.con1);
    const bool gpu = &c == &g_clocks[kGpuClock], from_pll = gpu ? mux & kGpuFromPll : (mux & kCoreMux) == kCoreFromPll;
    const uint32_t mhz = mhz_of(c.start);
    c.now = c.count - 1u;
    while (c.now && c.steps[c.now - 1u].mhz <= mhz)
        --c.now;
    c.first = c.now;
    klog("[ASTRO-THERMAL] %s: %u MHz (%x %x, switch %x)\n", c.name, mhz, con0, c.start, mux);
    return con0 & 1u && from_pll && mhz >= c.steps[c.count - 1u].mhz;
}

/* 25 us, in which the part runs at 26 MHz. One thread at a time for each clock. With the GPU's clock off only its register changes */
void set(Clock &c, uint32_t to) noexcept {
    if (to < c.first) to = c.first;
    if (to >= c.count) to = c.count - 1u;
    if (to == c.now) return;
    const uint32_t con1 = to == c.first ? c.start & ~kChange : with_rate(c.start, c.steps[to]);
    const bool interrupts = kpi_ml_set_interrupts_enabled(false);
    const bool gpu = &c == &g_clocks[kGpuClock], runs = !gpu || gpu_clock_on();
    const uint32_t mux = gpu ? 0u : g_cores.rd32(c.mux);
    if (!runs) {
    } else if (gpu) g_top.wr32(c.mux + 8u, kGpuFromPll);
    else g_cores.wr32(c.mux, mux & ~kCoreMux);
    platform::dsb_sy();
    kpi_IODelay(1u);
    g_pll.wr32(c.con1, con1);
    g_pll.wr32(c.con1, con1 | kChange);
    platform::dsb_sy();
    if (runs) kpi_IODelay(20u);
    if (!runs) {
    } else if (gpu) g_top.wr32(c.mux + 4u, kGpuFromPll);
    else g_cores.wr32(c.mux, mux);
    platform::dsb_sy();
    kpi_ml_set_interrupts_enabled(interrupts);
    __atomic_store_n(&c.now, to, __ATOMIC_RELEASE);
}

bool take_clocks() noexcept {
    if (!g_pll.map(kPllPa, 0x1000u) || !g_top.map(kTopPa, 0x1000u) || !g_cores.map(kCoresPa, 0x10000u)) return false;
    if (const uint32_t hopping = g_pll.rd32(0xe00u)) { /* then another unit moves the PLLs */
        klog("[ASTRO-THERMAL] clocks left alone: hopping %x\n", hopping);
        return false;
    }
    bool good = true;
    for (uint32_t i = 0u; i < kClocks; ++i)
        good &= look_at(g_clocks[i], i == kGpuClock ? g_top.rd32(0x50u) : g_cores.rd32(g_clocks[i].mux));
    if (!good) klog("[ASTRO-THERMAL] clocks left alone: not as expected\n");
    return good;
}

/* ---- The GPU's clock ---- */

IOLock *g_gpu_lock = nullptr; /* gpu_clock_lock() */
bool g_gpu_rests = false;     /* astro_gpurest=1: without work it has no power */
uint32_t g_gpu_running = 0u, g_gpu_limit = 0u; /* the fastest step that the temperature allows */
uint64_t g_gpu_last = 0u;
bool g_gpu_watched = false; /* the thread will look whether it is idle */

void gpu_adjust() noexcept {
    platform::ScopedIoLock guard(g_gpu_lock);
    Clock &c = g_clocks[kGpuClock];
    const uint32_t limit = __atomic_load_n(&g_gpu_limit, __ATOMIC_ACQUIRE), was = c.mhz();
    const uint64_t begin = now_usec();
    if (__atomic_load_n(&g_gpu_running, __ATOMIC_ACQUIRE) || now_usec() - __atomic_load_n(&g_gpu_last, __ATOMIC_ACQUIRE) < kGpuIdleUs) set(c, limit);
    else set(c, c.count - 1u);
    static uint32_t lines;
    if (const uint32_t mhz = c.mhz(); mhz != was && lines < 12u) {
        ++lines;
        klog("[ASTRO-THERMAL] GPU: %u MHz, was %u; %llu us\n", mhz_of(g_pll.rd32(c.con1)), was, now_usec() - begin);
    }
}

/* Asked again when no job can come in between. One that is on its way counts as running */
bool gpu_may_rest() noexcept {
    return !__atomic_load_n(&g_gpu_running, __ATOMIC_SEQ_CST) && now_usec() - __atomic_load_n(&g_gpu_last, __ATOMIC_ACQUIRE) >= kGpuRestUs;
}

/* For the thread: how long until the GPU's clock can go down, or its power, 0 if there is nothing to wait for */
uint32_t gpu_rest() noexcept {
    if (!__atomic_load_n(&g_gpu_watched, __ATOMIC_ACQUIRE)) return 0u;
    if (__atomic_load_n(&g_gpu_running, __ATOMIC_SEQ_CST)) { /* the end of the last job wakes the thread, unless it came just now */
        __atomic_store_n(&g_gpu_watched, false, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&g_gpu_running, __ATOMIC_SEQ_CST)) return 0u;
        __atomic_store_n(&g_gpu_watched, true, __ATOMIC_SEQ_CST);
    }
    const uint64_t since = now_usec() - __atomic_load_n(&g_gpu_last, __ATOMIC_ACQUIRE);
    if (const uint32_t pause = g_gpu_rests ? kGpuRestUs : kGpuIdleUs; since < pause) return uint32_t(pause - since) + 1000u;
    if (g_gpu_rests) {
        (void)rest_gpu(gpu_may_rest); /* false: a job has come, or the GPU is not to be had. The end of the next job decides again */
        __atomic_store_n(&g_gpu_watched, false, __ATOMIC_SEQ_CST);
        if (gpu_may_rest() || __atomic_exchange_n(&g_gpu_watched, true, __ATOMIC_SEQ_CST)) return 0u;
        return kGpuRestUs; /* one came and maybe went while the thread still counted as watching, so its end may not have woken it */
    }
    __atomic_store_n(&g_gpu_watched, false, __ATOMIC_SEQ_CST);
    gpu_adjust(); /* looks again: a job may just have come */
    return 0u;
}

/* ---- What macOS sees ---- */

CustomMetaClass g_meta{};
uint64_t *g_slots = nullptr;
IOWorkLoop *g_loop = nullptr;
uint32_t g_number_at = 0u;

/* Thousandths of a degree. False before the first measurement */
bool read(uint32_t sensor, int32_t &milli) noexcept {
    for (const Controller &c : kControllers) {
        if (sensor - c.first >= c.sensors) continue;
        const uint32_t raw = g_blocks[c.mcu].rd32(c.at + kResults + 4u * (sensor - c.first)) & 0xffffu;
        milli = degrees(raw, g_cal.golden);
        return raw != 0u;
    }
    return false;
}

OSObject *no_object(const OSMetaClass *) noexcept {
    return nullptr;
}
void stays(void *) noexcept {}
const OSMetaClass *meta(const void *) noexcept {
    return g_meta.as_meta();
}
IOWorkLoop *work_loop(const void *) noexcept {
    return g_loop;
}
uint32_t usage_page(void *) noexcept {
    return 0xff00u; /* Apple's own, and there a temperature sensor */
}
uint32_t usage(void *) noexcept {
    return 5u;
}
IOHIDEvent *copy_event(void *self, uint32_t type, IOHIDEvent *, uint32_t) noexcept {
    int32_t milli = 0;
    if (type != 15u || !read(*reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(self) + g_number_at), milli)) return nullptr;
    return kpi_IOHIDEvent_temperatureEvent(kpi_mach_absolute_time(), int32_t(int64_t{milli} * 65536 / 1000), 0u);
}

bool publish_sensors() noexcept {
    if (kpi_OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDFamily")) return false;
    const uint32_t size = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOHIDEventService);
    if (!size || size > 0x400u) return false;
    g_number_at = (size + 15u) & ~15u;
    const uint32_t bytes = g_number_at + 16u;
    void *const mod = kpi_OSMetaClass_preModLoad("com.apple.iokit.IOHIDFamily");
    if (!mod) return false;
    const bool classes = g_meta.init("AstroTemperatureSensor", &kpi_gMetaClass_IOHIDEventService, bytes, no_object);
    if (kpi_OSMetaClass_postModLoad(mod) || !classes) return false;
    g_slots = clone_vtable(kpi_vtable_IOHIDEventService, kpi::kVtableSlotsIOHIDEventService);
    g_loop = kpi_IOWorkLoop_workLoop();
    if (!g_slots || !g_loop) return false;
    set_vslot(g_slots, kpi::kSlotDtorD1, stays);
    set_vslot(g_slots, kpi::kSlotDtorD0, stays);
    set_vslot(g_slots, kpi::kSlotGetMetaClass, meta);
    set_vslot(g_slots, kpi::kSlotHidSvcGetWorkLoop, work_loop);
    set_vslot(g_slots, kpi::kSlotHidSvcGetPrimaryUsagePage, usage_page);
    set_vslot(g_slots, kpi::kSlotHidSvcGetPrimaryUsage, usage);
    set_vslot(g_slots, kpi::kSlotHidSvcCopyEvent, copy_event);
    for (uint32_t i = 0u; i < kSensors; ++i) {
        void *const memory = kpi_IOMallocData(bytes);
        if (!memory) return false;
        mem_zero(memory, bytes);
        kpi_IOHIDEventService_ctor(memory, g_meta.as_meta());
        install_vptr(memory, g_slots);
        kpi_OSMetaClass_instanceConstructed(g_meta.as_meta());
        *reinterpret_cast<uint32_t *>(static_cast<uint8_t *>(memory) + g_number_at) = i;
        auto *const service = static_cast<IOService *>(memory);
        if (!kpi_IOHIDEventService_init(memory, nullptr)) return false;
        kpi_IORegistryEntry_setName(service, "AstroTemperatureSensor", nullptr);
        kpi_IORegistryEntry_setPropStr(service, "IOClass", "AstroTemperatureSensor");
        kpi_IORegistryEntry_setPropStr(service, "Product", kNames[i]);
        kpi_IORegistryEntry_setPropStr(service, "Manufacturer", "MediaTek");
        kpi_IORegistryEntry_setPropBool(service, "Built-In", true);
        kpi_IORegistryEntry_setPropU64(service, "LocationID", 0x1100b000u + i, 32u);
        if (!kpi_IOService_attach(service, g_nub) || !kpi_IOHIDEventService_start(memory, g_nub)) return false;
    }
    return true;
}

/* The names that Apple's chips have for a fast core, a small core and the graphics. The sensors of the rest have no such name */
constexpr smc::Key kKeys[] = {{smc::name("Tp01"), 0u}, {smc::name("Tp05"), 1u}, {smc::name("Tp09"), 2u}, {smc::name("Tp0D"), 3u}, {smc::name("Te05"), 4u},
                              {smc::name("Te0L"), 5u}, {smc::name("Te0P"), 6u}, {smc::name("Te0S"), 7u}, {smc::name("Tg05"), 10u}, {smc::name("Tg0D"), 11u}};

/* The ways that macOS has for it: IOPMrootDomain keeps the limits (`pmset -g therm`), and powerd tells the programs */
void power_event(const char *key, OSObject *value) noexcept {
    auto *const root = reinterpret_cast<void *(*)()>(ASTRO_PM_ROOT_DOMAIN)();
    OSObject *const name = reinterpret_cast<OSObject *(*)(const char *)>(ASTRO_SYMBOL_WITH_STRING)(key);
    if (root && name && value) (void)reinterpret_cast<IOReturn (*)(void *, OSObject *, OSObject *)>(ASTRO_POWER_EVENT)(root, name, value);
    if (name) kpi_OSObject_release(name);
}
void put_number(OSObject *dictionary, const char *key, uint32_t value) noexcept {
    OSObject *const number = kpi_OSNumber_withNumber(value, 32u);
    if (!number) return;
    kpi_OSDictionary_setObject(dictionary, key, number);
    kpi_OSObject_release(number);
}
enum : uint32_t { kNormal = 0u, kDanger = 100u, kCrisis = 10u }; /* kIOPMThermalWarningLevel... */

void tell(uint32_t cores, uint32_t gpu, uint32_t level) noexcept {
    static uint32_t said_cores = 100u, said_gpu = 100u, said_level = kNormal;
    if (cores != said_cores) {
        if (OSObject *const limits = kpi_OSDictionary_withCapacity(2u)) {
            put_number(limits, "CPU_Speed_Limit", cores);
            put_number(limits, "CPU_Scheduler_Limit", 100u);
            power_event("CPU_Power_Limits", limits);
            kpi_OSObject_release(limits);
        }
        said_cores = cores;
    }
    if (gpu != said_gpu) {
        if (OSObject *const limits = kpi_OSDictionary_withCapacity(1u)) {
            put_number(limits, "Graphics_Power_Performance", gpu);
            power_event("Graphics_Power_Limits", limits);
            kpi_OSObject_release(limits);
        }
        said_gpu = gpu;
    }
    if (level != said_level) {
        if (OSObject *const number = kpi_OSNumber_withNumber(level, 32u)) {
            power_event("Thermal_Level_Warning", number);
            kpi_OSObject_release(number);
        }
        said_level = level;
    }
}

/* ---- The driver ---- */

bool g_interrupted = false;

/* The controller stays quiet until the thread asks for interrupts again. The one for the watchdog stays on. */
void on_interrupt(OSObject *, void *block, IOService *, int) {
    const uint32_t mcu = block ? 1u : 0u;
    const MmioRegion &r = g_blocks[mcu];
    for (const Controller &c : kControllers) {
        if (c.mcu != mcu) continue;
        const uint32_t why = r.rd32(c.at + kMonStatus);
        if (!why) continue;
        r.wr32(c.at + kMonInt, r.rd32(c.at + kMonInt) & kHottest);
        r.wr32(c.at + kMonStatus, why);
    }
    platform::dsb_sy();
    __atomic_store_n(&g_interrupted, true, __ATOMIC_RELEASE);
    g_wake.signal();
}

/* A reset by the watchdog, at 117 degrees as MediaTek has it: works even when nothing else does any more */
void protect(int32_t limit) noexcept {
    MmioRegion watchdog;
    if (!watchdog.map(kWatchdogPa, 0x1000u)) return;
    constexpr uint32_t kMode = 0x30u, kInterrupt = 0x34u, kSensor = 1u << 18, kLow = 0xffffffu;
    const uint32_t mode = watchdog.rd32(kMode) & kLow, interrupt = watchdog.rd32(kInterrupt) & kLow;
    watchdog.wr32(kMode, (mode & ~kSensor) | 0x33000000u);
    for (const Controller &c : kControllers) {
        MmioRegion &r = g_blocks[c.mcu];
        r.wr32(c.at + kProtect, (r.rd32(c.at + kProtect) & ~(15u << 16)) | 1u << 16); /* its warmest sensor */
        r.wr32(c.at + kProtectHot, raw_of(limit, g_cal.golden));
        r.wr32(c.at + kMonStatus, r.rd32(c.at + kMonStatus));
        r.wr32(c.at + kMonInt, r.rd32(c.at + kMonInt) | kHottest);
    }
    for (const Controller &c : kControllers) {
        const MmioRegion &r = g_blocks[c.mcu];
        klog("[ASTRO-THERMAL] block %u at %x: %x, hottest %x (wanted %x), events %x\n", uint32_t(c.mcu), c.at, r.rd32(c.at + kProtect), r.rd32(c.at + kProtectHot), raw_of(limit, g_cal.golden),
             r.rd32(c.at + kMonInt));
    }
    watchdog.wr32(kInterrupt, (interrupt & ~kSensor) | 0x44000000u);
    watchdog.wr32(kMode, mode | kSensor | 0x33000000u);
    klog("[ASTRO-THERMAL] the watchdog resets at %d degrees (requests were %x %x, are %x %x)\n", limit / 1000, mode, interrupt, watchdog.rd32(kMode), watchdog.rd32(kInterrupt));
}

void warmest(int32_t (&of)[4]) noexcept {
    for (int32_t &t : of)
        t = 0;
    for (const Controller &c : kControllers)
        for (uint32_t i = 0u; i < c.sensors; ++i) {
            int32_t milli = 0;
            if (read(c.first + i, milli) && milli > of[uint32_t(c.part)]) of[uint32_t(c.part)] = milli;
        }
}

[[noreturn]] void control(int32_t passive) noexcept {
    Governor fast{}, small{}, gpu{};
    Clock &f = g_clocks[kFastClock], &s = g_clocks[kSmallClock], &g = g_clocks[kGpuClock];
    if (g_clocks_ours) fast.most = f.count - 1u - f.first, small.most = s.count - 1u - s.first, gpu.most = g.count - 1u - g.first;
    uint32_t too_hot = 0u;
    bool hot = false;
    for (;;) {
        const uint32_t ticket = g_wake.ticket();
        const uint32_t gpu_wait = g_clocks_ours ? gpu_rest() : 0u;
        int32_t t[4];
        warmest(t);
        const auto of = [&](Part p) noexcept {
            return t[uint32_t(p)] > t[uint32_t(Part::Rest)] ? t[uint32_t(p)] : t[uint32_t(Part::Rest)];
        };
        const bool was_hot = hot;
        static uint64_t looked;
        if (!hot || now_usec() - looked >= kHotUs) {
            looked = now_usec();
            const bool interrupted = __atomic_exchange_n(&g_interrupted, false, __ATOMIC_ACQ_REL);
            const bool fast_new = fast.look(of(Part::Fast), passive), small_new = small.look(of(Part::Small), passive), cores = fast_new || small_new, graphics = gpu.look(of(Part::Gpu), passive);
            if (cores && g_clocks_ours) {
                set(f, f.first + fast.down);
                set(s, s.first + small.down);
                const uint32_t a = kBusForSmall[s.now], b = kBusForFast[f.now];
                set(g_clocks[kBusClock], a < b ? a : b);
            }
            if (graphics && g_clocks_ours) {
                __atomic_store_n(&g_gpu_limit, g.first + gpu.down, __ATOMIC_RELEASE);
                gpu_adjust();
            }
            /* After an interrupt it counts as hot for one round, so that a sensor at the very limit cannot call without a pause */
            hot = interrupted || !fast.cool(of(Part::Fast), passive) || !small.cool(of(Part::Small), passive) || !gpu.cool(of(Part::Gpu), passive);
            const int32_t most = of(Part::Fast) > of(Part::Small) ? (of(Part::Fast) > of(Part::Gpu) ? of(Part::Fast) : of(Part::Gpu)) : (of(Part::Small) > of(Part::Gpu) ? of(Part::Small) : of(Part::Gpu));
            too_hot = most >= critical_for(passive) ? too_hot + 1u : 0u;
            const uint32_t gpu_percent = g_clocks_ours ? g.steps[g.first + gpu.down].mhz * 100u / g.steps[g.first].mhz : 100u;
            tell(g_clocks_ours ? f.percent() : 100u, gpu_percent, too_hot ? kCrisis : fast.down | small.down | gpu.down ? kDanger : kNormal);
            static uint32_t lines;
            if ((hot != was_hot || cores || graphics) && lines < 200u) {
                ++lines;
                klog("[ASTRO-THERMAL] %s: fast %d, small %d, GPU %d, rest %d (thousandths); cores %u and %u MHz, bus %u, GPU at most %u%%\n", hot ? "hot" : "cool", t[0], t[1], t[2], t[3],
                     f.mhz(), s.mhz(), g_clocks[kBusClock].mhz(), gpu_percent);
            }
            if (too_hot >= 4u) { /* a second at the slowest clocks has not helped */
                klog("[ASTRO-THERMAL] too hot, %d thousandths, %d are allowed: switching off\n", most, critical_for(passive));
                kpi_IOSleep(200u);
                reinterpret_cast<int (*)(unsigned)>(ASTRO_HALT)(0u);
            }
        }
        if (!hot) {
            for (const Controller &c : kControllers) { /* a sensor that is hot already says so at once */
                const MmioRegion &r = g_blocks[c.mcu];
                r.wr32(c.at + kMonInt, (r.rd32(c.at + kMonInt) & kHottest) | high_bits(c.sensors));
            }
        }
        const uint32_t wait = hot ? kHotUs : kCoolUs;
        (void)g_wake.sleep(ticket, gpu_wait && gpu_wait < wait ? gpu_wait : wait);
    }
}

void begin(void *) {
    const auto off = [](const char *why) noexcept {
        klog("[ASTRO-THERMAL] no sensors: %s\n", why);
        g_looked.signal();
    };
    MmioRegion infra, fuses;
    if (!infra.map(kInfraPa, 0x1000u) || !fuses.map(kFusesPa, 0x1000u) || !g_blocks[0].map(kApPa, 0xc00u) || !g_blocks[1].map(kMcuPa, 0x1000u)) return off("cannot map them");
    uint32_t words[kSensors + 1u];
    for (uint32_t i = 0u; i <= kSensors; ++i)
        words[i] = fuses.rd32(0x1c0u + 4u * i);
    if (!calibrate(words, g_cal)) return off("the chip has no calibration");

    /* Their clock: without it an access stops the bus */
    klog("[ASTRO-THERMAL] clock gate %s\n", infra.rd32(0x90u) & 1u << 10 ? "was off" : "was on");
    infra.wr32(0x84u, 1u << 10);
    platform::dsb_sy();
    if (infra.rd32(0x90u) & 1u << 10) return off("no clock");
    int32_t t[4];
    warmest(t);
    klog("[ASTRO-THERMAL] as Linux left them: fast %d, small %d, GPU %d, rest %d (thousandths)\n", t[0], t[1], t[2], t[3]);
    infra.wr32(0x120u, 1u);
    infra.wr32(0x730u, 1u << 12);
    platform::dsb_sy();
    kpi_IODelay(10u);
    infra.wr32(0x124u, 1u);
    infra.wr32(0x734u, 1u << 12);
    platform::dsb_sy();
    kpi_IODelay(10u);
    for (const Controller &c : kControllers)
        if (!start(g_blocks[c.mcu], c, g_cal, kpi_IODelay)) return off("one does not answer");
    for (uint32_t ms = 0u, ready = 0u; ready != kSensors; ++ms) {
        if (ms == 100u) return off("one does not measure");
        kpi_IOSleep(1u);
        ready = 0u;
        for (int32_t milli = 0; ready < kSensors && read(ready, milli); ++ready) {}
    }
    uint32_t sane = 0u;
    for (uint32_t i = 0u; i < kSensors; ++i) {
        int32_t milli = 0;
        (void)read(i, milli);
        sane += milli > -20000 && milli < kCritical;
        klog("[ASTRO-THERMAL] %s: %d\n", kNames[i], milli);
    }
    if (sane != kSensors) return off("they say what cannot be");

    /* For tests only: a lower limit than 85 degrees, so that nothing has to get hot. The one for switching off is always 15 above it */
    int32_t passive = kPassive;
    if (uint32_t limit = 0u; kpi_PE_parse_boot_argn("astro_hot", &limit, sizeof(limit)) && limit >= 20u && limit < uint32_t(kPassive) / 1000u) passive = int32_t(limit) * 1000;
    for (const Controller &c : kControllers) {
        g_blocks[c.mcu].wr32(c.at + kOffsetHigh, raw_of(passive, g_cal.golden));
        g_blocks[c.mcu].wr32(c.at + kOffsetLow, raw_of(0, g_cal.golden)); /* has to have a value for the other to work */
    }
    /* The only protection that works while macOS hangs. 20 to 116 is for a test, 0 leaves it out */
    int reset = 1;
    kpi_PE_parse_boot_argn("astro_hotreset", &reset, sizeof(reset));
    if (reset == 1) protect(kHardware);
    else if (reset >= 20 && reset < kHardware / 1000) protect(reset * 1000);
    static int mcu;
    if (!g_wake.enable() || !take_interrupt("/arm-io/thermal", 0, on_interrupt, nullptr) || !take_interrupt("/arm-io/thermal", 1, on_interrupt, &mcu)) return off("no interrupts");
    const bool power = prepare_gpu_power();
    g_gpu_lock = gpu_clock_lock();
    const bool clocks = g_gpu_lock && take_clocks();
    g_looked.signal();
    int rests = 0, driver = 0;
    (void)kpi_PE_parse_boot_argn("astro_gpu", &driver, sizeof(driver));
    g_gpu_rests = power && clocks && kpi_PE_parse_boot_argn("astro_gpurest", &rests, sizeof(rests)) && rests == 1 && driver != 2; /* the new one rests by itself */
    if (clocks) {
        g_gpu_limit = g_clocks[kGpuClock].first;
        g_gpu_last = now_usec();
        g_gpu_watched = true;
        __atomic_store_n(&g_clocks_ours, true, __ATOMIC_RELEASE);
    }
    const bool shown = publish_sensors();
    (void)smc::publish(kKeys, sizeof(kKeys) / sizeof(kKeys[0]), read);
    klog("[ASTRO-THERMAL] ready: %u sensors%s, slower from %d degrees, off at %d%s\n", kSensors, shown ? "" : ", which macOS does NOT take", passive / 1000, critical_for(passive) / 1000, clocks ? "" : " NOT possible");
    control(passive);
}

} // namespace

void gpu_begins() noexcept {
    (void)__atomic_fetch_add(&g_gpu_running, 1u, __ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&g_clocks_ours, __ATOMIC_ACQUIRE)) return;
    if (__atomic_load_n(&g_clocks[kGpuClock].now, __ATOMIC_ACQUIRE) > __atomic_load_n(&g_gpu_limit, __ATOMIC_ACQUIRE)) gpu_adjust();
}

void gpu_ends() noexcept {
    __atomic_store_n(&g_gpu_last, now_usec(), __ATOMIC_RELEASE);
    if (__atomic_sub_fetch(&g_gpu_running, 1u, __ATOMIC_SEQ_CST) || !__atomic_load_n(&g_clocks_ours, __ATOMIC_ACQUIRE)) return;
    if (!__atomic_exchange_n(&g_gpu_watched, true, __ATOMIC_SEQ_CST)) g_wake.signal();
}

void clocks_known() noexcept {
    if (g_looked.enabled()) (void)g_looked.sleep(0u, 5000000u);
}

/* Only where the device tree has the sensors: QEMU does not */
bool start_thermal() noexcept {
    int enable = 0;
    if (!kpi_PE_parse_boot_argn("astro_thermal", &enable, sizeof(enable)) || enable != 1) return false;
    IORegistryEntry *const entry = kpi_IOBSDRegistryEntryForDeviceTree("/arm-io/thermal");
    if (!entry) return false;
    g_nub = reinterpret_cast<IOService *>(const_cast<OSObject *>(kpi_OSMetaClassBase_metaCast(reinterpret_cast<const OSObject *>(entry), "IOService")));
    return g_nub && g_looked.enable() && kpi_IOCreateThread(begin, nullptr);
}

} // namespace astro
