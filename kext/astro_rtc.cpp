// SPDX-License-Identifier: MIT
/* The time of day from the PMIC's clock, as macOS's IORTC. It is only read: what macOS sets stays in macOS, and the clock keeps the time
 * that Linux gives it. Until this driver starts, macOS has a clock that is only a page of memory (boot/pack.py), because the kernel waits
 * for one early on. How it is replaced is after Malum's rtc_bcm2712.cpp. */
#include "astro_rtc.hpp"
#include "astro_pwrap.hpp"
#include "platform_helpers.hpp"
#include "rtc_policy.hpp"
#include "rtc_time.hpp"
#include "vma2_kpi.hpp"

using namespace malum;

namespace astro {
namespace {

constexpr uint32_t kBytes = 0x200u, kSeconds = 0x592u;
constexpr uint32_t kEvenIfOpen = 1u; /* kIOServiceRequired */

CustomMetaClass g_meta{};
IOService *g_clock = nullptr;
uint32_t g_not_stored = 0u;

/* 0 if the PMIC does not answer or has no sensible date */
uint64_t now() noexcept {
    for (uint32_t tries = 0u; tries < 3u; ++tries) {
        uint16_t at[kRtcRegisters]{}, again = 0u;
        for (uint32_t i = 0u; i < kRtcRegisters; ++i)
            if (!pmic::read(kSeconds + 2u * i, at[i])) return 0u;
        if (!pmic::read(kSeconds, again)) return 0u;
        if ((again & 0x3fu) < (at[0] & 0x3fu)) continue; /* a minute has ended meanwhile */
        const uint64_t seconds = rtc_seconds(at);
        return seconds <= UINT32_MAX && rtc::epoch_plausible(uint32_t(seconds)) ? seconds : 0u;
    }
    return 0u;
}

const OSMetaClass *meta(const void *) noexcept {
    return g_meta.as_meta();
}
OSObject *no_object(const OSMetaClass *) noexcept {
    return nullptr;
}
void stays(void *) noexcept {}
long get_gmt(void *) noexcept {
    return long(now());
}
/* The second number is in nanoseconds (Malum's rtc_boot.cpp). The clock has none to give */
void get_utc(void *, unsigned long *seconds, unsigned int *nanoseconds) noexcept {
    if (seconds) *seconds = now();
    if (nanoseconds) *nanoseconds = 0u;
}
void not_stored() noexcept {
    kpi_IORegistryEntry_setPropU64(g_clock, "RTCNotStored", __atomic_add_fetch(&g_not_stored, 1u, __ATOMIC_RELAXED), 32u);
}
void set_gmt(void *, long) noexcept {
    not_stored();
}
void set_utc(void *, unsigned long, unsigned int) noexcept {
    not_stored();
}
void set_alarm(void *, uint32_t) noexcept {}

void retire_others() noexcept {
    for (uint32_t i = 0u; i < 4u; ++i) {
        OSDictionary *const match = kpi_IOService_serviceMatching("IORTC", nullptr);
        IOService *const other = match ? kpi_IOService_copyMatchingService(match) : nullptr;
        if (match) kpi_OSObject_release(reinterpret_cast<const OSObject *>(match));
        /* The reference is kept: Apple's PL031 driver leaves two sysctls behind that point to it */
        if (!other || !kpi_IOService_terminate(other, kEvenIfOpen)) return;
    }
}

IOService *create() noexcept {
    void *const mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    const bool known = g_meta.init("AstroRTC", &kpi_gMetaClass_IORTC, kBytes, no_object);
    if (mod) kpi_OSMetaClass_postModLoad(mod);
    uint64_t *const slots = known ? clone_vtable(kpi_vtable_IORTC, kpi::kVtableSlotsIORTC) : nullptr;
    void *const memory = slots ? kpi_IOMallocData(kBytes) : nullptr;
    if (!memory) return nullptr;
    set_vslot(slots, kpi::kSlotDtorD1, stays);
    set_vslot(slots, kpi::kSlotDtorD0, stays);
    set_vslot(slots, kpi::kSlotGetMetaClass, meta);
    set_vslot(slots, kpi::kSlotRtcGetGMTTimeOfDay, get_gmt);
    set_vslot(slots, kpi::kSlotRtcSetGMTTimeOfDay, set_gmt);
    set_vslot(slots, kpi::kSlotRtcGetUTCTimeOfDay, get_utc);
    set_vslot(slots, kpi::kSlotRtcSetUTCTimeOfDay, set_utc);
    set_vslot(slots, kpi::kSlotRtcSetAlarmEnable, set_alarm);
    mem_zero(memory, kBytes);
    auto *const clock = static_cast<IOService *>(memory);
    kpi_IORTC_ctor(clock, g_meta.as_meta());
    install_vptr(clock, slots);
    kpi_OSMetaClass_instanceConstructed(g_meta.as_meta());
    if (!kpi_IOService_init(clock, nullptr)) return nullptr;
    kpi_IORegistryEntry_setName(clock, "AstroRTC", nullptr);
    kpi_IORegistryEntry_setPropStr(clock, "IOClass", "AstroRTC");
    return clock;
}

} // namespace

/* Before the first process, so that nobody sees the time jump. Any failure leaves the clock that is there */
bool start_rtc() noexcept {
    int enable = 0;
    if (!kpi_PE_parse_boot_argn("astro_power", &enable, sizeof(enable)) || enable != 1 || !pmic::start()) return false;
    const uint64_t seconds = now();
    if (!seconds) {
        klog("[ASTRO-RTC] the PMIC has no sensible date\n");
        return false;
    }
    IOService *const resources = kpi_IOService_getResourceService();
    IOService *const clock = resources ? create() : nullptr;
    if (!clock) return false;
    g_clock = clock;
    retire_others();
    if (!kpi_IOService_attach(clock, resources) || !kpi_IOService_start(clock, resources)) {
        klog("[ASTRO-RTC] macOS does not take the clock\n");
        return false;
    }
    kpi_IOService_registerService(clock, 0u);
    kpi_IOService_publishResource("IORTC", reinterpret_cast<OSObject *>(clock));
    kpi_clock_initialize_calendar();
    klog("[ASTRO-RTC] the time is from the PMIC: %llu\n", seconds);
    return true;
}

} // namespace astro
