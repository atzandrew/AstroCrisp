// SPDX-License-Identifier: MIT
/* The kernel keeps a list of services that want to know about a panic: those with the property IOPlatformPanicAction, a priority, when they
 * are registered. In a panic it calls callPlatformFunction() of each with that name. At the first such call this one makes the EL2 stub
 * take the board back (boot/panic.h). Everything else may be broken by then: no locks here, no memory, no text. */
#include "astro_panic.hpp"
#include "../boot/panic.h"
#include "astro_addresses.h"
#include "irq_kernel.hpp"
#include "vma2_kpi.hpp"
#include "vma2_kpi_slots.hpp"

using namespace malum;

namespace astro {
namespace {

constexpr char kClass[] = "AstroPanicNotice", kAction[] = "IOPlatformPanicAction";
constexpr uint32_t kFirst = 1000u; /* before the others on the list */
constexpr uintptr_t kPanicBegin = 7u; /* kPEPanicBegin */
constexpr uint32_t kUnsupported = 0xe00002c7u;
using Call = uint32_t (*)(void *, const void *, bool, void *, void *, void *, void *);
CustomMetaClass g_meta{};
IOService *g_service = nullptr;
const void *g_action = nullptr;

OSObject *no_object(const OSMetaClass *) noexcept {
    return nullptr;
}
const OSMetaClass *class_of(const void *) noexcept {
    return g_meta.as_meta();
}
void stays(void *) noexcept {}

/* For the list, the four are: the priority, what happens, and two about that */
uint32_t call(void *self, const void *name, bool wait, void *a, void *what, void *c, void *d) noexcept {
    if (name != g_action || !name) return reinterpret_cast<Call>(kpi_vtable_IOService[2 + ASTRO_SLOT_CALL_PLATFORM])(self, name, wait, a, what, c, d);
    if (reinterpret_cast<uintptr_t>(what) != kPanicBegin) return kUnsupported;
    __asm__ volatile("dsb sy\n\thvc %0" ::"i"(PANIC_CALL) : "x0", "memory");
    return 0u;
}

} // namespace

bool start_panic_notice() noexcept {
    if (g_service) return true;
    const uint32_t bytes = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOService);
    IOService *const resources = kpi_IOService_getResourceService();
    g_action = reinterpret_cast<const void *(*)(const char *)>(ASTRO_SYMBOL_WITH_STRING)(kAction);
    if (!g_action || !resources || !bytes || bytes > 0x1000u) return false;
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
    set_vslot(slots, ASTRO_SLOT_CALL_PLATFORM, call);
    mem_zero(service, bytes);
    kpi_IOService_ctor(service, g_meta.as_meta());
    install_vptr(service, slots);
    kpi_OSMetaClass_instanceConstructed(g_meta.as_meta());
    if (!kpi_IOService_init(service, nullptr)) return false;
    kpi_IORegistryEntry_setName(service, kClass, nullptr);
    kpi_IORegistryEntry_setPropStr(service, "IOClass", kClass);
    kpi_IORegistryEntry_setPropU64(service, kAction, kFirst, 32u);
    if (!kpi_IOService_attach(service, resources) || !kpi_IOService_start(service, resources)) return false;
    kpi_IOService_registerService(service, 0u); /* puts it on the list */
    g_service = service;
    klog("[ASTRO-PANIC] the EL2 stub hears of a panic\n");
    if (int test = 0; kpi_PE_parse_boot_argn("astro_panic", &test, sizeof(test)) && test == 1) /* a test of all this */
        reinterpret_cast<void (*)(const char *, ...)>(ASTRO_PANIC)("astro_panic=1 wants it");
    return true;
}

} // namespace astro
