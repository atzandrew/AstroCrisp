// SPDX-License-Identifier: MIT
/* An IOHIDDevice for the touchscreen and one for the keyboard. What macOS needs for one is after Malum's xhci_rp1.cpp. */
#include "astro_hid.hpp"
#include "platform_helpers.hpp"
#include "vma2_kpi.hpp"
#include "vma2_kpi_slots.hpp"

using namespace malum;

namespace astro {
namespace {

constexpr uint32_t kObjectBytes = 0x400u, kKindAt = 0x380u; /* behind macOS's part */
CustomMetaClass g_provider_meta{}, g_meta{};
IOService *g_provider = nullptr;
uint64_t *g_slots = nullptr;

const HidKind &kind_of(const void *self) noexcept {
    return **reinterpret_cast<const HidKind *const *>(static_cast<const uint8_t *>(self) + kKindAt);
}

OSObject *no_object(const OSMetaClass *) noexcept {
    return nullptr;
}
void stays(void *) noexcept {}
const OSMetaClass *provider_meta(const void *) noexcept {
    return g_provider_meta.as_meta();
}
const OSMetaClass *device_meta(const void *) noexcept {
    return g_meta.as_meta();
}
OSObject *transport(const void *) noexcept {
    return kpi_OSString_withCString("I2C");
}
OSObject *manufacturer(const void *) noexcept {
    return kpi_OSString_withCString("Planet Computers");
}
OSObject *product(const void *self) noexcept {
    return kpi_OSString_withCString(kind_of(self).product);
}
OSObject *vendor_id(const void *self) noexcept {
    return kpi_OSNumber_withNumber(kind_of(self).vendor, 32u);
}
OSObject *product_id(const void *self) noexcept {
    return kpi_OSNumber_withNumber(kind_of(self).id, 32u);
}
OSObject *usage_page(const void *self) noexcept {
    return kpi_OSNumber_withNumber(kind_of(self).page, 32u);
}
OSObject *usage(const void *self) noexcept {
    return kpi_OSNumber_withNumber(kind_of(self).usage, 32u);
}

IOBufferMemoryDescriptor *buffer(uint32_t size, uint8_t *&bytes) noexcept {
    IOBufferMemoryDescriptor *const memory = kpi_IOBufferMemoryDescriptor_withOptions(kIODirectionInOut, size, 1u);
    bytes = memory ? static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(memory)) : nullptr;
    return bytes ? memory : nullptr;
}

IOReturn report_descriptor(const void *self, IOMemoryDescriptor **out) noexcept {
    uint8_t *bytes = nullptr;
    const HidKind &kind = kind_of(self);
    IOBufferMemoryDescriptor *const memory = out ? buffer(kind.descriptor_bytes, bytes) : nullptr;
    if (!memory) return kIOReturnNoMemory;
    mem_copy(bytes, kind.descriptor, kind.descriptor_bytes);
    *out = reinterpret_cast<IOMemoryDescriptor *>(memory);
    return kIOReturnSuccess;
}

/* The classes and what the devices are attached to */
bool prepare() noexcept {
    if (g_slots) return true;
    IOService *const resources = kpi_IOService_getResourceService();
    if (!resources) return false;
    void *const mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    const bool classes = g_provider_meta.init("AstroI2C", &kpi_gMetaClass_IOService, 0x180u, no_object) &&
                         g_meta.init("AstroHID", &kpi_gMetaClass_IOHIDDevice, kObjectBytes, no_object);
    if (mod) kpi_OSMetaClass_postModLoad(mod);
    if (!classes) return false;

    uint64_t *const provider_slots = clone_vtable(kpi_vtable_IOService, kpi::kVtableSlotsIOService);
    uint64_t *const slots = clone_vtable(kpi_vtable_IOHIDDevice, kpi::kVtableSlotsIOHIDDevice);
    void *const memory = kpi_IOMallocData(0x180u);
    if (!provider_slots || !slots || !memory) return false;

    mem_zero(memory, 0x180u);
    set_vslot(provider_slots, kpi::kSlotDtorD1, stays);
    set_vslot(provider_slots, kpi::kSlotDtorD0, stays);
    set_vslot(provider_slots, kpi::kSlotGetMetaClass, provider_meta);
    auto *const provider = static_cast<IOService *>(memory);
    kpi_IOService_ctor(provider, g_provider_meta.as_meta());
    install_vptr(provider, provider_slots);
    kpi_OSMetaClass_instanceConstructed(g_provider_meta.as_meta());
    if (!kpi_IOService_init(provider, nullptr)) return false;
    kpi_IORegistryEntry_setName(provider, "AstroI2C", nullptr);
    kpi_IORegistryEntry_setPropStr(provider, "IOClass", "AstroI2C");
    if (!kpi_IOService_attach(provider, resources)) return false;
    kpi_IOService_start(provider, resources);
    kpi_IOService_registerService(provider, 0u);

    set_vslot(slots, kpi::kSlotDtorD1, stays);
    set_vslot(slots, kpi::kSlotDtorD0, stays);
    set_vslot(slots, kpi::kSlotGetMetaClass, device_meta);
    set_vslot(slots, kpi::kSlotHidNewTransportString, transport);
    set_vslot(slots, kpi::kSlotHidNewManufacturerString, manufacturer);
    set_vslot(slots, kpi::kSlotHidNewProductString, product);
    set_vslot(slots, kpi::kSlotHidNewVendorIDNumber, vendor_id);
    set_vslot(slots, kpi::kSlotHidNewProductIDNumber, product_id);
    set_vslot(slots, kpi::kSlotHidNewPrimaryUsageNumber, usage);
    set_vslot(slots, kpi::kSlotHidNewPrimaryUsagePageNumber, usage_page);
    set_vslot(slots, kpi::kSlotHidNewReportDescriptor, report_descriptor);
    g_provider = provider;
    g_slots = slots;
    return true;
}

} // namespace

/* One after the other: start_touch() is the only one that calls it */
bool Hid::publish(const HidKind &kind) noexcept {
    kind_ = kind;
    void *const memory = kpi_IOMallocData(kObjectBytes);
    if (!prepare() || !memory || !(report_ = buffer(kind.report_bytes, bytes_))) return false;
    mem_zero(memory, kObjectBytes);
    *reinterpret_cast<const HidKind **>(static_cast<uint8_t *>(memory) + kKindAt) = &kind_;
    kpi_IOHIDDevice_ctor(memory, g_meta.as_meta());
    install_vptr(memory, g_slots);
    kpi_OSMetaClass_instanceConstructed(g_meta.as_meta());
    if (!kpi_IOHIDDevice_init(memory, nullptr)) return false;
    auto *const service = static_cast<IOService *>(memory);
    kpi_IORegistryEntry_setName(service, kind.name, nullptr);
    kpi_IORegistryEntry_setPropStr(service, "IOClass", "AstroHID");
    kpi_IORegistryEntry_setPropStr(service, "Transport", "I2C");
    kpi_IORegistryEntry_setPropU64(service, "VendorID", kind.vendor, 32u);
    kpi_IORegistryEntry_setPropU64(service, "ProductID", kind.id, 32u);
    kpi_IORegistryEntry_setPropU64(service, "PrimaryUsagePage", kind.page, 32u);
    kpi_IORegistryEntry_setPropU64(service, "PrimaryUsage", kind.usage, 32u);
    kpi_IORegistryEntry_setPropStr(service, "HIDDefaultBehavior", "");
    kpi_IORegistryEntry_setPropBool(service, "Built-In", true);
    if (kind.display) kpi_IORegistryEntry_setPropStr(service, "displayUUID", kind.display);
    if (!kpi_IOService_attach(service, g_provider) || !kpi_IOHIDDevice_start(memory, g_provider)) return false;
    kpi_IOService_registerService(service, 0u);
    device_ = memory;
    return true;
}

void Hid::send(const uint8_t *report) noexcept {
    mem_copy(bytes_, report, kind_.report_bytes);
    __asm__ volatile("dsb ish" ::: "memory");
    (void)kpi_IOHIDDevice_handleReport(device_, static_cast<IOMemoryDescriptor *>(report_), 0u, 0u);
}

} // namespace astro
