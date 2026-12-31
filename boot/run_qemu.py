#!/usr/bin/env python3
"""Runs the qemu image on a virtual machine that is as much like the Astro as QEMU allows, and checks the log in RAM.

QEMU's virt machine with 8 GB has its RAM at the Astro's addresses. It gets a Cortex-A55 with a 13 MHz timer, a GICv3 with
security on and without an ITS, and an entry as from kexec. Passes if every line of the script had its turn.
"""
from __future__ import annotations

import argparse
import json
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from pathlib import Path

import pack

IMAGE_AT, RAM_AT, RAM_BYTES = 0x6040_0000, 0x4000_0000, 8 << 30


class Monitor:
    def __init__(self, path: Path) -> None:
        self.socket = socket.socket(socket.AF_UNIX)
        for _ in range(100):
            try:
                self.socket.connect(str(path))
                break
            except OSError:
                time.sleep(0.1)
        self.file = self.socket.makefile("rw")
        self.file.readline()
        self.call("qmp_capabilities")

    def call(self, command: str, **arguments: object) -> object:
        self.file.write(json.dumps({"execute": command, "arguments": arguments}) + "\n")
        self.file.flush()
        while True:
            reply = json.loads(self.file.readline() or '{"error": "QEMU has ended"}')
            if "error" in reply:
                raise RuntimeError(reply["error"])
            if "return" in reply:
                return reply["return"]

    def memory(self, at: int, size: int, into: Path) -> bytes:
        self.call("pmemsave", val=at, size=size, filename=str(into))
        return into.read_bytes()


def read_log(zone: bytes) -> bytes:
    """As Linux's persistent_ram_save_old()"""
    signature, start, size = struct.unpack_from("<III", zone)
    if signature != 0x43474244 or size > len(zone) - 12 or start > size:
        return b""
    data = zone[12:12 + size]
    return data[start:] + data[:start]


def save_picture(pixels: bytes, to: Path) -> None:
    """What the panel would show, turned to landscape, as PNG"""
    width, height = 1080, 2340
    red, green, blue = pixels[2::4], pixels[1::4], pixels[0::4]
    rows = bytearray()
    for y in range(width):  # the panel's right edge is the top
        line = bytearray(3 * height)
        for channel, values in enumerate((red, green, blue)):
            line[channel::3] = values[width - 1 - y::width]
        rows += b"\0" + line
    chunk = lambda kind, data: struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    to.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", height, width, 8, 2, 0, 0, 0))
                   + chunk(b"IDAT", zlib.compress(bytes(rows), 1)) + chunk(b"IEND", b""))


def ram_with(disk: Path) -> Path:
    """The machine's RAM as a file with holes, and the RAM disk in its place. QEMU keeps its changes to itself."""
    ram = disk.with_suffix(".ram")
    if not ram.exists() or ram.stat().st_mtime < disk.stat().st_mtime:
        with ram.open("wb") as to, disk.open("rb") as content:
            to.truncate(RAM_BYTES)
            to.seek(pack.RD_PA - RAM_AT)
            shutil.copyfileobj(content, to, 16 << 20)
    return ram


def where(monitor: Monitor) -> None:
    """For a kernel that has stopped to print: the first core's place, five times"""
    for _ in range(5):
        text = str(monitor.call("human-monitor-command", **{"command-line": "info registers"}))
        print(" ".join(re.findall(r"(?:PC|X30|SP)=[0-9a-f]+|PSTATE=\\S+", text)))
        time.sleep(0.2)
    # Of the first core's redistributor: groups, enabled, pending, active
    base = pack.MACHINES["qemu"].gicr[0] + 0x10000
    for name, offset in (("group", 0x80), ("enabled", 0x100), ("pending", 0x200), ("active", 0x300)):
        print(name, str(monitor.call("human-monitor-command", **{"command-line": f"xp /1wx {base + offset:#x}"})).strip())


def explain(monitor: Monitor, log: bytes) -> None:
    """The physical address and the registers of the first panic that names a saved state (struct arm_saved_state64)"""
    found = re.search(rb"state=(0x[0-9a-f]+) esr=(0x[0-9a-f]+) far=(0x[0-9a-f]+)", log)
    if not found:
        return
    state, _, far = (int(n, 16) for n in found.groups())
    ask = lambda command: str(monitor.call("human-monitor-command", **{"command-line": command})).strip()
    print(f"fault address {far:#x}: {ask(f'gva2gpa {far:#x}')}")
    print("x0-x28, fp, lr, sp, pc, far, cpsr+esr:\n" + ask(f"x /40gx {state:#x}"))


def start_storage(path: Path, off: bool) -> socket.socket:
    """What Linux has done to the storage's controller before kexec: it is on, and the link is up. With QEMU's test socket. "off": only its address"""
    link = socket.socket(socket.AF_UNIX)
    for _ in range(100):
        try:
            link.connect(str(path))
            break
        except OSError:
            time.sleep(0.05)
    file = link.makefile("rw")
    config, registers = 0x40_1000_0000 + (5 << 15), pack.MACHINES["qemu"].ufs[0]  # PCI device 5 of QEMU's virt machine
    for at, value in ((config + 0x10, registers), (config + 4, 6), *(() if off else ((registers + 0x34, 1), (registers + 0x90, 0x16)))):
        file.write(f"writel {at:#x} {value:#x}\n")
        file.flush()
        while not (reply := file.readline()).startswith("OK"):
            if not reply:
                raise SystemExit("QEMU does not start its storage")
    return link


def lose_commands(link: socket.socket) -> None:
    """A fault: from now on the controller takes its commands from another list, where each is one that does nothing. So the driver's own never end
    well, as after a reset of the controller, until it gives the controller its list again"""
    fake, nothing = 0x4001_0000, 0x4001_1000
    commands = struct.pack("<8I", 1 << 28 | 1 << 24, 0, 15, 0, nothing, 0, 0x80 << 16 | 0x80, 0) * 32
    text = f"write {nothing:#x} 1024 0x{bytes(1024).hex()}\nwrite {fake:#x} {len(commands)} 0x{commands.hex()}\n"
    registers = pack.MACHINES["qemu"].ufs[0]
    link.sendall((text + f"writel {registers + 0x54:#x} 0\nwritel {registers + 0x50:#x} {fake:#x}\n").encode())


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--image", type=Path, default=pack.HERE.parent / "build/boot/astrocrisp-qemu.img")
    ap.add_argument("--disk", type=Path, default=pack.HERE.parent / "build/boot/restore.disk", help="the RAM disk that pack.py has made with the image")
    ap.add_argument("--timeout", type=int, default=60)
    ap.add_argument("--smp", type=int, default=8, help="only the first core runs (default: 8, as on the Astro)")
    ap.add_argument("--secure", choices=("on", "off"), default="on", help="security of the interrupt controller (default: on, as on the Astro)")
    ap.add_argument("--trace", action="append", default=[], help="a QEMU trace event, for the .errors file")
    ap.add_argument("--quiet", type=int, default=12, help="stop after this many seconds without output")
    ap.add_argument("--stay", type=int, default=0, help="seconds to go on after the script")
    ap.add_argument("--log", type=Path, default=pack.HERE.parent / "build/boot/qemu.log")
    ap.add_argument("--storage", type=Path, help="a file as unit 2 of QEMU's UFS storage, for kext/astro_ufs.cpp (astro_ufs=1)")
    ap.add_argument("--storage-off", action="store_true", help="with --storage: the controller is off, and the driver has to start it (astro_ufs_start=1)")
    ap.add_argument("--storage-fault", metavar="TEXT", help="with --storage: once TEXT is in the log, the storage's controller loses its commands")
    args = ap.parse_args()
    fault = args.storage_fault.encode() if args.storage_fault else None
    args.log.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        pack.run(pack.tool("gcc"), "-nostdlib", "-static", "-march=armv8.2-a", "-Wl,-Ttext=0", "-Wl,--build-id=none", f"-DIMAGE_AT={IMAGE_AT:#x}",
                 pack.HERE / "fake_kexec.S", "-o", work / "kexec.elf")
        pack.run(pack.tool("objcopy"), "-O", "binary", work / "kexec.elf", work / "kexec.bin")
        serial = work / "serial"
        qemu = subprocess.Popen(
            ["qemu-system-aarch64", "-M", f"virt,virtualization=on,secure={args.secure},gic-version=3,its=off,memory-backend=ram", "-cpu", f"cortex-a55,cntfrq={pack.TIMER_HZ}",
             "-smp", str(args.smp), "-m", "8G", "-object", f"memory-backend-file,id=ram,size=8G,mem-path={ram_with(args.disk)},share=off", "-display", "none", "-serial", f"file:{serial}", "-no-reboot",
             "-d", "guest_errors,unimp", "-D", str(args.log.with_suffix(".errors")),
             *(("-device", "ufs,serial=1,addr=5", "-drive", f"if=none,id=unit2,format=raw,file={args.storage}", "-device", "ufs-lu,drive=unit2,lun=2",
                "-qtest", f"unix:{work}/qtest,server=on,wait=off", "-qtest-log", "/dev/null") if args.storage else ()),
             *(word for event in args.trace for word in ("-trace", event)),
             "-qmp", f"unix:{work}/qmp,server=on,wait=off", "-kernel", str(work / "kexec.bin"),
             "-device", f"loader,file={args.image},addr={IMAGE_AT:#x},force-raw=on"])
        log, start, done, fed, last = b"", time.monotonic(), None, 0, (0, time.monotonic())
        try:
            if args.storage:
                link = start_storage(work / "qtest", args.storage_off)
            monitor = Monitor(work / "qmp")
            while time.monotonic() - start < args.timeout:
                time.sleep(0.5)
                if qemu.poll() is not None:
                    break
                try:
                    log = read_log(monitor.memory(pack.LOG_PA, pack.LOG_BYTES, work / "log"))
                    mode, length, reload = struct.unpack("<III", monitor.memory(pack.MACHINES["qemu"].watchdog, 12, work / "wdt"))
                    if reload == 0x1971:
                        fed += 1
                        # So that the next look shows if it was fed again
                        monitor.call("human-monitor-command", **{"command-line": f"xp /1wx {pack.MACHINES['qemu'].watchdog:#x}"})
                except (RuntimeError, OSError):
                    break
                if fault and fault in log:
                    lose_commands(link)
                    fault = None
                if len(log) != last[0]:
                    args.log.write_bytes(log)
                    last = len(log), time.monotonic()
                elif done is None and time.monotonic() - last[1] > args.quiet:
                    print(f"nothing new for {args.quiet} s")
                    where(monitor)
                    break
                if done is None and b"the script is done" in log:
                    done = time.monotonic()
                if done and (time.monotonic() - done >= args.stay or b"time is up" in log):
                    break
                if any(end in log for end in (b"stopped by an exception", b"[LOADER] FAIL", b"panic(cpu")):
                    time.sleep(2)  # for the rest of it
                    log = read_log(monitor.memory(pack.LOG_PA, pack.LOG_BYTES, work / "log"))
                    explain(monitor, log)
                    break
            try:
                save_picture(monitor.memory(pack.FB_PA, pack.FB_BYTES, work / "picture"), args.log.with_suffix(".png"))
                drawn = monitor.memory(pack.PICTURES_PA, pack.FB_BYTES, work / "picture")
                if any(drawn):  # by macOS's display driver
                    save_picture(drawn, args.log.with_suffix(".macos.png"))
            except (RuntimeError, OSError):
                print("no picture")
        finally:
            qemu.terminate()
            qemu.wait(10)
        printed = serial.read_bytes() if serial.exists() else b""
    args.log.write_bytes(log)
    checks = {"the script is done": done is not None, "nothing on the serial port": not printed,
              "the watchdog is on, 31 s": (mode, length) == (0x22000005, 0xF808), "the watchdog was fed": fed > 0}
    for what, good in checks.items():
        print(f"{'ok  ' if good else 'FAIL'} {what}")
    print(f"{time.monotonic() - start:.0f} s, {len(log)} bytes of log in {args.log}")
    return 0 if all(checks.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
