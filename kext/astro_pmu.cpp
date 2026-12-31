// SPDX-License-Identifier: MIT
/* The service for the board's power management chip, a MediaTek MT6359P: which chip it is, and that it is the primary one. On a Mac that is no
 * virtual machine, watchdogd does not work without such a service: it wants to leave there how far macOS has started. The MT6359P has no
 * place for that, and this driver writes nothing to the chip, so that is refused, by what IORegistryEntry does with setProperties
 * anyway; watchdogd writes it down and goes on. */
#include "astro_pmu.hpp"
#include "astro_pwrap.hpp"
#include "irq_kernel.hpp"
#include "vma2_kpi.hpp"
#include "vma2_kpi_slots.hpp"

using namespace malum;

namespace astro {
namespace {

constexpr char kClass[] = "AstroMT6359P";
constexpr uint32_t kChipId = 0x8u; /* HWCID */
CustomMetaClass g_meta{};
IOService *g_service = nullptr;

OSObject *no_object(const OSMetaClass *) noexcept {
    return nullptr;
}
const OSMetaClass *class_of(const void *) noexcept {
    return g_meta.as_meta();
}
void stays(void *) noexcept {}

} // namespace

bool start_pmu() noexcept {
    if (g_service) return true;
    int enable = 0;
    uint16_t id = 0u;
    if (!kpi_PE_parse_boot_argn("astro_pmu", &enable, sizeof(enable)) || enable != 1) return false;
    if (!pmic::start() || !pmic::read(kChipId, id)) return false; /* start(): it is an MT6359P */
    const uint32_t bytes = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOService);
    IOService *const resources = kpi_IOService_getResourceService();
    if (!resources || !bytes || bytes > 0x1000u) return false;
    void *const mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit"); /* a new class has to belong to a kext that macOS knows */
    if (!mod) return false;
    const bool made = g_meta.init(kClass, &kpi_gMetaClass_IOService, bytes, no_object);
    if (kpi_OSMetaClass_postModLoad(mod) || !made) return false;
    uint64_t *const slots = clone_vtable(kpi_vtable_IOService, kpi::kVtableSlotsIOService);
    auto *const service = slots ? static_cast<IOService *>(kpi_IOMallocData(bytes)) : nullptr;
    if (!service) return false;
    set_vslot(slots, kpi::kSlotDtorD1, stays);
    set_vslot(slots, kpi::kSlotDtorD0, stays);
    set_vslot(slots, kpi::kSlotGetMetaClass, class_of);
    mem_zero(service, bytes);
    kpi_IOService_ctor(service, g_meta.as_meta());
    install_vptr(service, slots);
    kpi_OSMetaClass_instanceConstructed(g_meta.as_meta());
    if (!kpi_IOService_init(service, nullptr)) return false;
    kpi_IORegistryEntry_setName(service, kClass, nullptr);
    kpi_IORegistryEntry_setPropStr(service, "IOClass", kClass);
    kpi_IORegistryEntry_setPropStr(service, "Manufacturer", "MediaTek");
    kpi_IORegistryEntry_setPropStr(service, "Model", "MT6359P");
    kpi_IORegistryEntry_setPropU64(service, "ChipID", id, 16u);
    kpi_IORegistryEntry_setPropU64(service, "IOPMUPrimary", 1u, 32u); /* watchdogd compares it with the number 1, and true is not that */
    if (!kpi_IOService_attach(service, resources) || !kpi_IOService_start(service, resources)) return false;
    kpi_IOService_registerService(service, 0u);
    g_service = service;
    klog("[ASTRO-PMU] the MT6359P, chip %x, is the primary power management chip\n", uint32_t(id));
    return true;
}

} // namespace astro
