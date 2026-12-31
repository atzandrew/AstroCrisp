// SPDX-License-Identifier: MIT
/* The watchdog of the MT6873 (TOPRGU) for macOS. LK or the EL2 stub has switched it on; it restarts the board when nobody has fed it for 31 seconds.
 * A thread of this driver feeds it, so it means that macOS's scheduler, its clock and its timers work. Nothing but the register for feeding is written.
 *
 * The other half is the service that watchdogd looks for: watchdogd watches macOS's services, and this watches watchdogd. */
#include "astro_watchdog.hpp"
#include "../boot/watchdog.h"
#include "astro_addresses.h" /* made by build.py */
#include "astro_pmu.hpp"
#include "irq_kernel.hpp"
#include "vma2_kpi.hpp"
#include "vma2_kpi_slots.hpp"
#include "watchdog.hpp"

using namespace malum;

namespace astro {
namespace {

using namespace watchdog;

constexpr uint32_t kFeed = 0x008u, kFood = 0x1971u; /* WDT_RST and its key in Linux's mtk_wdt.c */
constexpr char kService[] = "IOWatchdog", kClient[] = "IOWatchdogUserClient", kMayUse[] = "com.apple.private.iowatchdog.user-access";

uintptr_t g_registers = 0u;
uint32_t g_seconds = 0u;
bool g_defanged = true;
CustomMetaClass g_service_meta{}, g_client_meta{};
IOService *g_service = nullptr;
uint64_t *g_client_slots = nullptr;
uint32_t g_client_bytes = 0u;
IOLock *g_lock = nullptr;
constinit Checkins g_checkins{}; /* with the lock */
void *g_owner = nullptr;         /* the client whose words count; with the lock */

[[noreturn]] void panic(const char *text) noexcept {
    /* The kernel takes what belongs to "%s" from the stack, and our compiler puts it there only once x0 to x7 are full */
    using Panic = void (*)(const char *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, const char *);
    reinterpret_cast<Panic>(ASTRO_PANIC)("%s", 0u, 0u, 0u, 0u, 0u, 0u, 0u, text);
    __builtin_unreachable();
}

/* From the EL2 stub, which knows the board. Its seconds, or 0 */
uint32_t take_over(uint64_t &registers) noexcept {
    register uint64_t x0 __asm__("x0") = 1u;
    register uint64_t x1 __asm__("x1") = 0u;
    __asm__ volatile("hvc %2" : "+r"(x0), "+r"(x1) : "i"(WATCHDOG_CALL) : "memory");
    registers = x1;
    return uint32_t(x0);
}

void feed() noexcept {
    *reinterpret_cast<volatile uint32_t *>(g_registers + kFeed) = kFood;
    __asm__ volatile("dsb sy" ::: "memory");
}

/* astro_watchdog_test, for a test only: 20 seconds after the start, or astro_watchdog_after, 1 is a panic, and 2 stops all cores, so that only the watchdog can help */
int g_test = 0;
uint32_t g_test_after = 20u;
[[noreturn]] void stop_core(void *) {
    (void)kpi_ml_set_interrupts_enabled(false);
    for (;;) __asm__ volatile("wfe");
}
void test(uint64_t since) noexcept {
    if (!g_test || now_usec() - since < g_test_after * uint64_t{1000000u}) return;
    klog("[ASTRO-WATCHDOG] test %d\n", g_test);
    kpi_IOSleep(500u);
    if (g_test == 1) panic("a test of the watchdog driver");
    for (uint32_t n = 0u; n < 16u; ++n) (void)kpi_IOCreateThread(stop_core, nullptr); /* a core that has one takes no other */
    stop_core(nullptr);
}

/* Nothing here may wait for memory or for a lock that somebody else holds for long */
void feeder(void *) {
    const uint32_t pause = period_ms(g_seconds);
    const uint64_t start = now_usec();
    uint64_t before = start;
    uint32_t longest = pause + 1000u;
    bool said = false;
    for (;;) {
        kpi_IOSleep(pause);
        feed();
        test(start);
        const uint64_t now = now_usec();
        if (const uint32_t gap = uint32_t((now - before) / 1000u); gap > longest) klog("[ASTRO-WATCHDOG] fed after %u ms\n", longest = gap);
        before = now;
        kpi_IOLockLock(g_lock);
        const bool late = g_checkins.late(now);
        kpi_IOLockUnlock(g_lock);
        if (late && !g_defanged) panic("userspace watchdog timeout: no successful checkins from watchdogd in 240 seconds");
        if (late != said) klog("[ASTRO-WATCHDOG] watchdogd %s\n", late ? "has been silent for 240 seconds" : "speaks again");
        said = late;
    }
}

/* ---- What watchdogd calls ---- */

IOReturn call(void *self, uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *) noexcept {
    if (!a) return kIOReturnBadArgument;
    static uint32_t shown;
    const uint64_t now = now_usec();
    switch (selector) {
    case kCheckEnabled:
    case kCheckDefanged:
        if (a->scalarOutputCount != 1u || !a->scalarOutput) return kIOReturnBadArgument;
        a->scalarOutput[0] = selector == kCheckEnabled || g_defanged;
        return kIOReturnSuccess;
    case kCheckin:
    case kDisable:
    case kEnable:
        kpi_IOLockLock(g_lock);
        g_owner = self;
        if (selector == kCheckin) g_checkins.checkin(now);
        else if (selector == kEnable) g_checkins.enable(now);
        else g_checkins.disable();
        kpi_IOLockUnlock(g_lock);
        if (shown < 4u) ++shown, klog("[ASTRO-WATCHDOG] watchdogd %s\n", selector == kCheckin ? "checks in" : selector == kEnable ? "watches" : "does not watch");
        return kIOReturnSuccess;
    case kPanic: {
        if (a->structureInputSize != kPanicBytes || !a->structureInput) return kIOReturnBadArgument;
        static char text[256]; /* there is only one panic */
        const auto *const from = static_cast<const char *>(a->structureInput);
        uint32_t n = 0u;
        for (; n < sizeof(text) - 1u && from[n]; ++n) text[n] = from[n];
        text[n] = 0;
        klog("[ASTRO-WATCHDOG] watchdogd wants a panic: %s\n", text);
        if (g_defanged) return kIOReturnUnsupported;
        panic(text);
    }
    case kCheckIoKitMonitoring:
        if (a->structureOutputSize != 2u || !a->structureOutput) return kIOReturnBadArgument;
        static_cast<uint8_t *>(a->structureOutput)[0] = 0u;
        static_cast<uint8_t *>(a->structureOutput)[1] = 0u;
        return kIOReturnSuccess;
    default:
        return kIOReturnUnsupported;
    }
}

void leave(void *self) noexcept {
    kpi_IOLockLock(g_lock);
    if (g_owner == self) g_owner = nullptr, g_checkins.gone();
    kpi_IOLockUnlock(g_lock);
}
IOReturn close(void *self) noexcept {
    leave(self);
    return kpi_IOService_terminate(static_cast<IOService *>(self), 0u) ? kIOReturnSuccess : kIOReturnError;
}
void destroy(void *self) noexcept {
    leave(self);
    reinterpret_cast<void (*)(void *)>(kpi_vtable_IOUserClient[2 + kpi::kSlotDtorD1])(self);
    kpi_IOFreeData(self, g_client_bytes);
}

IOReturn open(void *self, task_t task, void *security, uint32_t type, OSDictionary *properties, IOUserClient **out) noexcept {
    if (!out) return kIOReturnBadArgument;
    *out = nullptr;
    if (self != g_service || type != kOpenType) return kIOReturnUnsupported;
    if (!task || !reinterpret_cast<bool (*)(task_t, const char *)>(ASTRO_TASK_HAS_ENTITLEMENT)(task, kMayUse)) return kIOReturnNotPrivileged;
    auto *const client = static_cast<IOService *>(kpi_IOMallocData(g_client_bytes));
    if (!client) return kIOReturnNoMemory;
    mem_zero(client, g_client_bytes);
    kpi_IOUserClient_ctor(client, g_client_meta.as_meta());
    install_vptr(client, g_client_slots);
    kpi_OSMetaClass_instanceConstructed(g_client_meta.as_meta());
    if (kpi_IOUserClient_initWithTask4(client, task, security, type, properties) && kpi_IOService_attach(client, g_service)) {
        if (kpi_IOService_start(client, g_service)) {
            *out = reinterpret_cast<IOUserClient *>(client);
            return kIOReturnSuccess;
        }
        kpi_IOService_detach(client, g_service);
    }
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(client));
    return kIOReturnError;
}
IOReturn open_basic(void *self, task_t task, void *security, uint32_t type, IOUserClient **out) noexcept {
    return open(self, task, security, type, nullptr, out);
}

OSObject *no_object(const OSMetaClass *) noexcept {
    return nullptr;
}
const OSMetaClass *service_class(const void *) noexcept {
    return g_service_meta.as_meta();
}
const OSMetaClass *client_class(const void *) noexcept {
    return g_client_meta.as_meta();
}
void stays(void *) noexcept {}

bool publish() noexcept {
    const uint32_t bytes = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOService);
    g_client_bytes = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOUserClient);
    IOService *const resources = kpi_IOService_getResourceService();
    if (!resources || !bytes || bytes > 0x1000u || !g_client_bytes || g_client_bytes > 0x1000u) return false;
    void *const mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit"); /* a new class has to belong to a kext that macOS knows */
    if (!mod) return false;
    const bool classes = g_service_meta.init(kService, &kpi_gMetaClass_IOService, bytes, no_object) &&
                         g_client_meta.init(kClient, &kpi_gMetaClass_IOUserClient, g_client_bytes, no_object);
    if (kpi_OSMetaClass_postModLoad(mod) || !classes) return false;
    uint64_t *const slots = clone_vtable(kpi_vtable_IOService, kpi::kVtableSlotsIOService);
    g_client_slots = clone_vtable(kpi_vtable_IOUserClient, kpi::kVtableSlotsIOUserClient);
    auto *const service = slots && g_client_slots ? static_cast<IOService *>(kpi_IOMallocData(bytes)) : nullptr;
    if (!service) return false;
    set_vslot(slots, kpi::kSlotDtorD1, stays);
    set_vslot(slots, kpi::kSlotDtorD0, stays);
    set_vslot(slots, kpi::kSlotGetMetaClass, service_class);
    set_vslot(slots, kpi::kSlotNewUserClient4, open_basic);
    set_vslot(slots, kpi::kSlotNewUserClient5, open);
    set_vslot(g_client_slots, kpi::kSlotDtorD0, destroy);
    set_vslot(g_client_slots, kpi::kSlotGetMetaClass, client_class);
    set_vslot(g_client_slots, kpi::kSlotUCClientClose, close);
    set_vslot(g_client_slots, kpi::kSlotUCExternalMethod, call);
    mem_zero(service, bytes);
    kpi_IOService_ctor(service, g_service_meta.as_meta());
    install_vptr(service, slots);
    kpi_OSMetaClass_instanceConstructed(g_service_meta.as_meta());
    if (!kpi_IOService_init(service, nullptr)) return false;
    kpi_IORegistryEntry_setName(service, kService, nullptr);
    kpi_IORegistryEntry_setPropStr(service, "IOClass", kService);
    kpi_IORegistryEntry_setPropStr(service, "IOUserClientClass", kClient);
    kpi_IORegistryEntry_setPropStr(service, "Manufacturer", "MediaTek");
    kpi_IORegistryEntry_setPropU64(service, "TimeoutSeconds", g_seconds, 32u);
    kpi_IORegistryEntry_setPropBool(service, "OnlyReports", g_defanged);
    if (!kpi_IOService_attach(service, resources)) return false;
    g_service = service;
    if (!kpi_IOService_start(service, resources)) return false;
    kpi_IOService_registerService(service, 0u);
    return true;
}

} // namespace

bool start_watchdog() noexcept {
    int mode = 0;
    kpi_PE_parse_boot_argn("astro_watchdog", &mode, sizeof(mode));
    if (mode != 1 && mode != 2) return false;
    g_defanged = mode == 1;
    kpi_PE_parse_boot_argn("astro_watchdog_test", &g_test, sizeof(g_test));
    kpi_PE_parse_boot_argn("astro_watchdog_after", &g_test_after, sizeof(g_test_after));
    const auto off = [](const char *why) noexcept {
        klog("[ASTRO-WATCHDOG] the EL2 stub keeps the watchdog: %s\n", why);
        return false;
    };
    g_lock = kpi_IOLockAlloc();
    if (!g_lock) return off("no memory");
    uint64_t registers = 0u;
    g_seconds = take_over(registers);
    if (!g_seconds) return off("it does not feed it any more");
    g_registers = kpi_ml_io_map(registers, 0x1000u);
    if (!g_registers) return klog("[ASTRO-WATCHDOG] cannot map it: the board restarts in %u s\n", g_seconds), false;
    feed();
    /* From here on it is this driver's. If the thread does not start, the board restarts, as it should */
    if (!kpi_IOCreateThread(feeder, nullptr)) return klog("[ASTRO-WATCHDOG] no thread: the board restarts in %u s\n", g_seconds), false;
    klog("[ASTRO-WATCHDOG] macOS feeds the watchdog, which waits %u s\n", g_seconds);
    /* watchdogd takes the service only together with one for the power management chip: with this one alone it ends, and macOS with it */
    if (!start_pmu()) return klog("[ASTRO-WATCHDOG] nothing for watchdogd: no service for the power management chip\n"), false;
    if (!publish()) return klog("[ASTRO-WATCHDOG] macOS does not take the service for watchdogd\n"), false;
    klog("[ASTRO-WATCHDOG] watchdogd %s\n", g_defanged ? "may only say what it sees" : "may end services, and macOS");
    return true;
}

} // namespace astro
