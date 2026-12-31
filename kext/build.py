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
SOURCES = ("astro_entry.cpp", "astro_net.cpp", "astro_display.cpp", "astro_gpu.cpp", "astro_jobs.cpp", "astro_service.cpp", "g610_vm.cpp", "g610_interrupts.cpp",
           "rk3588_mali_sync.cpp", "astro_iomfb.cpp", "astro_frames.cpp", "rk3588_eth_registry.cpp", "osmetaclass_lock.cpp", "kext_runtime.cpp")


# What macOS sees of the display is Malum's service for the RK3588's HDMI output, and of the GPU the one for the Mali-G610.
# These copies are for the Astro's panel and its Mali-G57.
SERVICE = {
    "rk3588_hdmi_iomfb.cpp": ("astro_iomfb.cpp", (
        ("MalumRk3588MobileFramebuffer", "AstroMobileFramebuffer", 3),
        ("[RK3588-HDMI]", "[ASTRO-DISPLAY]", 4),
        # No layer of its own for the pointer yet: WindowServer draws it into its pictures
        ('    kpi_IORegistryEntry_setPropU64(mfb, "CursorPlane", cursor_layer, 32u);\n', "", 1),
        ("constexpr unsigned cursor_layer = 1;\n", "", 1),
        ('dict_set_u32(layers, "MaxNumLayers", 2u);', 'dict_set_u32(layers, "MaxNumLayers", 1u);', 1),
        # Built in: IOMobileFramebufferGetMainDisplay only takes such a one
        ('setPropBool(mfb, "external", true)', 'setPropBool(mfb, "external", false)', 1),
        # The text comes back when the program that has shown pictures ends
        ("    notify_forget(self);\n    return kpi_IOService_terminate", "    notify_forget(self);\n    if (st->last_surface_id[0]) show_console();\n    return kpi_IOService_terminate", 1),
        ("namespace malum::rk3588_hdmi {\nnamespace {", "namespace malum::rk3588_hdmi {\nvoid show_console() noexcept;\nnamespace {", 1))),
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
    "rk3588_iomfb.hpp": ("rk3588_iomfb.hpp", ()),
    "rk3588_pointer.hpp": ("rk3588_pointer.hpp", ()),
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
    lines = [f"#define ASTRO_{name.upper()} {symbols['_' + name]:#x}ULL" for name in ("sock_socket", "sock_ioctl", "sock_close")]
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
