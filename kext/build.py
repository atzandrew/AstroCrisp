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
SOURCES = ("astro_entry.cpp", "astro_net.cpp", "rk3588_eth_registry.cpp", "osmetaclass_lock.cpp", "kext_runtime.cpp")


def main() -> None:
    BUILD.mkdir(parents=True, exist_ok=True)
    symbols, _ = gen_vma2_kpi.load_symbols(WORK / "vma2_arm64.img")
    lines = [f"#define ASTRO_{name.upper()} {symbols['_' + name]:#x}ULL" for name in ("sock_socket", "sock_ioctl", "sock_close")]
    lines += [f"#define ASTRO_NET_PA {pack.NET_PA:#x}ULL", f"#define ASTRO_NET_BYTES {pack.NET_BYTES:#x}u"]
    (BUILD / "astro_addresses.h").write_text("/* made by build.py */\n#pragma once\n" + "\n".join(lines) + "\n")
    board = board_file.Board(folder=HERE, name="Astro Slide 5G", sources=SOURCES,
                             folders=(pack.MALUM / "core/kext", pack.MALUM / "drivers/experimental/rk3588", HERE))
    board_file.find = lambda name, experimental=False: board
    sys.argv = [sys.argv[0], "--kc-ref", str(WORK / "vma2_arm64.img"), "--kc-in", str(WORK / "vma2_arm64_e.img"),
                "--kc-out", str(BUILD / "vma2_astro.img"), "--build-dir", str(BUILD)]
    build_malum_kext.main()


if __name__ == "__main__":
    main()
