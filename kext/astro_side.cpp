// SPDX-License-Identifier: MIT
/* The volume keys on the side and the sensor that says whether the keyboard is out.
 *
 * The two keys are on MediaTek's keypad controller at 0x10010000, which looks at them itself and interrupts when one has changed. The boot
 * loader has set it up. macOS gets an IOHIDEventService like the one Apple has for the buttons of its virtual machine; how to make one is
 * after Malum's pwrbtn_bcm2712.cpp. The registers are described in Linux's mt6779-keypad.c.
 *
 * The sensor is a magnet switch at GPIO1: low when the keyboard is in. The screen is in use then, too, so this is not a lid, and macOS must
 * not sleep. macOS has nothing of the kind, so it is only a property, KeyboardOut. */
#include "astro_side.hpp"
#include "astro_eint.hpp"
#include "irq_kernel.hpp"
#include "vma2_kpi.hpp"

using namespace malum;

namespace astro {
namespace {

constexpr uint32_t kPageConsumer = 0x0cu, kConsumerControl = 1u, kVolumeUp = 0xe9u, kVolumeDown = 0xeau;
constexpr uint32_t kSlidePin = 1u, kSettleMs = 64u;
constexpr uint32_t kLongUs = 3600000000u; /* nothing happens then: the thread only sleeps again */
constexpr uint32_t kMostBase = 0x400u;
constexpr const char *kFamily = "com.apple.iokit.IOHIDFamily";

struct Key {
    uint32_t bit, usage;
    const char *name;
};
constexpr Key kKeys[] = {{0u, kVolumeDown, "volume down"}, {1u, kVolumeUp, "volume up"}};

CustomMetaClass g_meta{};
void *g_service = nullptr;
IOWorkLoop *g_loop = nullptr;
uintptr_t g_keypad = 0u;
constinit DeviceInterrupt g_key{}, g_slide{};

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
    return kPageConsumer;
}
uint32_t usage(void *) noexcept {
    return kConsumerControl;
}
bool handle_start(void *self, IOService *provider) noexcept {
    return kpi_IOHIDEventService_handleStart(self, provider);
}

void key_fired(OSObject *, void *, IOService *, int) {
    g_key.signal();
}
void slide_fired(void *) {
    g_slide.signal();
}

/* A bit is 0 while its key is down */
uint32_t keys_down() noexcept {
    return ~*reinterpret_cast<volatile uint32_t *>(g_keypad + 4u) & 3u;
}

void keys(void *) {
    uint32_t before = 0u, shown = 0u;
    for (;;) {
        const uint32_t ticket = g_key.ticket(), now = keys_down();
        for (const Key &key : kKeys) {
            if (!((now ^ before) >> key.bit & 1u)) continue;
            const bool down = now >> key.bit & 1u;
            if (IOHIDEvent *const event = kpi_IOHIDEvent_keyboardEvent(kpi_mach_absolute_time(), kPageConsumer, key.usage, down, 0u)) {
                kpi_IOHIDEventService_dispatchEvent(g_service, event, 0u);
                kpi_OSObject_release(reinterpret_cast<const OSObject *>(event));
            }
            if (shown < 8u) ++shown, klog("[ASTRO-SIDE] %s: %s\n", key.name, down ? "down" : "up");
        }
        before = now;
        (void)g_key.sleep(ticket, kLongUs);
    }
}

/* The switch bounces, so it gets time to settle, and is armed for the other state than the one that was seen */
void slide(void *) {
    uint32_t shown = 0u;
    for (;;) {
        const uint32_t ticket = g_slide.ticket();
        const bool out = eint::level(kSlidePin);
        kpi_IORegistryEntry_setPropBool(g_service, "KeyboardOut", out);
        if (shown < 8u) ++shown, klog("[ASTRO-SIDE] the keyboard is %s\n", out ? "out" : "in");
        eint::arm_change(kSlidePin, out);
        while (!g_slide.sleep(ticket, kLongUs)) {}
        kpi_IOSleep(kSettleMs);
    }
}

bool create() noexcept {
    const int loaded = kpi_OSKextLoadKextWithIdentifier(kFamily);
    const uint32_t base = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOHIDEventService);
    void *const mod = !loaded && base && base <= kMostBase ? kpi_OSMetaClass_preModLoad(kFamily) : nullptr;
    if (!mod) return false;
    const bool known = g_meta.init("AstroButtons", &kpi_gMetaClass_IOHIDEventService, base, no_object);
    if (kpi_OSMetaClass_postModLoad(mod) || !known) return false;
    uint64_t *const slots = clone_vtable(kpi_vtable_IOHIDEventService, kpi::kVtableSlotsIOHIDEventService);
    void *const memory = slots ? kpi_IOMallocData(base) : nullptr;
    if (!memory) return false;
    set_vslot(slots, kpi::kSlotDtorD1, stays);
    set_vslot(slots, kpi::kSlotDtorD0, stays);
    set_vslot(slots, kpi::kSlotGetMetaClass, meta);
    set_vslot(slots, kpi::kSlotHidSvcGetWorkLoop, work_loop);
    set_vslot(slots, kpi::kSlotHidSvcHandleStart, handle_start);
    set_vslot(slots, kpi::kSlotHidSvcGetPrimaryUsagePage, usage_page);
    set_vslot(slots, kpi::kSlotHidSvcGetPrimaryUsage, usage);
    mem_zero(memory, base);
    kpi_IOHIDEventService_ctor(memory, g_meta.as_meta());
    install_vptr(memory, slots);
    kpi_OSMetaClass_instanceConstructed(g_meta.as_meta());
    g_loop = kpi_IOWorkLoop_workLoop();
    if (!g_loop || !kpi_IOHIDEventService_init(memory, nullptr)) return false;
    auto *const service = static_cast<IOService *>(memory);
    kpi_IORegistryEntry_setName(service, "AstroButtons", nullptr);
    kpi_IORegistryEntry_setPropStr(service, "IOClass", "AstroButtons");
    kpi_IORegistryEntry_setPropStr(service, "Product", "Astro Slide side keys");
    kpi_IORegistryEntry_setPropStr(service, "Manufacturer", "Planet Computers");
    kpi_IORegistryEntry_setPropBool(service, "Built-In", true);
    IOService *const resources = kpi_IOService_getResourceService();
    if (!resources || !kpi_IOService_attach(service, resources) || !kpi_IOHIDEventService_start(memory, resources)) return false;
    g_service = memory;
    return true;
}

void begin(void *) {
    g_keypad = kpi_ml_io_map(0x10010000u, 0x1000u);
    if (!g_keypad || !create()) return klog("[ASTRO-SIDE] macOS does not take the side keys\n");
    if (g_key.enable() && take_interrupt("/arm-io/keypad", 0, key_fired, nullptr) && kpi_IOCreateThread(keys, nullptr))
        klog("[ASTRO-SIDE] macOS has the volume keys\n");
    else klog("[ASTRO-SIDE] no interrupt for the volume keys\n");
    if (g_slide.enable() && eint::attach(kSlidePin, eint::Trigger::low, slide_fired, nullptr) && kpi_IOCreateThread(slide, nullptr)) return;
    klog("[ASTRO-SIDE] no interrupt for the keyboard's sensor\n");
}

} // namespace

bool start_side_keys() noexcept {
    int enable = 0;
    if (!kpi_PE_parse_boot_argn("astro_power", &enable, sizeof(enable)) || enable != 1) return false;
    return kpi_IOCreateThread(begin, nullptr) != nullptr;
}

} // namespace astro
