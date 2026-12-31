// SPDX-License-Identifier: MIT
/* The backlight service of a built-in display. macOS's BrightnessControl.framework looks for a service with the property "backlight-control", reads its range from
 * IODisplayParameters and sets the property "brightness-nits", a 16.16 number. IOMobileFramebuffer.framework ties the first one to the built-in display.
 * The panel makes its own light, so there is no lamp: the level goes to the panel itself (DCS 51h). */
#include "astro_backlight.hpp"
#include "astro_addresses.h"
#include "astro_panel.hpp"
#include "platform_helpers.hpp"
#include "vma2_kpi.hpp"
#include "vma2_kpi_slots.hpp"

using namespace malum;

namespace astro {
namespace {

constexpr uint32_t kBytes = 0x200u;
/* Nobody has measured the panel. 400 nits is an estimate, and that its light follows the level in a straight line, too */
constexpr uint32_t kMaxNits = 400u, kMinNits = 2u, kFixedOne = 0x10000u;

CustomMetaClass g_meta{};
IOService *g_service = nullptr;
IOLock *g_lock = nullptr;

const OSMetaClass *meta(const void *) noexcept {
    return g_meta.as_meta();
}
OSObject *no_object(const OSMetaClass *) noexcept {
    return nullptr;
}
void stays(void *) noexcept {}

bool range(OSObject *in, const char *name, uint32_t min, uint32_t max, uint32_t value) noexcept {
    OSObject *const entry = kpi_OSDictionary_withCapacity(3u);
    if (!entry) return false;
    bool ok = true;
    const auto put = [&](const char *key, uint32_t n) noexcept {
        OSObject *const number = kpi_OSNumber_withNumber(n, 32u);
        ok = number && kpi_OSDictionary_setObject(entry, key, number) && ok;
        if (number) kpi_OSObject_release(number);
    };
    put("min", min);
    put("max", max);
    put("value", value);
    ok = ok && kpi_OSDictionary_setObject(in, name, entry);
    kpi_OSObject_release(entry);
    return ok;
}

/* What the brightness is, for whoever reads the properties */
bool publish(IOService *service, uint32_t nits_fixed) noexcept {
    OSObject *const all = kpi_OSDictionary_withCapacity(2u);
    if (!all) return false;
    const bool ok = range(all, "brightness", 0u, kFixedOne, nits_fixed / kMaxNits) &&
                    range(all, "BrightnessMilliNits", kMinNits * 1000u, kMaxNits * 1000u, uint32_t(uint64_t{nits_fixed} * 1000u / kFixedOne)) &&
                    kpi_IORegistryEntry_setPropObj(service, "IODisplayParameters", all);
    kpi_OSObject_release(all);
    return ok;
}

IOReturn set_properties(void *self, OSObject *properties) noexcept {
    if (!properties || !kpi_OSMetaClassBase_metaCast(properties, "OSDictionary")) return kIOReturnBadArgument;
    const OSObject *const nits = kpi_OSDictionary_getObject(properties, "brightness-nits");
    if (!nits) return kIOReturnUnsupported;
    if (!kpi_OSMetaClassBase_metaCast(nits, "OSNumber")) return kIOReturnBadArgument;
    /* A negative number is far too large here */
    const uint32_t asked = uint32_t(kpi_OSNumber_unsigned64BitValue(nits)), least = kMinNits * kFixedOne, most = kMaxNits * kFixedOne;
    if (asked > INT32_MAX) return kIOReturnBadArgument;
    const uint32_t fixed = asked < least ? least : asked > most ? most : asked;
    platform::ScopedIoLock guard(g_lock);
    panel::brightness(uint32_t((uint64_t{fixed} * panel::kBrightest + most / 2u) / most));
    static bool logged;
    if (!logged) klog("[ASTRO-DISPLAY] macOS sets the brightness: %u of %u nits\n", fixed / kFixedOne, kMaxNits);
    logged = true;
    return publish(static_cast<IOService *>(self), fixed) ? kIOReturnSuccess : kIOReturnNoMemory;
}

IOService *create() noexcept {
    void *const mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    const bool known = g_meta.init("AstroBacklight", &kpi_gMetaClass_IOService, kBytes, no_object);
    if (mod) kpi_OSMetaClass_postModLoad(mod);
    uint64_t *const slots = known ? clone_vtable(kpi_vtable_IOService, kpi::kVtableSlotsIOService) : nullptr;
    void *const memory = slots ? kpi_IOMallocData(kBytes) : nullptr;
    if (!memory) return nullptr;
    set_vslot(slots, kpi::kSlotDtorD1, stays);
    set_vslot(slots, kpi::kSlotDtorD0, stays);
    set_vslot(slots, kpi::kSlotGetMetaClass, meta);
    set_vslot(slots, ASTRO_SLOT_SET_PROPERTIES, set_properties);
    mem_zero(memory, kBytes);
    auto *const service = static_cast<IOService *>(memory);
    kpi_IOService_ctor(service, g_meta.as_meta());
    install_vptr(service, slots);
    kpi_OSMetaClass_instanceConstructed(g_meta.as_meta());
    if (!kpi_IOService_init(service, nullptr)) return nullptr;
    kpi_IORegistryEntry_setName(service, "backlight", nullptr);
    kpi_IORegistryEntry_setPropStr(service, "IOClass", "AstroBacklight");
    kpi_IORegistryEntry_setPropBool(service, "backlight-control", true);
    /* How much brighter than the white of ordinary pictures the panel can show some of them: not at all (1.0, 16.16). Without this macOS takes 2 */
    auto *const headroom = reinterpret_cast<OSObject *>(kpi_OSData_withBytes(&kFixedOne, sizeof(kFixedOne)));
    const bool told = headroom && kpi_IORegistryEntry_setPropObj(service, "EDRPotentialHeadroom", headroom);
    if (headroom) kpi_OSObject_release(headroom);
    return told ? service : nullptr;
}

} // namespace

/* After the panel's driver */
bool start_backlight() noexcept {
    g_lock = kpi_IOLockAlloc();
    IOService *const resources = kpi_IOService_getResourceService();
    IOService *const service = g_lock && resources ? create() : nullptr;
    const uint32_t now = uint32_t(uint64_t{panel::brightness()} * kMaxNits * kFixedOne / panel::kBrightest);
    if (!service || !publish(service, now) || !kpi_IOService_attach(service, resources) || !kpi_IOService_start(service, resources)) {
        klog("[ASTRO-DISPLAY] macOS cannot set the brightness\n");
        return false;
    }
    g_service = service;
    kpi_IOService_registerService(service, 0u);
    return true;
}

} // namespace astro
