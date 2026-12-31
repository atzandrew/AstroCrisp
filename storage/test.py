#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Rehearses repartition.sh in QEMU, on a disk as large as the Astro's with its real partition tables, and Debian's file system as large as there.

    test.py LAYOUT BUNDLE.tar START.bin END.bin DEBIAN-ROOTFS.img [all|cut|refused...]     (START, END: the unit up to `super`, and from `flashinfo` on)

Uses the kernel and the RAM disk of ../bootmenu. The disk hangs on USB here, with the same blocks of 4096 bytes."""
import fcntl
import hashlib
import os
import re
import struct
import subprocess
import sys
import time
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "boot"))
import pack  # noqa: E402

WORK, MENU, B = HERE.parent / "build/storage", HERE.parent / "build/bootmenu", 4096


def clone(source: Path, to: Path) -> Path:
    subprocess.run(["cp", "--reflink=always", source, to], check=True)
    return to


def guest(disk: Path, run: str, name: str, cut: str | None = None, limit: int = 540) -> str:
    log = WORK / f"{name}.log"
    log.unlink(missing_ok=True)
    qemu = subprocess.Popen(["qemu-system-aarch64", "-M", "virt,virtualization=on,gic-version=3,its=off", "-cpu", "cortex-a55", "-smp", "2", "-m", "2G", "-display", "none", "-serial", f"file:{log}",
                             "-no-reboot", "-kernel", WORK / "Image", "-initrd", WORK / "ramdisk.gz", "-append", f"console=ttyAMA0 loglevel=4 panic=5 cma=64M printk.devkmsg=on rdinit=/test_init astro.noroot astro.ufsrw=1 run={run}",
                             "-drive", f"if=none,id=d,format=raw,file={disk},cache=unsafe,discard=unmap,detect-zeroes=unmap", "-device", "qemu-xhci", "-device", "usb-storage,drive=d,logical_block_size=4096,physical_block_size=4096"])
    start = time.monotonic()
    try:
        while time.monotonic() - start < limit and qemu.poll() is None:
            time.sleep(0.3)
            text = log.read_text(errors="replace") if log.exists() else ""
            if "RESULT all" in text or (cut and cut in text):
                break
    finally:
        qemu.kill()  # as when the power goes
        qemu.wait()
    return log.read_text(errors="replace")


def content(disk: Path, areas: tuple) -> tuple[str, int]:
    """Checksum and size of all that is not zero in these areas (first block, end). Holes read as zeros and are skipped"""
    h, much = hashlib.sha256(), 0
    with disk.open("rb") as f:
        for a, b in ((a * B, b * B) for a, b in areas):
            at = a
            while at < b:
                try:
                    data = os.lseek(f.fileno(), at, os.SEEK_DATA)
                except OSError:
                    break
                hole = min(os.lseek(f.fileno(), data, os.SEEK_HOLE), b)
                at = data
                while at < hole:
                    piece = os.pread(f.fileno(), min(1 << 22, hole - at), at)
                    if any(piece):
                        h.update(struct.pack("<Q", at) + piece)
                        much += len(piece)
                    at += len(piece)
    return h.hexdigest(), much


def outside(disk: Path, first: int, end: int) -> str:
    """All but the two tables and the place of userdata"""
    return content(disk, ((6, first), (end, disk.stat().st_size // B - 8)))[0]


def tables(disk: Path) -> tuple[bytes, bytes]:
    with disk.open("rb") as f:
        start = f.read(6 * B)
        f.seek(-8 * B, 2)
        return start, f.read()


def main() -> int:
    layout, bundle, start, end, rootfs = map(Path, sys.argv[1:6])
    WORK.mkdir(parents=True, exist_ok=True)
    plan = dict(line.split("=") for line in (layout / "layout").read_text().split())
    n = {k: int(v) for k, v in plan.items() if v.isdigit()}
    old, new = [tuple((layout / f"{w}-{p}").read_bytes() for p in ("start", "end")) for w in ("old", "new")]
    (WORK / "Image").write_bytes(zlib.decompressobj(31).decompress((MENU / "kernel").read_bytes()))
    (WORK / "repart.tar").write_bytes(bundle.read_bytes())
    subprocess.run([sys.executable, HERE.parent / "bootmenu/build.py", "--extra", HERE / "test_init", "--extra", WORK / "repart.tar", "--out", WORK], check=True)
    checks = []

    def check(what: str, good: bool) -> None:
        checks.append(good)
        print(f"{'ok  ' if good else 'FAIL'} {what}", flush=True)

    # The disk
    fs = clone(rootfs, WORK / "fs.img")
    os.truncate(fs, n["DATA_OLD"] * B)
    subprocess.run(["/usr/sbin/e2fsck", "-fp", fs], check=False, capture_output=True)
    subprocess.run(["/usr/sbin/resize2fs", fs], check=True, capture_output=True)
    base = WORK / "base.img"
    with base.open("wb") as f, fs.open("rb") as source:
        f.truncate(n["BLOCKS"] * B)
        f.write(start.read_bytes())
        for i in range(300):  # marks where `super` is
            f.seek((309248 + i * 5000) * B)
            f.write(hashlib.sha256(bytes([i % 256, i // 256])).digest() * 128)
        f.seek((n["DATA_FIRST"] + n["DATA_OLD"]) * B)
        f.write(end.read_bytes())
        f.flush()
        fcntl.ioctl(f, 0x4020940D, struct.pack("<qQQQ", source.fileno(), 0, n["DATA_OLD"] * B, n["DATA_FIRST"] * B))
    fs.unlink()
    check("the disk has the Astro's tables", tables(base) == old)
    before = outside(base, n["DATA_FIRST"], n["DATA_FIRST"] + n["DATA_OLD"])
    same = lambda d: outside(d, n["DATA_FIRST"], n["DATA_FIRST"] + n["DATA_OLD"]) == before
    files = re.search(r"RESULT fill (\d+)", guest(base, "fill", "fill"))
    check(f"Debian is filled: {files and files[1]} files with checksums", bool(files))
    behind = content(base, ((n["DATA_FIRST"] + n["DATA_NEW"], n["DATA_FIRST"] + n["DATA_OLD"]),))[1]
    check(f"{behind >> 20} MiB of it are where macOS's partitions will be", behind > 200 << 20)
    if not all(checks):
        return 1
    whole = f"RESULT look 0 {files[1]} good, 0 bad" if files else "?"

    def all_of_it() -> None:
        d = clone(base, WORK / "go.img")
        t = guest(d, "check,go,look,go", "go")
        check("check, go", "RESULT check 0" in t and t.count("RESULT go 0") == 2 and "it is done already" in t)
        check("the new tables, and nothing else has changed", tables(d) == new and same(d))
        check("Debian's files are whole after it", whole in t)
        u = clone(d, WORK / "undo.img")
        t = guest(u, "undo,look,undo", "undo")
        check("undo: the old tables, nothing else has changed, the files are whole", t.count("RESULT undo 0") == 2 and tables(u) == old and same(u) and whole in t)
        u.unlink()

    def power_cut() -> None:
        d = clone(base, WORK / "cut.img")
        t = guest(d, "pause,go", "cut", cut="PAUSE")
        check("the power goes between the two tables: the first is the old one, the second the new one", "PAUSE" in t and "writing the first" not in t and tables(d) == (old[0], new[1]))
        u = clone(d, WORK / "cut-undo.img")
        t = guest(d, "look,check,go,look", "cut2")
        check("after that Debian is whole, and go ends the work", t.count(whole) == 2 and "tables: between" in t and "RESULT go 0" in t and tables(d) == new and same(d))
        d.unlink()
        t = guest(u, "undo,look", "cut-undo")
        check("or undo goes back", "RESULT undo 0" in t and whole in t and tables(u) == old and same(u))
        u.unlink()

    def refused() -> None:
        d = clone(base, WORK / "bad.img")
        with d.open("r+b") as f:
            f.seek(-8 * B + 200, 2)
            f.write(b"x")
        was = tables(d)
        t = guest(d, "check,go,undo,look", "bad")
        check("a table that is not the known one: refused, nothing written", all(f"RESULT {w} 1" in t for w in ("check", "go", "undo")) and tables(d) == was and same(d) and whole in t)
        d.unlink()

    jobs = {"all": all_of_it, "cut": power_cut, "refused": refused}
    with ThreadPoolExecutor(3) as pool:
        for job in [pool.submit(jobs[j]) for j in sys.argv[6:] or jobs]:
            job.result()
    base.unlink()
    print(f"the new disk is {WORK / 'go.img'}")
    return 0 if all(checks) else 1


if __name__ == "__main__":
    sys.exit(main())
