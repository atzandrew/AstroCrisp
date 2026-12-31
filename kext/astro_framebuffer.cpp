// SPDX-License-Identifier: MIT
/* The panel as macOS knows it: an IOMobileFramebuffer service for a built-in display with a layer for the desktop and one for the pointer. It takes WindowServer's swaps and hands
 * them to astro_display.cpp, which gets them drawn, and the panel's driver (astro_panel.cpp) shows them.
 *
 * After Malum's service for the RK3588 (rk3588_hdmi_iomfb.cpp, from 0x6e3078's pull request #57), which follows the Raspberry Pi 5's. The slots of the
 * private vtable, the offsets in objects and the layout of a swap are those of macOS 26B131. */
#include "astro_framebuffer.hpp"
#include "astro_trace.hpp"
#include "display_modes.hpp"

namespace astro::display {
using namespace malum;
namespace {
namespace modes = malum::display::modes;

/* What the panel's clock gives (astro_panel.cpp). The parts around the picture are made up: the panel has a memory of its own and gets whole
 * pictures, and macOS's timing element wants them to add up to 60 Hz. */
constexpr modes::TimingEntry kMode{modes::kTimingIdBase, kWidth, kHeight, 60000, 60, 20, 10, 20, 8, 2, 158400000, true, true, true, true};
constexpr unsigned g_width = kWidth, g_height = kHeight;
/* 6.39 inches across, with square dots. Two floats in inches, for the panel as it is built, upright: SkyLight turns them for a built-in display.
 * And dots an inch. */
constexpr float kPanelArea[2] = {2.678f, 5.802f};
constexpr uint32_t kPanelPitch = 403;
inline constexpr uint32_t kMfbInstanceSize = 0x2000u;
inline constexpr uint32_t kUcInstanceSize = 0x280u;
inline constexpr uint32_t kUcStateOffset = 0x180u;
inline constexpr char kFramebufferClientName[] = "IOMobileFramebufferMalumUserClient";

struct MfbUcState {
    task_t owner;
    IOLock *lock;
    bool closed, asleep;
    Receipts swaps;
    uint32_t last_surface_id;
    uint32_t space_width, space_height; // what the desktop fills, in macOS's pixels
    uint32_t background;
    IOSurfaceRoot *root;
};
static_assert(kUcStateOffset + sizeof(MfbUcState) <= kUcInstanceSize, "MfbUcState outgrew kUcInstanceSize");

inline MfbUcState *uc_state(void *self) noexcept {
    return reinterpret_cast<MfbUcState *>(static_cast<uint8_t *>(self) + kUcStateOffset);
}

CustomMetaClass g_clcd2_meta{};
CustomMetaClass g_mfb_meta{};
CustomMetaClass g_mfb_uc_meta{};
uint64_t *g_mfb_vptr = nullptr;
uint64_t *g_mfb_uc_vptr = nullptr;
using DtorFn = void (*)(void *);
DtorFn g_mfb_uc_base_dtor = nullptr;
void *g_mfb_instance = nullptr;
uint32_t g_display_id = 1;
const OSMetaClass *mfb_get_meta(const void *) noexcept {
    return g_mfb_meta.as_meta();
}
const OSMetaClass *mfb_uc_get_meta(const void *) noexcept {
    return g_mfb_uc_meta.as_meta();
}
OSObject *alloc_null(const OSMetaClass *) noexcept {
    return nullptr;
}
uint32_t mfb_display_width(const void *) noexcept {
    return g_width;
}
uint32_t mfb_display_height(const void *) noexcept {
    return g_height;
}
void mfb_get_display_size(const void *, uint32_t *w, uint32_t *h) noexcept {
    if (w) *w = g_width;
    if (h) *h = g_height;
}
uint32_t mfb_get_framebuffer_id(const void *) noexcept {
    return g_display_id;
}

void dict_set_str(OSObject *d, const char *key, const char *val) noexcept {
    if (!d || !key || !val) return;
    if (OSObject *s = kpi_OSString_withCString(val)) {
        kpi_OSDictionary_setObject(d, key, s);
        kpi_OSObject_release(s);
    }
}

void dict_set_u32(OSObject *d, const char *key, uint32_t val) noexcept {
    if (!d || !key) return;
    if (OSObject *n = kpi_OSNumber_withNumber(val, 32u)) {
        kpi_OSDictionary_setObject(d, key, n);
        kpi_OSObject_release(n);
    }
}

IOReturn mfb_uc_registerNotificationPort(void *self, void *port, uint32_t type, uint32_t) noexcept {
    auto *st = uc_state(self);
    if (!st->lock) return kIOReturnNotOpen;
    kpi_IOLockLock(st->lock);
    const auto rc = register_port(self, port, type, st->closed);
    kpi_IOLockUnlock(st->lock);
    return rc;
}

// An owner-scoped lookup retains the surface and its map until the copy finishes.
// Only one plane of BGRA or of 16-bit colours. No physical buffer is exported.
struct Mapping {
    IOSurface *surface = nullptr;
    IOMemoryMap *map = nullptr;
    ~Mapping() {
        if (map) kpi_OSObject_release(reinterpret_cast<OSObject *>(map));
        if (surface) kpi_OSObject_release(reinterpret_cast<OSObject *>(surface));
    }
    bool lookup(MfbUcState &st, uint32_t sid) noexcept {
        if (!st.root) {
            auto *match = kpi_IOService_serviceMatching("IOSurfaceRoot", nullptr);
            if (!match) return false;
            st.root = reinterpret_cast<IOSurfaceRoot *>(kpi_IOService_copyMatchingService(match));
            kpi_OSObject_release(reinterpret_cast<OSObject *>(match));
            if (!st.root) return false;
        }
        surface = kpi_IOSurfaceRoot_lookupSurface(st.root, sid, st.owner);
        return surface != nullptr;
    }
    bool read(MfbUcState &st, uint32_t sid, Layer &layer) noexcept {
        if ((!surface && !lookup(st, sid)) || kpi_IOSurface_getBytesPerElement(surface) != (kpi_IOSurface_getPixelFormat(surface) == 0x52476841 ? 8u : 4u))
            return false;
        layer.half = kpi_IOSurface_getPixelFormat(surface) == 0x52476841; // RGhA
        if (!layer.half && kpi_IOSurface_getPixelFormat(surface) != 0x42475241) return false;
        auto *memory = kpi_IOSurface_getMemoryDescriptor(surface);
        const auto row = kpi_IOSurface_getBytesPerRow(surface);
        if (!memory || row % 4 || row > 65536 || kpi_IOMemoryDescriptor_getLength(memory) > (256u << 20))
            return false;
        map = kpi_IOMemoryDescriptor_map(memory, 0);
        if (!map) return false;
        layer.pixels = reinterpret_cast<const uint32_t *>(kpi_IOMemoryMap_getVirtualAddress(map));
        layer.stride = row / 4;
        return layer.valid(kpi_IOSurface_getWidth(surface), kpi_IOSurface_getHeight(surface),
                           kpi_IOMemoryDescriptor_getLength(memory));
    }
    // The GPU draws whole surfaces on the whole screen, in any size and format that it knows.
    bool whole(const Layer &l) const noexcept {
        return !l.from.x && !l.from.y && uint64_t(l.from.width) == kpi_IOSurface_getWidth(surface) &&
               uint64_t(l.from.height) == kpi_IOSurface_getHeight(surface);
    }
};

// The surface that the GPU draws while its swap has returned already. A change of owner takes a reference along.
IOSurface *g_kept = nullptr;

} // namespace

void keep(IOSurface *surface) noexcept {
    if (surface) kpi_OSObject_retain(reinterpret_cast<const OSObject *>(surface));
    if (auto *old = __atomic_exchange_n(&g_kept, surface, __ATOMIC_ACQ_REL)) kpi_OSObject_release(reinterpret_cast<OSObject *>(old));
}

void copy_kept(uint64_t turn) noexcept {
    Mapping m{};
    m.surface = __atomic_exchange_n(&g_kept, nullptr, __ATOMIC_ACQ_REL);
    if (!m.surface) return;
    MfbUcState unused{};
    Frame frame{};
    frame.turn = turn;
    frame.desktop.updated = true;
    frame.desktop.from = {0, 0, int32_t(kpi_IOSurface_getWidth(m.surface)), int32_t(kpi_IOSurface_getHeight(m.surface))};
    const IOReturn rc = m.read(unused, 0, frame.desktop) ? present(frame, {}) : kIOReturnUnsupported;
    klog("[ASTRO-DISPLAY] the GPU failed to draw a picture, the CPU copies it: %x\n", uint32_t(rc));
}

namespace {

/* The desktop's pixel format, each time that it is another one */
void note_format(IOSurface *surface) noexcept {
    static uint32_t last, lines;
    const uint32_t format = kpi_IOSurface_getPixelFormat(surface);
    if (__atomic_exchange_n(&last, format, __ATOMIC_RELAXED) == format || __atomic_fetch_add(&lines, 1u, __ATOMIC_RELAXED) >= 16u) return;
    klog("[ASTRO-DISPLAY] pixel format is now %x, %u bytes a pixel\n", format, uint32_t(kpi_IOSurface_getBytesPerElement(surface)));
}

IOReturn submit(void *self, MfbUcState &st, const IOExternalMethodArguments &args) noexcept {
    if (!args.structureInput || args.structureInputSize != 0x6e0) return kIOReturnBadArgument;
    uint32_t in[0x158 / 4];
    mem_copy(in, args.structureInput, sizeof(in));
    const auto updates = in[0x14c / 4], disabled = in[0x150 / 4], ticket = in[0x98 / 4];
    if (!supported(updates, disabled)) {
        static bool logged;
        if (!__atomic_exchange_n(&logged, true, __ATOMIC_RELAXED))
            klog("[ASTRO-DISPLAY] swap with layers %x off %x not supported\n", updates, disabled);
        return kIOReturnUnsupported;
    }
    if (!st.swaps.claim(ticket)) return kIOReturnNotReady;
    const panel::Swap swap{self, ticket, in[0] | (uint64_t(in[1]) << 32)};
    const auto rect_at = [&in](uint32_t at) noexcept {
        Rect r;
        mem_copy(&r, in + at / 4, sizeof(r));
        return r;
    };
    if (const Rect to = rect_at(0x10c); updates & ~disabled & 1u && to.width > 0 && to.height > 0) { // the desktop fills the panel
        st.space_width = uint32_t(to.width);
        st.space_height = uint32_t(to.height);
    }
    if (updates & 2u) { // the pointer. It does not wait for the GPU
        Mapping pointer{};
        Layer image{};
        const uint32_t surface = in[0xa0 / 4];
        image.from = rect_at(0xbc);
        if (!(disabled & 2u) && surface && !pointer.read(st, surface, image)) {
            image.pixels = nullptr;
            static bool logged;
            if (!__atomic_exchange_n(&logged, true, __ATOMIC_RELAXED)) klog("[ASTRO-DISPLAY] cannot read the pointer's surface\n");
        }
        present_pointer(image, rect_at(0x11c), st.space_width, st.space_height, updates & ~2u ? panel::Swap{} : swap);
    }
    Mapping mapping{};
    Frame frame{};
    frame.background = updates & kBackgroundUpdate ? background_pixel(in[0x154 / 4]) : st.background;
    // A new color shows at once only while there is no desktop over it.
    frame.desktop.updated = frame.background != st.background && !st.last_surface_id;
    uint32_t id = 0;
    if (updates & 1u) {
        frame.desktop.updated = true;
        if (!(disabled & 1u)) {
            id = in[0x9c / 4];
            mem_copy(&frame.desktop.from, in + 0xac / 4, sizeof(Rect));
            if (!id || !mapping.lookup(st, id)) return kIOReturnBadArgument;
            note_format(mapping.surface);
        }
    }
    IOReturn rc = kIOReturnUnsupported;
    if (id && mapping.whole(frame.desktop)) {
        keep(mapping.surface);
        rc = offer(id, frame.turn, swap);
        if (rc != kIOReturnSuccess) keep(nullptr);
    }
    if (rc == kIOReturnUnsupported) {
        if (id && !mapping.read(st, id, frame.desktop)) return kIOReturnBadArgument;
        rc = present(frame, swap);
    }
    if (rc != kIOReturnSuccess) return rc;
    st.background = frame.background;
    if (updates & 1u) st.last_surface_id = id;
    st.swaps.complete();
    return rc;
}

void note_submit(MfbUcState &st, const IOExternalMethodArguments &args, IOReturn rc) noexcept {
    static uint32_t good, bad, width;
    if (!rc && args.structureInput && args.structureInputSize == 0x6e0) { // the first of each new size, too
        uint32_t of[0xc0 / 4];
        mem_copy(of, args.structureInput, sizeof(of));
        if (of[0x9c / 4] && __atomic_exchange_n(&width, of[0xb4 / 4], __ATOMIC_RELAXED) != of[0xb4 / 4]) __atomic_store_n(&good, 1u, __ATOMIC_RELAXED);
    }
    if (__atomic_fetch_add(rc == kIOReturnSuccess ? &good : &bad, 1u, __ATOMIC_RELAXED) >= (rc == kIOReturnSuccess ? 2u : 8u)) return;
    klog("[ASTRO-DISPLAY] picture: result %x, %u bytes\n", uint32_t(rc), uint32_t(args.structureInputSize));
    if (!args.structureInput || args.structureInputSize != 0x6e0) return;
    uint32_t in[0x158 / 4];
    mem_copy(in, args.structureInput, sizeof(in));
    const uint32_t *from = in + 0xac / 4, *to = in + 0x10c / 4;
    klog("[ASTRO-DISPLAY]   layers %x off %x, surface %u, from %d %d %d %d to %d %d %d %d\n", in[0x14c / 4], in[0x150 / 4], in[0x9c / 4],
         from[0], from[1], from[2], from[3], to[0], to[1], to[2], to[3]);
    Mapping m{};
    if (!in[0x9c / 4] || !m.lookup(st, in[0x9c / 4])) return;
    klog("[ASTRO-DISPLAY]   format %x, %u bytes a pixel, %u a row, %u x %u\n", uint32_t(kpi_IOSurface_getPixelFormat(m.surface)),
         uint32_t(kpi_IOSurface_getBytesPerElement(m.surface)), uint32_t(kpi_IOSurface_getBytesPerRow(m.surface)),
         uint32_t(kpi_IOSurface_getWidth(m.surface)), uint32_t(kpi_IOSurface_getHeight(m.surface)));
}

void mfb_uc_dtor_d1(void *self) noexcept {
    auto *st = uc_state(self);
    notify_forget(self);
    if (st->root) kpi_OSObject_release(reinterpret_cast<OSObject *>(st->root));
    if (st->lock) kpi_IOLockFree(st->lock);
    g_mfb_uc_base_dtor(self);
}
void mfb_uc_dtor_d0(void *self) noexcept {
    mfb_uc_dtor_d1(self);
    kpi_IOFreeData(self, kUcInstanceSize);
}

bool mfb_uc_initWithTask4(void *self, task_t task, void *sec, uint32_t type, OSDictionary *props) noexcept {
    if (!kpi_IOUserClient_initWithTask4(self, task, sec, type, props)) return false;
    auto *st = uc_state(self);
    mem_zero(st, sizeof(*st));
    st->background = background_pixel(0);
    st->owner = task;
    st->lock = kpi_IOLockAlloc();
    return st->lock != nullptr;
}

IOReturn mfb_uc_clientClose(void *self) noexcept {
    auto *st = uc_state(self);
    if (st->lock) {
        kpi_IOLockLock(st->lock);
        st->closed = true;
        st->swaps.open = false;
        if (st->asleep) panel::power(true);
        st->asleep = false;
        kpi_IOLockUnlock(st->lock);
    }
    notify_forget(self);
    if (st->last_surface_id) show_console();
    keep(nullptr);
    return kpi_IOService_terminate(static_cast<IOService *>(self), 0) ? kIOReturnSuccess : kIOReturnError;
}
IOReturn out_u64(IOExternalMethodArguments *args, uint64_t val) noexcept {
    if (!args->scalarOutput || args->scalarOutputCount < 1u) return kIOReturnBadArgument;
    args->scalarOutput[0] = val;
    args->scalarOutputCount = 1u;
    return kIOReturnSuccess;
}

IOReturn mfb_uc_externalMethod(void *self, uint32_t selector, IOExternalMethodArguments *args,
                               IOExternalMethodDispatch *, OSObject *, void *) noexcept {
    if (!args) return kIOReturnBadArgument;
    const auto uid = kpi_kauth_getuid();
    if (uid != 0 && uid != 88) return kIOReturnNotPrivileged;
    auto *st = uc_state(self);
    if (!st->lock) return kIOReturnNotOpen;

    if (args->structureInputDescriptor || args->structureOutputDescriptor) return kIOReturnUnsupported;
    kpi_IOLockLock(st->lock);
    if (st->closed) {
        kpi_IOLockUnlock(st->lock);
        return kIOReturnNotOpen;
    }

    IOReturn ret = kIOReturnUnsupported;
    switch (selector) {
    case 4u: /* SwapBegin */
        if (st->swaps.open)
            ret = kIOReturnBusy;
        else if (!args->scalarOutput || args->scalarOutputCount < 1u)
            ret = kIOReturnBadArgument;
        else
            ret = out_u64(args, st->swaps.begin());
        break;
    case 5u: /* SwapSubmit */
        trace::mark(trace::kSubmit, trace::kBegin);
        ret = submit(self, *st, *args);
        trace::mark(trace::kSubmit, trace::kEnd, uint32_t(ret));
        note_submit(*st, *args, ret);
        break;
    case 6u: /* SwapWait */
        ret = (!args->scalarInput || args->scalarInputCount < 2u)
                  ? kIOReturnBadArgument
                  : (st->swaps.ready(args->scalarInput[0], args->scalarInput[1]) ? kIOReturnSuccess
                                                                                 : kIOReturnNotReady);
        break;
    case 7u: /* GetID */
        ret = out_u64(args, g_display_id);
        break;
    case 8u: /* GetDisplaySize */
        if (!args->scalarOutput || args->scalarOutputCount < 2u)
            ret = kIOReturnBadArgument;
        else {
            args->scalarOutput[0] = g_width;
            args->scalarOutput[1] = g_height;
            args->scalarOutputCount = 2u;
            ret = kIOReturnSuccess;
        }
        break;

    case 12u: /* RequestPowerChange */
        if (!args->scalarInput || args->scalarInputCount < 1u)
            ret = kIOReturnBadArgument;
        else {
            st->asleep = !args->scalarInput[0];
            panel::power(!st->asleep);
            ret = kIOReturnSuccess;
        }
        break;
    case 18u:
        ret = out_u64(args, 1);
        break;
    case 25u:
        ret = out_u64(args, 1); // it is there: the panel is built in
        break;
    case 23u:
        if (!args->scalarInput || args->scalarInputCount < 2)
            ret = kIOReturnBadArgument;
        else if (args->scalarInput[0] == modes::kColorIdBase && args->scalarInput[1] == modes::kTimingIdBase)
            ret = kIOReturnSuccess;
        break;
    case 28u: /* GetDotPitch */
        ret = out_u64(args, kPanelPitch);
        break;
    case 29u: /* GetDisplayArea: how macOS learns the size of a built-in display */
        if (!args->structureOutput || args->structureOutputSize < 8u)
            ret = kIOReturnBadArgument;
        else {
            mem_copy(args->structureOutput, kPanelArea, sizeof(kPanelArea));
            args->structureOutputSize = sizeof(kPanelArea);
            ret = kIOReturnSuccess;
        }
        break;
    case 49u: /* SurfaceIsReplaceable */
        ret = out_u64(args, 0ULL);
        break;
    case 53u: /* SetCanvasSize: the plug-in looks at the properties */
        if (!args->scalarInput || args->scalarInputCount < 2u || args->scalarInput[0] - 1u >= 4096u || args->scalarInput[1] - 1u >= 2560u) {
            ret = kIOReturnBadArgument;
            break;
        }
        klog("[ASTRO-DISPLAY] macOS wants a canvas of %u x %u\n", uint32_t(args->scalarInput[0]), uint32_t(args->scalarInput[1]));
        kpi_IORegistryEntry_setPropU64(static_cast<IOService *>(g_mfb_instance), "canvas-width", args->scalarInput[0], 32u);
        kpi_IORegistryEntry_setPropU64(static_cast<IOService *>(g_mfb_instance), "canvas-height", args->scalarInput[1], 32u);
        ret = kIOReturnSuccess;
        break;
    case 52u: /* SwapCancel */
        ret = (!args->scalarInput || !args->scalarInputCount)
                  ? kIOReturnBadArgument
                  : (st->swaps.claim(args->scalarInput[0]) ? kIOReturnSuccess : kIOReturnNotReady);
        break;
    case 69u: { /* SwapSetColorMatrix */
        uint64_t in[kColorMatrixBytes / 8];
        if (!args->structureInput || args->structureInputSize != sizeof(in)) {
            ret = kIOReturnBadArgument;
            break;
        }
        mem_copy(in, args->structureInput, sizeof(in));
        ret = leaves_colors_alone(in) ? kIOReturnSuccess : kIOReturnUnsupported;
        break;
    }
    case 72u:
    case 73u:
    case 74u:
        ret = frame_method(self, st->owner, selector, args);
        break;

    case 77u:
        ret = out_u64(args, kpi_mach_absolute_time());
        break;
    case 79u: { /* GetBlock (0x41 = GetDigitalOutMode) */
        const uint64_t btype =
            (args->scalarInput && args->scalarInputCount > 0u) ? args->scalarInput[0] : 0ULL;
        if (btype == 0x41ULL && args->structureOutput && args->structureOutputSize >= 8u) {
            mem_zero(args->structureOutput, args->structureOutputSize);
            auto *out32 = static_cast<uint32_t *>(args->structureOutput);
            out32[0] = modes::kColorIdBase;
            out32[1] = modes::kTimingIdBase;
            ret = kIOReturnSuccess;
        } else {
            ret = (btype == 0x41ULL) ? kIOReturnBadArgument : kIOReturnUnsupported;
        }
        break;
    }
    case 81u: /* SwapCancelAll */
        st->swaps.open = false;
        ret = kIOReturnSuccess;
        break;
    case 83u: /* DisplayedFbSurface */
        ret = (!args->scalarInput || args->scalarInputCount < 1u || args->scalarInput[0] > 1ULL)
                  ? kIOReturnBadArgument
                  : out_u64(args, args->scalarInput[0] ? 0u : st->last_surface_id);
        break;
    case 91u:
    case 92u: /* SwapGetCurrent / SwapCancelAllGetCurrent */
        if (!args->scalarOutput || args->scalarOutputCount < 1u)
            ret = kIOReturnBadArgument;
        else {
            if (selector == 92u) st->swaps.open = false;
            ret = out_u64(args, st->swaps.accepted);
        }
        break;
    case 123u: /* GetScanoutGeometry */
        if (!args->scalarOutput || args->scalarOutputCount < 3u)
            ret = kIOReturnBadArgument;
        else {
            args->scalarOutput[0] = g_width;
            args->scalarOutput[1] = g_height;
            args->scalarOutput[2] = 0ULL;
            if (args->scalarOutputCount >= 4u) {
                args->scalarOutput[3] = 1ULL;
                args->scalarOutputCount = 4u;
            } else {
                args->scalarOutputCount = 3u;
            }
            ret = kIOReturnSuccess;
        }
        break;

    default:
        break;
    }
    kpi_IOLockUnlock(st->lock);
    return ret;
}
IOReturn mfb_newUserClient5(void *self, task_t owning_task, void *sec, uint32_t type, OSDictionary *props,
                            IOUserClient **handler) noexcept {
    if (!handler) return kIOReturnBadArgument;
    *handler = nullptr;
    const auto uid = kpi_kauth_getuid();
    if (!owning_task || (uid != 0 && uid != 88)) return kIOReturnNotPrivileged;
    void *mem = kpi_IOMallocData(kUcInstanceSize);
    if (!mem) return kIOReturnNoMemory;
    mem_zero(mem, kUcInstanceSize);
    kpi_IOUserClient_ctor(mem, g_mfb_uc_meta.as_meta());
    install_vptr(mem, g_mfb_uc_vptr);
    kpi_OSMetaClass_instanceConstructed(g_mfb_uc_meta.as_meta());

    auto *uc_svc = static_cast<IOService *>(mem);
    auto *provider = static_cast<IOService *>(self);
    const bool attached =
        mfb_uc_initWithTask4(mem, owning_task, sec, type, props) && kpi_IOService_attach(uc_svc, provider);
    if (!attached || !kpi_IOService_start(uc_svc, provider)) {
        if (attached) kpi_IOService_detach(uc_svc, provider);
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(mem));
        return kIOReturnError;
    }
    *handler = static_cast<IOUserClient *>(mem);
    return kIOReturnSuccess;
}

IOReturn mfb_newUserClient4(void *self, task_t owning_task, void *sec, uint32_t type,
                            IOUserClient **handler) noexcept {
    return mfb_newUserClient5(self, owning_task, sec, type, nullptr, handler);
}

bool publish_attributes_and_timings(IOService *mfb) noexcept {
    if (OSObject *tr = kpi_OSDictionary_withCapacity(2)) {
        dict_set_str(tr, "Upstream", "MIPI");
        dict_set_str(tr, "Downstream", "MIPI");
        kpi_IORegistryEntry_setPropObj(mfb, "Transport", tr);
        kpi_OSObject_release(tr);
    }

    if (OSObject *about = kpi_OSDictionary_withCapacity(6u)) {
        dict_set_u32(about, "NativeFormatHorizontalPixels", g_width);
        dict_set_u32(about, "NativeFormatVerticalPixels", g_height);
        dict_set_u32(about, "PreciseAspectRatio", (g_width << 16) / g_height);
        kpi_IORegistryEntry_setPropObj(mfb, "DisplayAttributes", about);
        kpi_OSObject_release(about);
    }
    if (OSObject *most = kpi_OSDictionary_withCapacity(5u)) {
        dict_set_u32(most, "MaxSrcBufferWidth", 4096u);
        dict_set_u32(most, "MaxSrcBufferHeight", 2560u);
        dict_set_u32(most, "MaxSrcRectWidth", 4096u);
        dict_set_u32(most, "MaxSrcRectTotal", 4096u * 2560u);
        dict_set_u32(most, "IOMFBMaxCompressedSizeInBytes", 0u);
        kpi_IORegistryEntry_setPropObj(mfb, "IOMFBMaxSrcPixels", most);
        kpi_OSObject_release(most);
    }
    if (OSObject *scale = kpi_OSDictionary_withCapacity(4u)) {
        dict_set_u32(scale, "RGBLayer_MinScaleFraction", 2u);
        dict_set_u32(scale, "RGBLayer_MaxScale", 4u);
        dict_set_u32(scale, "YUVLayer_MinScaleFraction", 2u);
        dict_set_u32(scale, "YUVLayer_MaxScale", 4u);
        kpi_IORegistryEntry_setPropObj(mfb, "IOMFBScalingLimits", scale);
        kpi_OSObject_release(scale);
    }

    // IOAV element IDs at 0x10/0x18 and IOMFB size below follow the 26B131 service.
    const int av_rc = kpi_OSKextLoadKextWithIdentifier("com.apple.iokit.IOAVFamily");
    if (av_rc != 0 ||
        *reinterpret_cast<const volatile uint64_t *>(&kpi_gMetaClass_IOAVVideoTimingElement) == 0ULL ||
        *reinterpret_cast<const volatile uint64_t *>(&kpi_gMetaClass_IOAVVideoColorElement) == 0ULL) {
        klog("[ASTRO-DISPLAY] IOAVFamily unavailable (rc=0x%x)\n", av_rc);
        return false;
    }

    bool color = false, timing = false;
    OSObject *color_arr = kpi_OSArray_withCapacity(1u);
    if (color_arr) {
        if (OSObject *ce = kpi_IOAVVideoColorElement_withCapabilities(2u, 8u, 0u, 0u, 0u, 10u, false, nullptr,
                                                                      nullptr, nullptr, nullptr)) {
            auto *raw = reinterpret_cast<uint8_t *>(ce);
            *reinterpret_cast<uint64_t *>(raw + 0x10u) = modes::kColorIdBase;
            *reinterpret_cast<uint32_t *>(raw + 0x18u) = modes::kColorIdBase;
            color = kpi_OSArray_setObject(color_arr, ce);
            kpi_OSObject_release(ce);
        }
        color = color && kpi_IORegistryEntry_setPropObj(mfb, "ColorElements", color_arr);
    }

    const auto &t = kMode;
    modes::AvTiming td{};
    modes::build_av_timing(t, td, modes::ScanInformation::Unknown);
    OSObject *timing_arr = kpi_OSArray_withCapacity(1u);
    OSObject *pref_arr = kpi_OSArray_withCapacity(1u);
    if (OSObject *te = kpi_IOAVVideoTimingElement_withData(&td, 2u, 4u)) {
        auto *raw = reinterpret_cast<uint8_t *>(te);
        *reinterpret_cast<uint64_t *>(raw + 0x10u) = t.timing_id;
        *reinterpret_cast<uint32_t *>(raw + 0x18u) = 1000u;
        kpi_IOAVVideoTimingElement_setIsPreferred(te, true);
        if (color_arr) kpi_IOAVVideoTimingElement_setColorElements(te, color_arr);
        if (timing_arr) timing = kpi_OSArray_setObject(timing_arr, te);
        if (pref_arr) kpi_OSArray_setObject(pref_arr, te);
        kpi_OSObject_release(te);
    }
    if (timing_arr) {
        timing = timing && kpi_IORegistryEntry_setPropObj(mfb, "TimingElements", timing_arr);
        kpi_OSObject_release(timing_arr);
    }
    if (pref_arr) {
        kpi_IORegistryEntry_setPropObj(mfb, "PreferredTimingElements", pref_arr);
        kpi_OSObject_release(pref_arr);
    }
    if (color_arr) kpi_OSObject_release(color_arr);
    return color && timing;
}

} // namespace

bool register_iomfb(IOService *prov) noexcept {
    if (!prov || g_mfb_instance) return false;
    const int krc = kpi_OSKextLoadKextWithIdentifier("com.apple.iokit.IOMobileGraphicsFamily");
    const bool has_mfb =
        (krc == 0) &&
        (*reinterpret_cast<const volatile uint64_t *>(&kpi_gMetaClass_IOMobileFramebufferLegacy) != 0ULL);
    if (!has_mfb) {
        klog("[ASTRO-DISPLAY] IOMobileGraphicsFamily unavailable (rc=0x%x)\n", krc);
        return false;
    }

    if (!init_notifications()) return false;
    void *mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    if (!mod) return false;
    const bool meta_ok =
        g_mfb_uc_meta.init(kFramebufferClientName, &kpi_gMetaClass_IOUserClient, kUcInstanceSize,
                           alloc_null) &&
        g_clcd2_meta.init("AppleCLCD2", &kpi_gMetaClass_IOMobileFramebufferLegacy, kMfbInstanceSize,
                          alloc_null) &&
        g_mfb_meta.init("AstroMobileFramebuffer", g_clcd2_meta.as_meta(), kMfbInstanceSize, alloc_null);
    if (kpi_OSMetaClass_postModLoad(mod) != 0 || !meta_ok) return false;

    g_mfb_uc_vptr = clone_vtable(kpi_vtable_IOUserClient, kpi::kVtableSlotsIOUserClient);
    g_mfb_vptr =
        clone_vtable(kpi_vtable_IOMobileFramebufferLegacy, kpi::kVtableSlotsIOMobileFramebufferLegacy);
    if (!g_mfb_uc_vptr || !g_mfb_vptr) {
        if (g_mfb_uc_vptr) kpi_IOFreeData(g_mfb_uc_vptr - 2, (2 + kpi::kVtableSlotsIOUserClient) * 8);
        if (g_mfb_vptr) kpi_IOFreeData(g_mfb_vptr - 2, (2 + kpi::kVtableSlotsIOMobileFramebufferLegacy) * 8);
        return false;
    }

    g_mfb_uc_base_dtor = reinterpret_cast<DtorFn>(g_mfb_uc_vptr[kpi::kSlotDtorD1]);
    set_vslot(g_mfb_uc_vptr, kpi::kSlotDtorD1, mfb_uc_dtor_d1);
    set_vslot(g_mfb_uc_vptr, kpi::kSlotDtorD0, mfb_uc_dtor_d0);
    set_vslot(g_mfb_uc_vptr, kpi::kSlotGetMetaClass, mfb_uc_get_meta);
    set_vslot(g_mfb_uc_vptr, kpi::kSlotUCInitWithTask4, mfb_uc_initWithTask4);
    set_vslot(g_mfb_uc_vptr, kpi::kSlotUCClientClose, mfb_uc_clientClose);
    set_vslot(g_mfb_uc_vptr, kpi::kSlotUCExternalMethod, mfb_uc_externalMethod);
    set_vslot(g_mfb_uc_vptr, kpi::kSlotUCRegisterNotificationPort, mfb_uc_registerNotificationPort);

    set_vslot(g_mfb_vptr, kpi::kSlotGetMetaClass, mfb_get_meta);
    set_vslot(g_mfb_vptr, kpi::kSlotNewUserClient5, mfb_newUserClient5);
    set_vslot(g_mfb_vptr, kpi::kSlotNewUserClient4, mfb_newUserClient4);
    set_vslot(g_mfb_vptr, kpi::kSlotMfbDisplayWidth, mfb_display_width);
    set_vslot(g_mfb_vptr, kpi::kSlotMfbDisplayHeight, mfb_display_height);
    set_vslot(g_mfb_vptr, kpi::kSlotMfbGetDisplaySize, mfb_get_display_size);
    set_vslot(g_mfb_vptr, kpi::kSlotMfbGetFramebufferId, mfb_get_framebuffer_id);

    g_mfb_instance = kpi_IOMallocData(kMfbInstanceSize);
    if (!g_mfb_instance) return false;
    mem_zero(g_mfb_instance, kMfbInstanceSize);
    auto *mfb = static_cast<IOService *>(g_mfb_instance);
    kpi_IOMobileFramebufferLegacy_ctor(mfb, g_mfb_meta.as_meta());
    install_vptr(mfb, g_mfb_vptr);
    kpi_OSMetaClass_instanceConstructed(g_mfb_meta.as_meta());
    if (!kpi_IOMobileFramebufferLegacy_init(mfb, nullptr)) {
        g_mfb_instance = nullptr;
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(mfb));
        return false;
    }

    kpi_IORegistryEntry_setName(mfb, "AstroMobileFramebuffer", nullptr);
    kpi_IORegistryEntry_setPropStr(mfb, "IOName", "display0");
    kpi_IORegistryEntry_setPropStr(mfb, "IOClass", "AstroMobileFramebuffer");
    kpi_IORegistryEntry_setPropStr(mfb, "IOUserClientClass", kFramebufferClientName);
    kpi_IORegistryEntry_setPropStr(mfb, "IOMFBUUID", kPanelUuid);
    kpi_IORegistryEntry_setPropStr(mfb, "DisplayContainerID", kPanelUuid);
    kpi_IORegistryEntry_setPropU64(mfb, "primary", 0u, 32u);
    kpi_IORegistryEntry_setPropBool(mfb, "external", false);
    kpi_IORegistryEntry_setPropBool(mfb, "dfr", false);
    kpi_IORegistryEntry_setPropBool(mfb, "AppleTV", false);
    kpi_IORegistryEntry_setPropBool(mfb, "NormalModeActive", true);
    kpi_IORegistryEntry_setPropBool(mfb, "IOMFBRGBMultiPlaneSupportKey", false);
    kpi_IORegistryEntry_setPropBool(mfb, "IOMFBSupportsICC", false); /* the panel's path has no colour management for each picture. Without this key macOS takes it for one that has */
    /* QuartzCore reads CursorPlane as a layer index. Without it WindowServer draws the pointer into its pictures. */
    if (OSObject *layers = kpi_OSDictionary_withCapacity(2u)) {
        dict_set_u32(layers, "FullFrameRequired", 0u);
        dict_set_u32(layers, "MaxNumLayers", 2u);
        kpi_IORegistryEntry_setPropObj(mfb, "IOMFBNumLayers", layers);
        kpi_OSObject_release(layers);
    }
    *reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(mfb) + 0x1BF0u) = g_width;
    *reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(mfb) + 0x1BF4u) = g_height;
    kpi_IORegistryEntry_setPropU64(mfb, "CursorPlane", 1u, 32u); // the layer of the pointer
    kpi_IORegistryEntry_setPropU64(mfb, "DisplayWidth", g_width, 32u);
    kpi_IORegistryEntry_setPropU64(mfb, "DisplayHeight", g_height, 32u);
    kpi_IORegistryEntry_setPropU64(mfb, "canvas-width", g_width, 32u);
    kpi_IORegistryEntry_setPropU64(mfb, "canvas-height", g_height, 32u);
    kpi_IORegistryEntry_setPropU64(mfb, "DPTimingModeId", modes::kTimingIdBase, 32u);
    kpi_IORegistryEntry_setPropU64(mfb, "DPColorModeId", modes::kColorIdBase, 32u);
    kpi_IORegistryEntry_setPropU64(mfb, "DisplayCount", 1u, 32u);
    kpi_IORegistryEntry_setPropBool(mfb, "MalumDoubleBuffered", true);
    const bool attached = publish_attributes_and_timings(mfb) && kpi_IOService_attach(mfb, prov);
    if (!attached || !kpi_IOService_start(mfb, prov)) {
        if (attached) kpi_IOService_detach(mfb, prov);
        g_mfb_instance = nullptr;
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(mfb));
        return false;
    }
    g_display_id = static_cast<uint32_t>(kpi_IORegistryEntry_getRegistryEntryID(mfb));
    if (g_display_id == 0u) g_display_id = 1u;
    kpi_IORegistryEntry_setPropU64(mfb, "DisplayID", g_display_id, 32u);
    kpi_IOService_registerService(mfb, 0);
    klog("[ASTRO-DISPLAY] IOMobileFramebuffer registered id=%u\n", g_display_id);
    return true;
}
} // namespace astro::display
