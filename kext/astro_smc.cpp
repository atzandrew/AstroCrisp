// SPDX-License-Identifier: MIT
/* The service from which macOS's programs have a Mac's sensor values (AppleSMC, with libSMC). This phone has no such controller. Its own sensors are
 * what is in here, and nothing else: no fans, no made-up values, nothing that can be written.
 *
 * macOS needs the service to be there: PerfPowerServices asks for one name after the other until libSMC says that the list is at its end. Without the
 * service every call fails, and it goes on for ever, with one core.
 *
 * AstroSMC is a subclass of AppleSMC, as are Apple's own drivers for its controllers. A program's connection is macOS's own AppleSMCClient, which
 * checks what the program may do and then has one function of its service answer (smcHandleYPCEvent); that is ours. AppleSMC::start is left out: it looks
 * for the controller and its firmware. The start of its parent, AppleSMCFamily, makes only a list and a lock. */
#include "astro_smc.hpp"
#include "astro_addresses.h"
#include "platform_helpers.hpp"
#include "smc_calls.hpp"
#include "vma2_kpi.hpp"
#include "vma2_kpi_slots.hpp"

using namespace malum;

namespace astro::smc {
namespace {

/* AppleSMC::init writes up to byte 1433 */
constexpr uint32_t kLeast = 1440u, kMost = 0x2000u, kFamily = ASTRO_SMC_FAMILY_SLOTS, kAll = kpi::kVtableSlotsAppleSMC;
static_assert(kFamily > kpi::kVtableSlotsIOService && kAll > kFamily && ASTRO_SMC_SLOT_ANSWER >= kpi::kVtableSlotsIOService);

CustomMetaClass g_meta{};
const Key *g_keys = nullptr;
uint32_t g_count = 0u;
Read g_read = nullptr;

OSObject *no_object(const OSMetaClass *) noexcept {
    return nullptr;
}
void stays(void *) noexcept {}
const OSMetaClass *meta(const void *) noexcept {
    return g_meta.as_meta();
}
/* For drivers that want something of the controller. Its lowest byte is not 0, which says no in both kinds of answers that these functions have */
IOReturn no_controller(void *) noexcept {
    return kIOReturnUnsupported;
}
const OSObject *no_property(void *, const char *) noexcept {
    return nullptr;
}

/* Several programs at a time. AppleSMC's own needs what its start makes */
IOReturn answer_client(void *, const void *in, void *out, uint32_t size, uint64_t *) noexcept {
    return answer(in, out, size, g_keys, g_count, g_read) ? kIOReturnSuccess : kIOReturnBadArgument;
}

/* Programs find it by its class. Apple's drivers for a real controller must not: they would call what is not there. A driver's table says whose it is */
bool matches(void *, OSDictionary *table) noexcept {
    const auto *const t = reinterpret_cast<const OSObject *>(table);
    return !table || (!kpi_OSDictionary_getObject(t, "CFBundleIdentifier") && !kpi_OSDictionary_getObject(t, "IOClass"));
}
bool matches_score(void *, OSDictionary *table, int32_t *) noexcept {
    return matches(nullptr, table);
}

} // namespace

bool publish(const Key *keys, uint32_t count, Read read) noexcept {
    uint32_t on = 1u;
    if (g_keys || (kpi_PE_parse_boot_argn("astro_smc", &on, sizeof(on)) && !on)) return false;
    const auto off = [](const char *why) noexcept {
        klog("[ASTRO-SMC] no service: %s\n", why);
        return false;
    };
    if (kpi_OSKextLoadKextWithIdentifier("com.apple.driver.AppleSMC")) return off("macOS has not loaded its class");
    const uint32_t bytes = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_AppleSMC);
    if (bytes < kLeast || bytes > kMost) return off("the class is not as expected");
    void *const mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit"); /* a new class has to belong to a kext that macOS knows */
    const bool known = g_meta.init("AstroSMC", &kpi_gMetaClass_AppleSMC, bytes, no_object);
    if (mod) kpi_OSMetaClass_postModLoad(mod);
    if (!known) return off("macOS does not take the class");

    /* The parent's functions up to where the controller's begin. What AppleSMC changes in those needs its start, too */
    const auto *const family = reinterpret_cast<const uint64_t *>(ASTRO_SMC_FAMILY_VTABLE);
    auto *const table = static_cast<uint64_t *>(kpi_IOMallocData((kAll + 2u) * sizeof(uint64_t)));
    void *const memory = kpi_IOMallocData(bytes);
    if (!table || !memory) return off("no memory");
    for (uint32_t i = 0u; i < kAll + 2u; ++i)
        table[i] = i < kpi::kVtableSlotsIOService + 2u ? family[i] : reinterpret_cast<uint64_t>(no_controller);
    uint64_t *const slots = table + 2;
    set_vslot(slots, kpi::kSlotDtorD1, stays);
    set_vslot(slots, kpi::kSlotDtorD0, stays);
    set_vslot(slots, kpi::kSlotGetMetaClass, meta);
    set_vslot(slots, kpi::kSlotMatchPropertyTableScore, matches_score);
    set_vslot(slots, kpi::kSlotMatchPropertyTable, matches);
    set_vslot(slots, ASTRO_SMC_SLOT_ANSWER, answer_client);
    set_vslot(slots, ASTRO_SMC_SLOT_COPY, no_property);

    g_keys = keys;
    g_count = count;
    g_read = read;
    mem_zero(memory, bytes);
    auto *const service = static_cast<IOService *>(memory);
    reinterpret_cast<void (*)(void *, const OSMetaClass *)>(ASTRO_SMC_CTOR)(memory, g_meta.as_meta());
    install_vptr(service, slots);
    kpi_OSMetaClass_instanceConstructed(g_meta.as_meta());
    IOService *const resources = kpi_IOService_getResourceService();
    if (!resources || !reinterpret_cast<bool (*)(void *, OSDictionary *)>(ASTRO_SMC_INIT)(memory, nullptr)) return off("it does not start");
    kpi_IORegistryEntry_setName(service, "AstroSMC", nullptr);
    kpi_IORegistryEntry_setPropStr(service, "IOClass", "AstroSMC");
    kpi_IORegistryEntry_setPropStr(service, "IOUserClientClass", "AppleSMCClient"); /* IOService::newUserClient makes one */
    const auto start = reinterpret_cast<bool (*)(void *, IOService *)>(slots[kpi::kSlotStart]);
    if (!kpi_IOService_attach(service, resources) || !start(memory, resources)) return off("it does not start");
    kpi_IOService_registerService(service, 0u);
    klog("[ASTRO-SMC] %u temperatures for macOS's programs\n", count);
    return true;
}

} // namespace astro::smc
