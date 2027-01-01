// SPDX-License-Identifier: MIT
/* Start and stop, the three threads, the interrupts, power and clock. What they do is in g57_sched.hpp, and here is only what runs it.
 *
 * Who touches registers: this file at boot, then the GPU thread alone. The interrupt handlers write 0 to the mask of their own source, as its line stays
 * up until the thread has seen to it. They do so only while the GPU has power, since without it an access stops the bus. */
#include "g57_addresses.h" /* made by build.py */
#include "g57_driver.hpp"
#include "../astro_gpu_power.hpp"
#include "../astro_thermal.hpp"
#include "g57_dummy.hpp"
#include "g57_kernel.hpp"

namespace astro::g57 {
using namespace malum;

Driver *g_driver = nullptr;

namespace {

constexpr char kNode[] = "/arm-io/mali";
constexpr uint64_t kRegisters = 0x13000000u, kRest = 50'000u /* us without work until its power goes, with astro_gpurest=1. As in Linux */;
constexpr uint32_t kRegisterBytes = 0x4000u, kLongest = 60'000'000u /* one sleep */, kLogLines = 8u;
constexpr uint64_t kLogTime = 10'000'000u;
constexpr uint32_t kRawOf[] = {reg::kJobRaw, reg::kMmuRaw, reg::kGpuRaw}; /* by the number of the interrupt in the device tree */

struct Quiet { /* against the handlers, which run on other cores */
    const bool before = kpi_ml_set_interrupts_enabled(false);
    Quiet() noexcept { kpi_IOSimpleLockLock(g_driver->power_lock); }
    ~Quiet() noexcept {
        kpi_IOSimpleLockUnlock(g_driver->power_lock);
        kpi_ml_set_interrupts_enabled(before);
    }
};

void on_interrupt(OSObject *, void *raw, IOService *, int) {
    auto &d = *g_driver;
    {
        Quiet quiet;
        if (d.powered) d.registers.wr32(*static_cast<const uint32_t *>(raw) + reg::kMask, 0u);
        __asm__ volatile("dsb sy" ::: "memory"); /* or the line is still up when this returns */
    }
    (void)__atomic_fetch_add(&d.interrupts, 1u, __ATOMIC_RELAXED);
    d.gpu.signal();
}

/* ---- Threads. The ticket comes before the look, so a wake-up in between is not lost ---- */

void sleep_until(DeviceInterrupt &bell, uint32_t ticket, uint64_t time) noexcept {
    const uint64_t now = now_usec();
    if (time > now) (void)bell.sleep(ticket, time - now < kLongest ? uint32_t(time - now) : kLongest);
}
void gpu_thread(void *) {
    auto &d = *g_driver;
    for (;;) {
        const uint32_t ticket = d.gpu.ticket();
        sleep_until(d.gpu, ticket, d.scheduler.gpu_step());
    }
}
void finisher_thread(void *) {
    auto &d = *g_driver;
    for (;;) {
        const uint32_t ticket = d.finisher.ticket();
        sleep_until(d.finisher, ticket, d.scheduler.finisher_step());
    }
}
void grower_thread(void *) {
    auto &d = *g_driver;
    for (;;) {
        const uint32_t ticket = d.grower.ticket();
        if (!d.scheduler.grower_step()) sleep_until(d.grower, ticket, ~0ull);
    }
}

/* ---- Start ---- */

bool asked_for() noexcept {
    uint32_t which = 0u;
    return kpi_PE_parse_boot_argn("astro_gpu", &which, sizeof(which)) && which == 2u;
}

void read_info(Driver &d) noexcept {
    const auto r = [&](uint32_t at) noexcept { return d.registers.rd32(at); };
    g57_info &i = d.info;
    i.version = G57_VERSION, i.gpu_id = r(reg::kId);
    i.cores = r(reg::kCores), i.tiler_features = r(reg::kTilerFeatures), i.memory_features = r(0x10), i.core_features = r(0x8);
    i.thread_features = r(0xac), i.threads = r(0xa0), i.group_threads = r(0xa4), i.stacks = r(0x310);
    for (uint32_t n = 0u; n < 4u; ++n)
        i.texture_features[n] = r(0xb0u + 4u * n);
    d.pa_bits = r(reg::kMmuFeatures) >> 8 & 255u;
    i.memory_limit = kpi_max_mem / 4u / G57_PAGE * G57_PAGE;
    i.largest_memory = i.memory_limit < 1ull << 30 ? i.memory_limit : 1ull << 30;
}

/* The first job after each start runs in the kernel's own space, which has nothing but that job. The page comes as one for tables does: out of the
 * CPU's caches */
bool make_dummy(Driver &d) noexcept {
    if (!d.space.lock.good() || !d.space.init(d.os, d.pa_bits) || !d.os.table_page(d.dummy) || !d.os.table_page(d.zeros)) return false;
    for (uint32_t i = 0u; i < G57_PAGE / 8u; ++i)
        d.zeros.cpu[i] = 0u;
    write_dummy(reinterpret_cast<volatile uint32_t *>(d.dummy.cpu), G57_LOWEST);
    __asm__ volatile("dsb sy" ::: "memory");
    return d.space.reserve(d.range, G57_LOWEST, G57_PAGE, false) == Error::Ok &&
           d.space.enter(d.range, 0u, &d.dummy.pa, 1u, Access::Read) == Error::Ok;
}

/* Waits for IOSurface, which starts when it likes, so this is a thread of its own. What a row of a surface has to be a multiple of is said before any program
 * can find this driver, as Apple's GPU drivers do it. It can't be taken back, and is for surfaces that are made later */
void publisher_thread(void *) {
    constexpr uint32_t kRows = 64u, kAsItIs = ~0u;
    OSDictionary *const match = kpi_IOService_serviceMatching("IOSurfaceRoot", nullptr);
    IOService *const root = match ? reinterpret_cast<IOService *(*)(OSDictionary *, uint64_t)>(G57_WAIT_FOR_SERVICE)(match, ~0ull) : nullptr;
    if (match) kpi_OSObject_release(reinterpret_cast<const OSObject *>(match));
    if (root) {
        reinterpret_cast<void (*)(IOService *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t)>(G57_SURFACE_LIMITS)(root, 0u, kRows - 1u, kAsItIs, kAsItIs, kAsItIs);
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(root));
    }
    if (!root || !publish_service()) klog("[ASTRO-G57] no program can use it: %s\n", root ? "macOS does not take its service" : "there is no IOSurface");
}

/* Null, or why not. What was made until then stays: there is one driver, and it is made once */
const char *start() noexcept {
    auto &d = *g_driver;
    if (!d.registers.map(kRegisters, kRegisterBytes)) return "its registers can't be mapped";
    d.hardware.mask_all(); /* whoever ran before may have left something */
    d.powered = true;
    read_info(d);
    if (d.info.gpu_id >> 16 != kProduct) return "it is another GPU";
    if (!d.gpu.enable() || !d.finisher.enable() || !d.grower.enable()) return "no memory";
    for (int n = 0; n < 3; ++n)
        if (!take_interrupt(kNode, n, on_interrupt, const_cast<uint32_t *>(&kRawOf[n]))) return "no interrupts";
    if (!make_dummy(d)) return "no memory for its own tables";
    uint32_t rests = 0u;
    const bool rest = kpi_PE_parse_boot_argn("astro_gpurest", &rests, sizeof(rests)) && rests == 1u;
    if (!d.scheduler.init(kpi_max_mem / 2u, d.info.memory_limit, d.space.root(), G57_LOWEST, rest ? kRest : ~0ull)) return "no scheduler";
    if (!kpi_IOCreateThread(gpu_thread, nullptr) || !kpi_IOCreateThread(finisher_thread, nullptr) || !kpi_IOCreateThread(grower_thread, nullptr)) return "no threads";
    d.running = true;
    return kpi_IOCreateThread(publisher_thread, nullptr) ? nullptr : "no thread for its service";
}

} // namespace

/* ---- What the other parts ask for ---- */

/* Another source may be unmasked meanwhile, and its handler wakes this too. So it looks again each time */
bool KernelOs::until(uint32_t raw, uint32_t bits, uint32_t us) noexcept {
    auto &d = *g_driver;
    for (const uint64_t end = now() + us;;) {
        const uint32_t ticket = d.gpu.ticket();
        const uint64_t time = now(); /* before the look: a thread that had no core for long still sees what has come */
        const bool there = d.registers.rd32(raw) & bits;
        if (there || time >= end) return there;
        d.registers.wr32(raw + reg::kMask, bits);
        (void)d.gpu.sleep(ticket, uint32_t(end - time));
        d.registers.wr32(raw + reg::kMask, 0u);
    }
}

bool KernelOs::power(bool on) noexcept {
    auto &d = *g_driver;
    if (!on) {
        {
            Quiet quiet;
            d.powered = false;
        }
        clocks_known(); /* who finds its PLL off at the first look leaves all clocks alone */
        return gpu_power(false);
    }
    if (!gpu_power(true)) return false;
    Quiet quiet;
    return d.powered = true;
}
void KernelOs::busy(bool on) noexcept { on ? gpu_begins() : gpu_ends(); }

Woken KernelOs::sleep(const void *on, Lock &l, uint64_t until_us) noexcept {
    void *const event = const_cast<void *>(on);
    int result;
    if (until_us == ~0ull) {
        result = kpi_IOLockSleep(l.lock, event, kThreadAbortsafe);
    } else {
        const uint64_t time = now();
        if (until_us <= time) return Woken::TimedOut;
        uint64_t begin = 0u, delta = 0u;
        kpi_clock_get_uptime(&begin);
        const uint64_t us = until_us - time, most = 1ull << 50; /* or it would overflow as nanoseconds */
        kpi_nanoseconds_to_absolutetime((us < most ? us : most) * 1000u, &delta);
        result = kpi_IOLockSleepDeadline(l.lock, event, begin + delta, kThreadAbortsafe);
    }
    return result == kThreadAwakened ? Woken::Yes : result == 1 ? Woken::TimedOut : Woken::Aborted;
}
void KernelOs::wake_gpu() noexcept { g_driver->gpu.signal(); }
void KernelOs::wake_finisher() noexcept { g_driver->finisher.signal(); }
void KernelOs::wake_grower() noexcept { g_driver->grower.signal(); }

bool KernelOs::may_log() noexcept {
    auto &d = *g_driver;
    const uint64_t time = now();
    if (time - __atomic_load_n(&d.log_from, __ATOMIC_RELAXED) >= kLogTime) { /* two threads at once: then there are a few lines more */
        __atomic_store_n(&d.log_from, time, __ATOMIC_RELAXED);
        const uint32_t lines = __atomic_exchange_n(&d.log_lines, 0u, __ATOMIC_RELAXED);
        if (lines > kLogLines) klog("[ASTRO-G57] %u more lines left out\n", lines - kLogLines);
    }
    return __atomic_fetch_add(&d.log_lines, 1u, __ATOMIC_RELAXED) < kLogLines;
}

} // namespace astro::g57

namespace astro {
using namespace malum;

bool prepare_g57() noexcept {
    if (!g57::asked_for()) return false;
    IORegistryEntry *const node = kpi_IOBSDRegistryEntryForDeviceTree(g57::kNode);
    if (!node) return klog("[ASTRO-G57] there is no such GPU here\n"), false;
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(node));
    if (!prepare_gpu_power() || !gpu_power(true)) return klog("[ASTRO-G57] NOT started: no power\n"), false;
    void *const memory = kpi_IOMallocData(sizeof(g57::Driver));
    if (!memory) return klog("[ASTRO-G57] NOT started: no memory\n"), false;
    ram_zero(memory, sizeof(g57::Driver));
    auto *const d = new (memory, g57::Here{}) g57::Driver;
    d->power_lock = kpi_IOSimpleLockAlloc();
    if (!d->power_lock || !d->scheduler.work.good()) return klog("[ASTRO-G57] NOT started: no locks\n"), false;
    g57::g_driver = d;
    return true;
}

bool start_g57() noexcept {
    if (!g57::g_driver) return false;
    const char *const why = g57::start();
    if (why) return klog("[ASTRO-G57] NOT started: %s\n", why), false;
    const g57_info &i = g57::g_driver->info;
    klog("[ASTRO-G57] ready: GPU %x, cores %x, %llu MB for a program\n", i.gpu_id, i.cores, i.memory_limit >> 20);
    return true;
}

void stop_g57() noexcept {
    if (g57::g_driver && g57::g_driver->running) g57::g_driver->scheduler.halt();
}

} // namespace astro
