#!/usr/bin/env python3
"""Puts AstroCrisp's drivers into Malum's kernel: build/kext/vma2_astro.img, which boot/pack.py uses. With Malum's own
build script and an unchanged checkout; only the list of files is ours. Needs clang, lld and llvm."""
from __future__ import annotations

import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "boot"))
import pack  # noqa: E402

sys.path.insert(0, str(pack.MALUM / "core/kext"))
import board_file  # noqa: E402
import build_malum_kext  # noqa: E402
import gen_vma2_kpi  # noqa: E402

WORK, BUILD = pack.MALUM / "build/work", HERE.parent / "build/kext"
SOURCES = ("astro_entry.cpp", "astro_net.cpp", "astro_display.cpp", "astro_gpu.cpp", "astro_jobs.cpp", "astro_touch.cpp", "astro_hid.cpp", "netdisk.cpp", "boot_device_rk3588.cpp", "nvram_controller.cpp", "nvram_persist.cpp", "nvram_store.cpp", "astro_service.cpp", "astro_vm.cpp", "g610_interrupts.cpp",
           "rk3588_mali_sync.cpp", "astro_iomfb.cpp", "astro_frames.cpp", "rk3588_eth_registry.cpp", "osmetaclass_lock.cpp", "kext_runtime.cpp")


# What macOS sees of the display is Malum's service for the RK3588's HDMI output, and of the GPU the one for the Mali-G610.
# These copies are for the Astro's panel and its Mali-G57.
NOTE_SUBMIT = """void note_submit(MfbUcState &st, const IOExternalMethodArguments &args, IOReturn rc) noexcept {
    static uint32_t good, bad, width;
    if (!rc && args.structureInput && args.structureInputSize == 0x6e0) { // the first of each new size, too
        uint32_t of[0xc0 / 4];
        mem_copy(of, args.structureInput, sizeof(of));
        if (of[0x9c / 4] && __atomic_exchange_n(&width, of[0xb4 / 4], __ATOMIC_RELAXED) != of[0xb4 / 4]) __atomic_store_n(&good, 1u, __ATOMIC_RELAXED);
    }
    if (__atomic_fetch_add(rc == kIOReturnSuccess ? &good : &bad, 1u, __ATOMIC_RELAXED) >= (rc == kIOReturnSuccess ? 2u : 8u)) return;
    klog("[ASTRO-DISPLAY] picture: result %x, %u bytes\\n", uint32_t(rc), uint32_t(args.structureInputSize));
    if (!args.structureInput || args.structureInputSize != 0x6e0) return;
    uint32_t in[0x158 / 4];
    mem_copy(in, args.structureInput, sizeof(in));
    const uint32_t *from = in + 0xac / 4, *to = in + 0x10c / 4;
    klog("[ASTRO-DISPLAY]   layers %x off %x, surface %u, from %d %d %d %d to %d %d %d %d\\n", in[0x14c / 4], in[0x150 / 4], in[0x9c / 4],
         from[0], from[1], from[2], from[3], to[0], to[1], to[2], to[3]);
    Mapping m{};
    if (!in[0x9c / 4] || !m.lookup(st, in[0x9c / 4])) return;
    klog("[ASTRO-DISPLAY]   format %x, %u bytes a pixel, %u a row, %u x %u\\n", uint32_t(kpi_IOSurface_getPixelFormat(m.surface)),
         uint32_t(kpi_IOSurface_getBytesPerElement(m.surface)), uint32_t(kpi_IOSurface_getBytesPerRow(m.surface)),
         uint32_t(kpi_IOSurface_getWidth(m.surface)), uint32_t(kpi_IOSurface_getHeight(m.surface)));
}

"""

CREATE_PICTURE = """constexpr uint32_t kPictureFlags = MALUM_MALI_BO_UNMAPPED | 1u << 4; // gpu/metal/present.c asks with it

static IOReturn create_picture(uintptr_t owner, uint64_t n, uint64_t *out) noexcept {
    char name[32]{};
    kpi_proc_selfname(name, sizeof(name));
    if (!g610::plane_rights(kpi_kauth_getuid(), name)) return kIOReturnNotPrivileged;
    Bo b{};
    uint64_t pa = 0;
    b.cpu = rk3588_hdmi::picture_memory(n, pa);
    if (!b.cpu) return kIOReturnBadArgument;
    if (!reserve(owner, PICTURE_BYTES)) return kIOReturnNoMemory;
    b.cache = kIOMapCopybackCache;
    b.md = kpi_IOMemoryDescriptor_withPhysicalAddress(pa, PICTURE_BYTES, kIODirectionInOut);
    b.wired = b.md && !kpi_IOGeneralMemoryDescriptor_prepare(b.md, kIODirectionInOut);
    if (b.wired && install_buffer(owner, b, PICTURE_BYTES, MALUM_MALI_BO_UNMAPPED, out)) return kIOReturnSuccess;
    drop(b);
    ScopedIoLock guard(lock);
    vm_release_bytes_locked(owner, PICTURE_BYTES);
    return kIOReturnNoMemory;
}

IOReturn create_buffer("""

SERVICE = {
    "rk3588_hdmi_iomfb.cpp": ("astro_iomfb.cpp", (
        ("MalumRk3588MobileFramebuffer", "AstroMobileFramebuffer", 3),
        ("[RK3588-HDMI]", "[ASTRO-DISPLAY]", 4),
        # No layer of its own for the pointer yet: WindowServer draws it into its pictures
        ('    kpi_IORegistryEntry_setPropU64(mfb, "CursorPlane", cursor_layer, 32u);\n', "", 1),
        ("constexpr unsigned cursor_layer = 1;\n", "", 1),
        ('dict_set_u32(layers, "MaxNumLayers", 2u);', 'dict_set_u32(layers, "MaxNumLayers", 1u);', 1),
        # The size in centimetres, which macOS only reads of an external display. Without it Control Center looks for modes in steps of nothing
        # until the memory is full. They are the panel's own, so macOS takes it for a Retina display and draws two pixels for one. With the
        # limits, which are those of Malum's display on the Pi, it offers other sizes, too, and leaves it to us to fit them to the panel
        ("    // IOAV element IDs at 0x10/0x18", """    if (OSObject *about = kpi_OSDictionary_withCapacity(6u)) {
        dict_set_u32(about, "MaxHorizontalImageSize", 28u);
        dict_set_u32(about, "MaxVerticalImageSize", 13u);
        dict_set_u32(about, "NativeFormatHorizontalPixels", g_width);
        dict_set_u32(about, "NativeFormatVerticalPixels", g_height);
        dict_set_u32(about, "PreciseAspectRatio", (g_width << 16) / g_height);
        if (OSObject *product = kpi_OSDictionary_withCapacity(4u)) { // made up. macOS finds the file with more sizes by the two numbers: image/
            dict_set_u32(product, "LegacyManufacturerID", 0x4153u);
            dict_set_u32(product, "ProductID", 0x5347u);
            dict_set_str(product, "ProductName", "Astro Slide");
            kpi_OSDictionary_setObject(about, "ProductAttributes", product);
            kpi_OSObject_release(product);
        }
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

    // IOAV element IDs at 0x10/0x18""", 1),
        # The text comes back when the program that has shown pictures ends
        ("    notify_forget(self);\n    return kpi_IOService_terminate", "    notify_forget(self);\n    if (st->last_surface_id[0]) show_console();\n    return kpi_IOService_terminate", 1),
        ("namespace malum::rk3588_hdmi {\nnamespace {", "namespace malum::rk3588_hdmi {\nvoid show_console() noexcept;\nnamespace {", 1),
        # WindowServer's pictures have 16-bit colours here
        ("""kpi_IOSurface_getPixelFormat(surface) != 0x42475241 ||
            kpi_IOSurface_getBytesPerElement(surface) != 4)
            return false;
""", """kpi_IOSurface_getBytesPerElement(surface) != (kpi_IOSurface_getPixelFormat(surface) == 0x52476841 ? 8u : 4u))
            return false;
        layer.half = kpi_IOSurface_getPixelFormat(surface) == 0x52476841; // RGhA
        if (layer.half ? pointer : kpi_IOSurface_getPixelFormat(surface) != 0x42475241) return false;
""", 1),
        # Pictures of another size than the panel's are fitted to it, wherever macOS wants them
        ("uint64_t(l.from.height) == kpi_IOSurface_getHeight(surface) && !l.to.x && !l.to.y &&\n               l.to.width == int(kMode.width) && l.to.height == int(kMode.height);",
         "uint64_t(l.from.height) == kpi_IOSurface_getHeight(surface);", 1),
        ("    case 52u: /* SwapCancel */", """    case 53u: /* SetCanvasSize: the plug-in looks at the properties */
        if (!args->scalarInput || args->scalarInputCount < 2u || args->scalarInput[0] - 1u >= 4096u || args->scalarInput[1] - 1u >= 2560u) {
            ret = kIOReturnBadArgument;
            break;
        }
        klog("[ASTRO-DISPLAY] macOS wants a canvas of %u x %u\\n", uint32_t(args->scalarInput[0]), uint32_t(args->scalarInput[1]));
        kpi_IORegistryEntry_setPropU64(static_cast<IOService *>(g_mfb_instance), "canvas-width", args->scalarInput[0], 32u);
        kpi_IORegistryEntry_setPropU64(static_cast<IOService *>(g_mfb_instance), "canvas-height", args->scalarInput[1], 32u);
        ret = kIOReturnSuccess;
        break;
    case 52u: /* SwapCancel */""", 1),
        # Malum's code refuses most pictures without a word. Say why, a few times
        ("        ret = submit(self, *st, *args);\n", "        ret = submit(self, *st, *args);\n        note_submit(*st, *args, ret);\n", 1),
        ("void mfb_uc_dtor_d1(void *self) noexcept {", NOTE_SUBMIT + "void mfb_uc_dtor_d1(void *self) noexcept {", 1))),
    "rk3588_hdmi_frame.cpp": ("astro_frames.cpp", (("[RK3588-HDMI]", "[ASTRO-DISPLAY]", 1),)),
    "rk3588_hdmi_mode.hpp": ("rk3588_hdmi_mode.hpp", (
        # 60 Hz is only what macOS wants to hear: the panel has a memory of its own and is sent whole pictures
        ("""1920,
                                                   1080,
                                                   60000,
                                                   280,
                                                   88,
                                                   44,
                                                   45,
                                                   4,
                                                   5,
                                                   148500000,""", "2340, 1080, 60000, 60, 20, 10, 20, 8, 2, 158400000,", 1),
        ("kBankBytes = 8u << 20", "kBankBytes = 16u << 20", 1))),
    "../mali-g610/g610_service.cpp": ("astro_service.cpp", (('"Arm Mali-G610"', '"Arm Mali-G57"', 1),)),
    # The GPU draws into the panel's two pictures. They become buffers like any other, for WindowServer only, and stay mapped
    "../mali-g610/g610_vm.cpp": ("astro_vm.cpp", (
        ('#include "platform_helpers.hpp"\n', '#include "platform_helpers.hpp"\n#include "g610_client.hpp"\n#include "../../boot/picture.h"\n\nnamespace malum::rk3588_hdmi {\nuint8_t *picture_memory(uint64_t n, uint64_t &pa) noexcept;\n}\nnamespace malum::g610 {\nvoid count_flush(uint64_t bytes, uint64_t begin) noexcept;\n}\n', 1),
        ("IOReturn create_buffer(", CREATE_PICTURE, 1),
        ("        cpu_cache_clean(b->cpu + offset, n);", "        { const uint64_t from = now_usec(); cpu_cache_clean(b->cpu + offset, n); g610::count_flush(n, from); }", 1),
        ("        cpu_cache_clean_inv(b->cpu + offset, n);", "        { const uint64_t from = now_usec(); cpu_cache_clean_inv(b->cpu + offset, n); g610::count_flush(n, from); }", 1),
        ("    if (!arg || (flags & ~MALUM_MALI_BO_VALID_FLAGS)) return kIOReturnBadArgument;\n", "    if (!imported && flags == kPictureFlags) return create_picture(owner, arg, out);\n    if (!arg || (flags & ~MALUM_MALI_BO_VALID_FLAGS)) return kIOReturnBadArgument;\n", 1),
        ("if (back.bytes <= (8u << 20) && v.tree.map(back_va, back.phys, back.bytes, true, false, true)) {\n            v.publish();\n            g610::changed(owner);\n", "if (back.bytes) {\n", 1),
        ("""        v.tree.remove(back_va, v.back.bytes);
        // On failure only confirmed eviction at close may return the bank.
        if (!revoke_client(owner)) return kIOReturnIOError;
""", "", 1),
        # Frames that come after this one may be on the GPU already
        ("seq && seq == v.sequence && seq > v.acquired_at && !v.picture_lost", "seq && !v.picture_lost", 1))),
    # The network disk, whose folder has the Raspberry Pi's Ethernet, too
    "../../rp1/netdisk.cpp": ("netdisk.cpp", ()),
    "rk3588_iomfb.hpp": ("rk3588_iomfb.hpp", ()),
    "rk3588_pointer.hpp": ("rk3588_pointer.hpp", (
        ("    uint32_t stride = 0;\n    Rect from{}, to{};\n", "    uint32_t stride = 0; // in words\n    bool half = false; // two words a pixel, half_colour.hpp\n    Rect from{}, to{};\n", 1),
        ("stride < width ||", "stride < width * (half ? 2u : 1u) ||", 1),
        ("return !to.x && !to.y && to.width == int(kMode.width) && to.height == int(kMode.height) &&\n               from.width == to.width && from.height == to.height;", "return true;", 1))),
    "rk3588_scanout.hpp": ("rk3588_scanout.hpp", ()),
}


def copy_service() -> None:
    for name, (to, changes) in SERVICE.items():
        text = (pack.MALUM / "drivers/experimental/rk3588" / name).read_text()
        for old, new, times in changes:
            if text.count(old) != times:
                raise SystemExit(f"build.py: {name} has {text.count(old)} times and not {times}: {old.strip()}")
            text = text.replace(old, new)
        (BUILD / to).write_text(text)


def main() -> None:
    BUILD.mkdir(parents=True, exist_ok=True)
    copy_service()
    symbols, _ = gen_vma2_kpi.load_symbols(WORK / "vma2_arm64.img")
    lines = [f"#define ASTRO_{name.upper()} {symbols['_' + name]:#x}ULL" for name in ("sock_socket", "sock_ioctl", "sock_close", "kernel_sysctlbyname")]
    lines += [f"#define ASTRO_NET_PA {pack.NET_PA:#x}ULL", f"#define ASTRO_NET_BYTES {pack.NET_BYTES:#x}u", f"#define PICTURES_PA {pack.PICTURES_PA:#x}ULL"]
    (BUILD / "astro_addresses.h").write_text("/* made by build.py */\n#pragma once\n" + "\n".join(lines) + "\n")
    board = board_file.Board(folder=HERE, name="Astro Slide 5G", sources=SOURCES,
                             folders=(BUILD, pack.MALUM / "core/kext", pack.MALUM / "drivers/experimental/rk3588", pack.MALUM / "drivers/experimental/mali-g610", HERE))
    board_file.find = lambda name, experimental=False: board
    sys.argv = [sys.argv[0], "--kc-ref", str(WORK / "vma2_arm64.img"), "--kc-in", str(WORK / "vma2_arm64_e.img"),
                "--kc-out", str(BUILD / "vma2_astro.img"), "--build-dir", str(BUILD)]
    build_malum_kext.main()


if __name__ == "__main__":
    main()
