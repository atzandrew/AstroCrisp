// SPDX-License-Identifier: MIT
/* The touchscreen as a mouse that says where it is: a finger moves the pointer there and holds the button. Only the first finger counts.
 *
 * It is a Goodix GT9897 at 0x5d of i2c0. Linux has switched it on and left it running, so it only has to be asked. What it says is
 * described in Linux's goodix_berlin_core.c; this is another implementation. The bus is used as boot/keyboard.h uses i2c8: with the
 * FIFO, 8 bytes at a time, without DMA. A read takes 0.3 ms, and the thread sleeps meanwhile.
 *
 * What macOS needs for a HID device is after Malum's xhci_rp1.cpp. */
#include "astro_touch.hpp"
#include "platform_helpers.hpp"
#include "vma2_kpi.hpp"
#include "vma2_kpi_slots.hpp"

using namespace malum;

namespace astro {
namespace {

constexpr uint32_t kPanelWidth = 1080u, kPanelHeight = 2340u, kChunk = 8u;
constexpr uint32_t kInfo = 0x10068u, kInfoMost = 512u;
constexpr uint32_t kObjectBytes = 0x400u;
constexpr uint32_t kIdleMs = 12u, kTouchedMs = 6u;

uintptr_t g_bus = 0u;
uint32_t g_touches = 0u; /* where the chip says what it feels */
void *g_device = nullptr;
IOMemoryDescriptor *g_report = nullptr;
uint8_t *g_report_bytes = nullptr;
CustomMetaClass g_provider_meta{}, g_meta{};

volatile uint16_t &bus(uint32_t offset) noexcept {
    return *reinterpret_cast<volatile uint16_t *>(g_bus + offset);
}
volatile uint8_t &fifo() noexcept {
    return *reinterpret_cast<volatile uint8_t *>(g_bus);
}

/* Writes the address and then `out` bytes of zeros, or reads `in` bytes there */
bool transfer(uint32_t address, uint32_t out, uint8_t *data, uint32_t in) noexcept {
    bus(0x10) = uint16_t(0x28u | (in ? 0x12u : 0u)); /* no DMA; with a read, a restart and a change of direction */
    bus(0x04) = 0x5du << 1;
    bus(0x0c) = 0x1f; /* old results */
    bus(0x08) = 0;    /* no interrupt */
    bus(0x38) = 1;    /* the FIFO is empty */
    bus(0x14) = uint16_t(4u + out);
    if (in) bus(0x44) = uint16_t(in);
    bus(0x18) = in ? 2 : 1;
    for (int32_t shift = 24; shift >= 0; shift -= 8)
        fifo() = uint8_t(address >> shift);
    for (uint32_t i = 0u; i < out; ++i)
        fifo() = 0u;
    bus(0x24) = 1;
    uint32_t result = 0u;
    for (uint32_t ms = 0u; !((result = bus(0x0c)) & 0xfu); ++ms) {
        if (ms == 20u) {
            bus(0x50) = 1; /* the controller's state, not its settings */
            bus(0x50) = 0;
            return false;
        }
        kpi_IOSleep(1u);
    }
    bus(0x0c) = uint16_t(result);
    if ((result & 0xfu) != 1u) return false;
    for (uint32_t i = 0u; i < in; ++i)
        data[i] = fifo();
    return true;
}

bool read(uint32_t address, uint8_t *data, uint32_t bytes) noexcept {
    for (uint32_t at = 0u; at < bytes; at += kChunk)
        if (!transfer(address + at, 0u, data + at, bytes - at < kChunk ? bytes - at : kChunk)) return false;
    return true;
}

uint32_t u16(const uint8_t *p) noexcept {
    return p[0] | uint32_t(p[1]) << 8;
}

/* The last two bytes are the sum of the others */
bool sum_is_right(const uint8_t *data, uint32_t bytes) noexcept {
    uint32_t sum = 0u;
    for (uint32_t i = 0u; i < bytes - 2u; ++i)
        sum += data[i];
    return (sum & 0xffffu) == u16(data + bytes - 2u);
}

/* The chip's description of itself: fixed parts, five lists of 16-bit numbers, and then addresses */
uint32_t find_touches() noexcept {
    static uint8_t info[kInfoMost];
    if (!read(kInfo, info, kChunk)) return 0u;
    const uint32_t bytes = u16(info);
    if (bytes < 64u || bytes > kInfoMost || !read(kInfo, info, bytes) || !sum_is_right(info, bytes)) return 0u;
    uint32_t at = 2u + 16u + 10u + 4u;
    for (uint32_t list = 0u; list < 5u && at < bytes; ++list)
        at += 1u + 2u * info[at];
    at += 44u; /* touch_data_addr in struct goodix_berlin_ic_info_misc */
    return at + 4u > bytes ? 0u : u16(info + at) | u16(info + at + 2u) << 16;
}

/* Buttons, x and y from 0 to 32767, a wheel that never turns: what QEMU's tablet says, too, and macOS knows it */
constexpr uint8_t kDescriptor[] = {0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00,                                     /* a mouse with a pointer */
                                   0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02, /* 3 buttons */
                                   0x95, 0x01, 0x75, 0x05, 0x81, 0x03,                                                             /* 5 bits of nothing */
                                   0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x00, 0x26, 0xff, 0x7f, 0x35, 0x00, 0x46, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02,
                                   0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x35, 0x00, 0x45, 0x00, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0xc0, 0xc0};
constexpr uint32_t kReportBytes = 6u;

void say(bool button, uint32_t x, uint32_t y) noexcept {
    g_report_bytes[0] = button;
    g_report_bytes[1] = uint8_t(x);
    g_report_bytes[2] = uint8_t(x >> 8);
    g_report_bytes[3] = uint8_t(y);
    g_report_bytes[4] = uint8_t(y >> 8);
    g_report_bytes[5] = 0u;
    __asm__ volatile("dsb ish" ::: "memory");
    (void)kpi_IOHIDDevice_handleReport(g_device, g_report, 0u, 0u);
}

constexpr uint32_t scale(uint32_t at, uint32_t size) noexcept {
    return (at < size ? at : size - 1u) * 32767u / (size - 1u);
}
static_assert(scale(0u, kPanelWidth) == 0u && scale(kPanelWidth, kPanelWidth) == 32767u && scale(kPanelHeight - 1u, kPanelHeight) == 32767u);

void worker(void *) {
    uint32_t failed = 0u, fingers = 0u, shown = 0u, x = 0u, y = 0u;
    for (;;) {
        kpi_IOSleep(fingers ? kTouchedMs : kIdleMs);
        uint8_t data[8]; /* what happened, how many fingers, and the sum of those */
        if (!read(g_touches, data, 8u)) {
            /* A chip that does not answer 50 times in a row is left alone */
            if (++failed < 50u) continue;
            klog("[ASTRO-TOUCH] the chip does not answer any more\n");
            if (fingers) say(false, x, y);
            return;
        }
        failed = 0u;
        if (!data[0]) continue;
        if (!sum_is_right(data, 8u)) continue; /* it is writing: again */
        const uint32_t now = data[2] & 0xfu;
        bool good = true;
        if (data[0] & 0x80u && now) {
            const uint32_t bytes = now * 8u + 2u; /* the sum is after the last finger */
            static uint8_t all[10u * 8u + 2u];
            good = now <= 10u && read(g_touches + 8u, all, bytes) && sum_is_right(all, bytes);
            if (good && !fingers) { /* the chip has x along the panel's short side, from the right: macOS's y, from the top */
                x = scale(u16(all + 4), kPanelHeight), y = scale(u16(all + 2), kPanelWidth);
                say(false, x, y); /* the pointer goes there first */
                kpi_IOSleep(4u);
                say(true, x, y);
                if (shown < 8u) ++shown, klog("[ASTRO-TOUCH] a finger at %u %u\n", u16(all + 4), u16(all + 2));
            } else if (good) {
                x = scale(u16(all + 4), kPanelHeight), y = scale(u16(all + 2), kPanelWidth);
                say(true, x, y);
            }
        } else if (data[0] & 0x80u && fingers) {
            say(false, x, y);
        }
        if (good && data[0] & 0x80u) fingers = now;
        if (!transfer(g_touches, 1u, nullptr, 0u)) ++failed; /* seen: the chip may say the next thing */
    }
}

/* ---- The HID device ---- */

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
    return kpi_OSString_withCString("Goodix");
}
OSObject *product(const void *) noexcept {
    return kpi_OSString_withCString("Astro Slide touchscreen");
}
OSObject *vendor_id(const void *) noexcept {
    return kpi_OSNumber_withNumber(0x27c6u, 32u);
}
OSObject *product_id(const void *) noexcept {
    return kpi_OSNumber_withNumber(0x9897u, 32u);
}
OSObject *usage_page(const void *) noexcept {
    return kpi_OSNumber_withNumber(1u, 32u); /* Generic Desktop */
}
OSObject *usage(const void *) noexcept {
    return kpi_OSNumber_withNumber(2u, 32u); /* Mouse */
}

IOBufferMemoryDescriptor *buffer(uint32_t size, uint8_t *&bytes) noexcept {
    IOBufferMemoryDescriptor *const memory = kpi_IOBufferMemoryDescriptor_withOptions(kIODirectionInOut, size, 1u);
    bytes = memory ? static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(memory)) : nullptr;
    return bytes ? memory : nullptr;
}

IOReturn report_descriptor(const void *, IOMemoryDescriptor **out) noexcept {
    uint8_t *bytes = nullptr;
    IOBufferMemoryDescriptor *const memory = out ? buffer(sizeof(kDescriptor), bytes) : nullptr;
    if (!memory) return kIOReturnNoMemory;
    mem_copy(bytes, kDescriptor, sizeof(kDescriptor));
    *out = reinterpret_cast<IOMemoryDescriptor *>(memory);
    return kIOReturnSuccess;
}

bool publish() noexcept {
    IOService *const resources = kpi_IOService_getResourceService();
    if (!resources) return false;
    void *const mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    const bool classes = g_provider_meta.init("AstroI2C", &kpi_gMetaClass_IOService, 0x180u, no_object) &&
                         g_meta.init("AstroTouch", &kpi_gMetaClass_IOHIDDevice, kObjectBytes, no_object);
    if (mod) kpi_OSMetaClass_postModLoad(mod);
    if (!classes) return false;

    uint64_t *const provider_slots = clone_vtable(kpi_vtable_IOService, kpi::kVtableSlotsIOService);
    uint64_t *const slots = clone_vtable(kpi_vtable_IOHIDDevice, kpi::kVtableSlotsIOHIDDevice);
    void *const provider_memory = kpi_IOMallocData(0x180u);
    void *const memory = kpi_IOMallocData(kObjectBytes);
    uint8_t *report = nullptr;
    IOBufferMemoryDescriptor *const report_memory = buffer(kReportBytes, report);
    if (!provider_slots || !slots || !provider_memory || !memory || !report_memory) return false;
    g_report = reinterpret_cast<IOMemoryDescriptor *>(report_memory);
    g_report_bytes = report;

    mem_zero(provider_memory, 0x180u);
    set_vslot(provider_slots, kpi::kSlotDtorD1, stays);
    set_vslot(provider_slots, kpi::kSlotDtorD0, stays);
    set_vslot(provider_slots, kpi::kSlotGetMetaClass, provider_meta);
    auto *const provider = static_cast<IOService *>(provider_memory);
    kpi_IOService_ctor(provider, g_provider_meta.as_meta());
    install_vptr(provider, provider_slots);
    kpi_OSMetaClass_instanceConstructed(g_provider_meta.as_meta());
    if (!kpi_IOService_init(provider, nullptr)) return false;
    kpi_IORegistryEntry_setName(provider, "AstroI2C", nullptr);
    kpi_IORegistryEntry_setPropStr(provider, "IOClass", "AstroI2C");
    if (!kpi_IOService_attach(provider, resources)) return false;
    kpi_IOService_start(provider, resources);
    kpi_IOService_registerService(provider, 0u);

    mem_zero(memory, kObjectBytes);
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
    kpi_IOHIDDevice_ctor(memory, g_meta.as_meta());
    install_vptr(memory, slots);
    kpi_OSMetaClass_instanceConstructed(g_meta.as_meta());
    if (!kpi_IOHIDDevice_init(memory, nullptr)) return false;
    auto *const service = static_cast<IOService *>(memory);
    kpi_IORegistryEntry_setName(service, "AstroTouch", nullptr);
    kpi_IORegistryEntry_setPropStr(service, "IOClass", "AstroTouch");
    kpi_IORegistryEntry_setPropStr(service, "Transport", "I2C");
    kpi_IORegistryEntry_setPropU64(service, "VendorID", 0x27c6u, 32u);
    kpi_IORegistryEntry_setPropU64(service, "ProductID", 0x9897u, 32u);
    kpi_IORegistryEntry_setPropU64(service, "PrimaryUsagePage", 1u, 32u);
    kpi_IORegistryEntry_setPropU64(service, "PrimaryUsage", 2u, 32u);
    kpi_IORegistryEntry_setPropStr(service, "HIDDefaultBehavior", "");
    if (!kpi_IOService_attach(service, provider) || !kpi_IOHIDDevice_start(memory, provider)) return false;
    kpi_IOService_registerService(service, 0u);
    g_device = memory;
    return true;
}

/* An access to the bus without its clocks blocks the core for ever. The EL2 stub has switched the outer two on for the keyboard. */
bool clock_on() noexcept {
    const uintptr_t top = kpi_ml_io_map(0x10000000u, 0x1000u), infra = kpi_ml_io_map(0x10001000u, 0x1000u), wrap = kpi_ml_io_map(0x11f02000u, 0x1000u);
    if (!top || !infra || !wrap) return false;
    if (*reinterpret_cast<volatile uint32_t *>(top + 0xb0u) & 1u << 15 || *reinterpret_cast<volatile uint32_t *>(infra + 0x90u) & 1u << 11) return false;
    *reinterpret_cast<volatile uint32_t *>(wrap + 0xe04u) = 1u; /* i2c0 */
    __asm__ volatile("dsb sy" ::: "memory");
    return !(*reinterpret_cast<volatile uint32_t *>(wrap + 0xe00u) & 1u);
}

void begin(void *) {
    const auto off = [](const char *why) noexcept {
        klog("[ASTRO-TOUCH] no touchscreen: %s\n", why);
    };
    if (!clock_on()) return off("its bus has no clock");
    g_bus = kpi_ml_io_map(0x11f00000u, 0x1000u);
    if (!g_bus) return off("cannot map its bus");
    /* From a known state, then 400 kHz, open drain: as Linux has it */
    bus(0x24) = 0;
    bus(0x50) = 0x21;
    kpi_IOSleep(1u);
    bus(0x50) = 0;
    bus(0x34) = 3;
    bus(0x48) = 0;
    bus(0x20) = 0x419;
    bus(0x2c) = 0x123;
    bus(0x28) = 0x5801;
    bus(0x3c) = 0x100a;
    for (uint32_t i = 0u; i < 5u && !g_touches; ++i)
        g_touches = find_touches();
    if (!g_touches) return off("the chip does not say where its touches are");
    if (!publish()) return off("macOS does not take the mouse");
    klog("[ASTRO-TOUCH] the touchscreen is a mouse, touches at %x\n", g_touches);
    worker(nullptr);
}

} // namespace

/* Only where the panel is: QEMU has nothing at these addresses */
bool start_touch() noexcept {
    int enable = 0;
    if (!kpi_PE_parse_boot_argn("astro_touch", &enable, sizeof(enable)) || enable != 1) return false;
    return kpi_IOCreateThread(begin, nullptr) != nullptr;
}

} // namespace astro
