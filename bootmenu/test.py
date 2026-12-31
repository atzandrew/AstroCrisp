#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tries the boot menu in QEMU: the Astro's own kernel, the real RAM disk, and a disk with a real Debian for the Astro in `userdata`.

    build.py --base IMAGE; ../boot/pack.py --machine qemu; test.py DEBIAN-ROOTFS.img [CASE...]

What QEMU cannot show: the panel, the volume and power keys, the watchdog, and all that Debian's drivers do to the Astro's hardware.
In the case "macos", stage2.sh is the real one but for the line that needs stop_dma.ko, which only loads on the Astro."""
from __future__ import annotations

import fcntl
import hashlib
import struct
import subprocess
import sys
import time
import uuid
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "boot"))
import pack  # noqa: E402
import run_qemu  # noqa: E402

BUILD = HERE.parent / "build/bootmenu"
WORK = BUILD / "test"
STOP = 'insmod "$here/stop_dma.ko" ||'
# name: (what is wrong with macOS's files, keys as (after this text, key), texts that must come in this order, texts that must not come, RAM)
CASES = {
    "nothing": (None, (), ("Debian starts in", "chosen: debian", "booting Debian", "running in system mode"), ("chosen: macos",), "2G"),
    "rescue": (None, (("Debian starts in", "4"),), ("chosen: rescue", "staying in the rescue initramfs"), ("booting Debian",), "2G"),
    "poweroff": (None, (("Debian starts in", "p"),), ("chosen: poweroff", "reboot: Power down"), ("booting Debian",), "2G"),
    "restart": (None, (("Debian starts in", "ctrl-alt-backspace"),), ("chosen: restart", "reboot: Restarting system"), ("booting Debian",), "2G"),
    "backspace": (None, (("Debian starts in", "backspace"), ("Debian starts in", "ctrl-backspace"), ("Debian starts in", "ret")), ("chosen: debian",), ("chosen: restart",), "2G"),
    "keys": (None, (("Debian starts in", "down"), ("Debian starts in", "down"), ("Debian starts in", "down"), ("Debian starts in", "down"), ("Debian starts in", "down"), ("Debian starts in", "ret")), ("chosen: debian",), ("chosen: macos",), "2G"),
    "damaged": ("damaged", (("Debian starts in", "m"),), ("chosen: macos", "a file is damaged: macos.img: FAILED", "SCREEN", "Debian starts in", "chosen: debian", "booting Debian", "running in system mode"), ("files are good",), "2G"),
    "missing": ("missing", (("Debian starts in", "m"),), ("chosen: macos", "it is not installed", "SCREEN", "Debian starts in", "chosen: debian"), ("files are good",), "2G"),
    "test": ("only test", (("Debian starts in", "t"),), ("chosen: test", "files are good", "hardware is set up", "starting macOS"), ("cannot start",), "8G"),
    "again": ("again", (("Debian starts in", "m"),), ("chosen: macos", "starting macOS", "Booting Linux on physical CPU", "SCREEN", "Debian starts in", "chosen: debian"), ("cannot start",), "2G"),
    "macos": (None, (("Debian starts in", "down"), ("Debian starts in", "ret")), ("chosen: macos", "files are good", "hardware is set up", "starting macOS"), ("cannot start",), "8G"),
}


def make_disk(rootfs: Path, to: Path, wrong: str | None) -> None:
    """A disk of 512-byte blocks whose only partition is a copy of Debian, sharing its blocks, with macOS's files in it"""
    root = to.with_suffix(".ext4")
    subprocess.run(["cp", "--reflink=auto", rootfs, root], check=True)
    if wrong != "missing":
        boot = HERE.parent / "boot"
        stage2 = (boot / "stage2.sh").read_text()
        assert stage2.count(STOP) == 1
        files = {"macos.img": HERE.parent / "build/boot/astrocrisp-qemu.img", "macos.disk": HERE.parent / "build/boot/restore.disk", "kexec_load.py": boot / "kexec_load.py",
                 "stage2.sh": stage2.replace(STOP, 'echo "no stop_dma.ko in QEMU" ||').encode(), "stop_dma.ko": b"-", "keep_display.ko": b"-", "NO_WIFI": b"-"}
        if wrong == "again":  # in stage2.sh's place: the menu itself, by try.py
            files |= {"stage2.sh": b'set -e\ncd "$(dirname "$0")"\npython3 try.py kernel ramdisk.gz\nexec python3 kexec_load.py --go\n',
                      "try.py": HERE / "try.py", "kernel": BUILD / "kernel", "ramdisk.gz": WORK / "ramdisk.gz"}
        folder = "/var/lib/astrocrisp" + ("-test" if wrong == "only test" else "")
        sums, commands = "", f"mkdir {folder}\n"
        for name, content in files.items():
            path = content
            if isinstance(content, bytes):
                path = to.with_suffix("." + name)
                path.write_bytes(content)
            sums += f"{hashlib.sha256(b'other' if wrong == 'damaged' and name == 'macos.img' else path.read_bytes()).hexdigest()}  {name}\n"
            commands += f"write {path} {folder}/{name}\n"
        to.with_suffix(".sums").write_text(sums)
        commands += f"write {to.with_suffix('.sums')} {folder}/SHA256SUMS\n"
        said = subprocess.run(["/usr/sbin/debugfs", "-w", "-f", "-", root], input=commands, text=True, capture_output=True)
        if "No space" in said.stderr or "rror" in said.stderr:
            raise SystemExit(said.stderr)
    size, first = root.stat().st_size, 2048
    last = first + size // 512 - 1
    total = last + 1 + 2048
    entry = uuid.UUID("0fc63daf-8483-4772-8e79-3d69d8477de4").bytes_le + uuid.uuid4().bytes_le + struct.pack("<QQQ", first, last, 0) + "userdata".encode("utf-16le").ljust(72, b"\0")
    table = entry.ljust(128 * 128, b"\0")
    disk_id = uuid.uuid4().bytes_le

    def header(own: int, other: int, at: int) -> bytes:
        parts = lambda crc: struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, crc, 0, own, other, 34, total - 34, disk_id, at, 128, 128, zlib.crc32(table))
        return parts(zlib.crc32(parts(0))).ljust(512, b"\0")
    with to.open("wb") as disk, root.open("rb") as source:
        disk.truncate(total * 512)
        disk.write(bytes(446) + struct.pack("<8BII", 0, 0, 2, 0, 0xEE, 255, 255, 255, 1, total - 1) + bytes(48) + b"\x55\xaa" + header(1, total - 1, 2) + table)
        disk.seek((total - 33) * 512)
        disk.write(table + header(total - 1, 1, total - 33))
        disk.flush()
        fcntl.ioctl(disk, 0x4020940D, struct.pack("<qQQQ", source.fileno(), 0, size, first * 512))  # FICLONERANGE
    root.unlink()


def in_order(text: str, wanted: tuple) -> str | None:
    """The first that does not come after the one before it"""
    at = 0
    for w in wanted:
        at = text.find(w, at)
        if at < 0:
            return w
        at += len(w)
    return None


def try_case(name: str, rootfs: Path) -> tuple[str, bool, str]:
    wrong, keys, wanted, unwanted, ram = CASES[name]
    disk, serial, monitor_at = WORK / f"{name}.disk", WORK / f"{name}.log", WORK / f"{name}.qmp"
    make_disk(rootfs, disk, wrong)
    serial.unlink(missing_ok=True)
    qemu = subprocess.Popen(["qemu-system-aarch64", "-M", "virt,virtualization=on,secure=on,gic-version=3,its=off", "-cpu", f"cortex-a55,cntfrq={pack.TIMER_HZ}", "-smp", "8" if name == "macos" else "2",
                             "-m", ram, "-display", "none", "-serial", f"file:{serial}", "-no-reboot", "-kernel", WORK / "Image", "-initrd", BUILD / "test/ramdisk.gz",
                             "-append", "console=ttyAMA0 loglevel=7 rdinit=/test_init panic=5 cma=64M printk.devkmsg=on", "-drive", f"if=none,id=disk,format=raw,file={disk},snapshot=on", "-device", "ich9-ahci,id=sata",
                             "-device", "ide-hd,drive=disk,bus=sata.0", "-device", "qemu-xhci", "-device", "usb-kbd", "-qmp", f"unix:{monitor_at},server=on,wait=off"], stderr=subprocess.PIPE)
    start, left, notes = time.monotonic(), list(keys), []
    good = False
    try:
        monitor = run_qemu.Monitor(monitor_at)
        ask = lambda command: str(monitor.call("human-monitor-command", **{"command-line": command}))
        while time.monotonic() - start < (110 if name in ("macos", "damaged") else 70) and qemu.poll() is None:
            time.sleep(0.4)
            text = serial.read_text(errors="replace") if serial.exists() else ""
            if left and left[0][0] in text and "input: QEMU QEMU USB Keyboard" in text:
                ask(f"sendkey {left.pop(0)[1]}")
            if in_order(text, wanted) is None:
                good = True
                break
        text = serial.read_text(errors="replace")
        good = in_order(text, wanted) is None  # QEMU ends when the board switches off or restarts
        if not good:
            notes.append(f"missing: {in_order(text, wanted)!r}")
        if name == "macos" and good:
            good = False
            while time.monotonic() - start < 110 and qemu.poll() is None and not good:
                time.sleep(1)
                log = run_qemu.read_log(monitor.memory(pack.LOG_PA, pack.LOG_BYTES, WORK / "macos.memory"))
                good = b"the script is done" in log
            (WORK / "macos.macos.log").write_bytes(log)
            notes.append("macOS ran its script" if good else f"macOS did not finish its script, {len(log)} bytes of log")
        for u in unwanted:
            if u in text:
                good = False
                notes.append(f"unwanted: {u!r}")
        if name in ("macos", "rescue", "again"):  # nothing may have been written
            written = [d["stats"]["wr_operations"] for d in monitor.call("query-blockstats") if d["device"] == "disk"]
            notes.append(f"writes to the disk: {written}")
            good = good and written == [0]
    except (RuntimeError, OSError) as error:
        notes.append(f"QEMU: {error} {qemu.stderr.read().decode()[-300:] if qemu.poll() is not None else ''}")
        good = False
    finally:
        qemu.terminate()
        qemu.wait(10)
        for file in WORK.glob(f"{name}.*"):
            if file.suffix != ".log":
                file.unlink()
    return name, good, f"{time.monotonic() - start:.0f} s; " + "; ".join(notes)


def main() -> int:
    WORK.mkdir(parents=True, exist_ok=True)
    rootfs, names = Path(sys.argv[1]), sys.argv[2:] or list(CASES)
    (WORK / "Image").write_bytes(zlib.decompressobj(31).decompress((BUILD / "kernel").read_bytes()))
    subprocess.run([sys.executable, HERE / "build.py", "--extra", HERE / "test_init", "--out", WORK], check=True)
    with ThreadPoolExecutor(4) as pool:
        results = list(pool.map(lambda n: try_case(n, rootfs), names))
    for name, good, notes in results:
        print(f"{'ok  ' if good else 'FAIL'} {name}: {notes}")
    return 0 if all(good for _, good, _ in results) else 1


if __name__ == "__main__":
    sys.exit(main())
