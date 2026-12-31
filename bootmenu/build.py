#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Makes the boot menu's RAM disk, and an image for boot_a from one that is there already.

    build.py --base ../astro-linux618/out/boot-NAME.img

Kernel, device tree and command line are taken from the base image byte for byte: astro-linux618's own script has checked them. Only the
RAM disk is another one. It holds astro-linux618's init, too, so this needs that repo beside this one, or in $ASTRO_LINUX. Flashes nothing."""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
OUT = HERE.parent / "build/bootmenu"
LINUX = Path(os.environ.get("ASTRO_LINUX", HERE.parent.parent / "astro-linux618"))
PARTITION = 0x2800000  # boot_a
STAY = "\tgrep -qw astro.noroot /proc/cmdline && {"  # in init: stay in the rescue system


def run(*command) -> str:
    return subprocess.run([str(c) for c in command], check=True, capture_output=True, text=True).stdout


def packer():
    """astro-linux618's own, whose layout is that of the image the Astro came with"""
    spec = importlib.util.spec_from_file_location("mkbootimg", LINUX / "bin/mkbootimg.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def make_ramdisk(to: Path, extra: list[Path]) -> None:
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        for name in ("bin", "dev", "proc", "sys", "tmp"):
            (root / name).mkdir()
        old = (LINUX / "initramfs/init").read_text()
        if old.count(STAY) != 1:
            raise SystemExit("astro-linux618's init has changed: the place where it stays in the rescue system is not found")
        (root / "init.debian").write_text(old.replace(STAY, STAY.replace("grep", "{ [ -e /rescue ] || grep").replace(" && {", "; } && {")))
        shutil.copy(HERE / "init", root / "init")
        shutil.copy(HERE / "macos.sh", root / "bin/macos.sh")
        busybox = Path(os.environ.get("BUSYBOX", "/usr/bin/busybox")).resolve()
        if "statically linked" not in run("file", busybox) or "aarch64" not in run("file", busybox):
            raise SystemExit(f"{busybox} is not a static program for arm64")
        shutil.copy(busybox, root / "bin/busybox")
        for name in ("astro-disp", "astro-console"):
            shutil.copy(LINUX / "initramfs" / name, root / "bin" / name)
        nolibc = LINUX / "build/src/tools/include/nolibc"
        run("clang", "--target=aarch64-linux-gnu", "-Os", "-Wall", "-Werror", "-static", "-nostdlib", "-ffreestanding", "-fno-stack-protector", "-fuse-ld=lld",
            "-include", nolibc / "nolibc.h", "-I", nolibc, HERE / "menu.c", "-o", root / "bin/menu")
        for file in extra:
            shutil.copy(file, root / file.name)
        for file in [root / "init", root / "init.debian", *(root / "bin").iterdir(), *(root / f.name for f in extra)]:
            file.chmod(0o755)
        names = "\n".join(sorted(str(p.relative_to(root)) for p in root.rglob("*")))
        cpio = subprocess.run(["cpio", "-o", "-H", "newc", "--owner=0:0", "--quiet", "--reproducible"], input=names.encode(), cwd=root, check=True, capture_output=True).stdout
        to.write_bytes(subprocess.run(["gzip", "-9n"], input=cpio, check=True, capture_output=True).stdout)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--base", type=Path, help="an image from astro-linux618's build-boot-img.sh; without it only the RAM disk is made")
    ap.add_argument("--extra", type=Path, action="append", default=[], help="another file for the RAM disk's top folder (for test.py)")
    ap.add_argument("--out", type=Path, default=OUT)
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    ramdisk = args.out / "ramdisk.gz"
    make_ramdisk(ramdisk, args.extra)
    print(f"{ramdisk}: {ramdisk.stat().st_size >> 10} KiB")
    if not args.base:
        return
    tool = packer()
    base = tool.split_stock(args.base.read_bytes())
    (args.out / "kernel").write_bytes(base["kernel"])  # for test.py
    image = args.out / "boot-menu.img"
    image.write_bytes(tool.pack(**base | {"ramdisk": ramdisk.read_bytes()}))
    used = image.stat().st_size
    if used > PARTITION - 0x20000:
        raise SystemExit(f"{used} bytes do not fit in boot_a")
    # The boot loader does not load an image without this, whoever has signed it (astro-linux618, build-boot-img.sh)
    run("avbtool", "add_hash_footer", "--image", image, "--partition_name", "boot", "--partition_size", PARTITION, "--algorithm", "SHA256_RSA2048",
        "--key", LINUX / "build/avb/astro-dev-rsa2048.pem", "--rollback_index", 0)
    made = tool.split_stock(image.read_bytes())
    if made != base | {"ramdisk": ramdisk.read_bytes()} or image.stat().st_size != PARTITION:
        raise SystemExit("the image is not what it should be")
    if "Partition Name:        boot" not in run("avbtool", "info_image", "--image", image):
        raise SystemExit("the image has no footer")
    print(f"{image}: {used >> 20} of {PARTITION >> 20} MiB used, kernel, device tree and command line as in {args.base.name}\nSHA-256 {hashlib.sha256(image.read_bytes()).hexdigest()}")


if __name__ == "__main__":
    main()
