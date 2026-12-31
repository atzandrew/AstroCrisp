#!/usr/bin/env python3
"""On the Astro, as root: loads an image and its RAM disk for kexec, or takes them out again. It does not start anything:
`systemctl kexec` does, or --go where there is no systemd (../bootmenu).

The kernel's own system call, as Debian there has no kexec-tools. Both files go straight to their places. Refuses an image
that would be in the way of something, or whose memory for macOS is not free on this start of Linux.   Usage: kexec_load.py IMAGE [DISK] | kexec_load.py --unload | kexec_load.py --go"""
import ctypes
import mmap
import os
import re
import struct
import subprocess
import sys

KEXEC_LOAD, ARM64 = 104, 183 << 16
IMAGE_AT, DISK_AT, PAGE = 0x60400000, 0x146400000, mmap.PAGESIZE  # DISK_AT: RD_PA of pack.py
libc = ctypes.CDLL(None, use_errno=True)
libc.mmap.restype = ctypes.c_void_p
libc.mmap.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_long]


class Segment(ctypes.Structure):
    _fields_ = [("data", ctypes.c_void_p), ("data_bytes", ctypes.c_size_t), ("to", ctypes.c_ulong), ("bytes", ctypes.c_size_t)]


def load(entry: int, segments: list) -> None:
    if libc.syscall(ctypes.c_long(KEXEC_LOAD), ctypes.c_ulong(entry), ctypes.c_ulong(len(segments)), (Segment * len(segments))(*segments), ctypes.c_ulong(ARM64)):
        raise SystemExit(f"kexec_load: {os.strerror(ctypes.get_errno())}")


def loaded() -> str:
    return open("/sys/kernel/kexec_loaded").read().strip()


def segment(path: str, to: int) -> Segment:
    size = os.path.getsize(path)
    with open(path, "rb") as file:
        at = libc.mmap(None, size, mmap.PROT_READ, mmap.MAP_PRIVATE, file.fileno(), 0)
    if at == ctypes.c_void_p(-1).value:
        raise SystemExit(f"cannot map {path}")
    return Segment(at, size, to, -(-size // PAGE) * PAGE)


def pieces_of(head: bytes) -> list:
    """What the image gives to macOS (`pieces` in loader.c), as (from, to). Empty for an image from before they were in it."""
    at = head.find(b"MACPIECE")
    if at < 0:
        return []
    count = struct.unpack_from("<Q", head, at + 8)[0]
    if not 0 < count <= 16:
        raise SystemExit("the image's list of memory pieces is damaged")
    return [struct.unpack_from("<QQ", head, at + 16 + 16 * i) for i in range(count)]


def without(area: tuple, others: list) -> list:
    """What is left of the area (from, to) without the others."""
    left = [area]
    for a, b in others:
        left = [(x, y) for f, t in left for x, y in ((f, min(t, a)), (max(f, b), t)) if x < y]
    return left


def device_tree(memblock: str, size: int, named: list) -> list:
    """Linux's own device tree, which ends with Linux. A Linux that was itself started by kexec has it at the top of the memory and not where
    the boot loader puts it, and no list has it by name. But it is the only area as long as the tree to the byte: the firmware's are whole pages."""
    if size <= 0 or size % 4096 == 0:
        return []
    found = [(int(a, 16), int(b, 16) + 1) for a, b in re.findall(r"^ *\d+: 0x([0-9a-f]+)\.\.0x([0-9a-f]+) +\d+ NONE$", memblock, re.M)]
    found = [(a, b) for a, b in found if b - a == size and a % 4096 == 0 and not any(a < y and x < b for x, y, _ in named)]
    return [(a, (b + 4095) & -4096) for a, b in found] if len(found) == 1 else []


def kernel(iomem: str) -> list:
    """Linux itself, from its code to its data. What was between them ran only at the start: /proc/iomem has it as reserved"""
    code, data = (re.search(rf"^ *([0-9a-f]+)-([0-9a-f]+) : Kernel {part}$", iomem, re.M) for part in ("code", "data"))
    return [(int(code[1], 16), int(data[2], 16) + 1)] if code and data and int(code[2], 16) < int(data[1], 16) < int(code[1], 16) + (128 << 20) else []


def ram_disk() -> list:
    """Linux's RAM disk, where Linux was told that it is. Its memory is free again since the start, but /proc/iomem still has it as reserved"""
    try:
        a, b = (int.from_bytes(open(f"/proc/device-tree/chosen/linux,initrd-{end}", "rb").read(), "big") for end in ("start", "end"))
    except OSError:
        return []
    return [(a & -4096, (b + 4095) & -4096)] if a < b else []


def check_pieces(pieces: list, iomem: str, memblock: str, log: str, tree_size: int = 0, disk: list = []) -> None:
    """Refuses unless all of the pieces is Linux's ordinary memory, with nothing in it that is kept for the firmware or another
    processor. Linux chooses some of those places anew at each start, so they can move into a piece.

    iomem: /proc/iomem. Areas without a mapping are no System RAM there. Those with one are "reserved" inside of it, but so is
    what Linux took for itself, which ends with Linux. memblock tells them apart: RSV_KERN is what Linux allocated.
    That is also on mapped areas that Linux places for the device tree, and only the kernel's log has those by name."""
    ram, reserved = [], []
    for a, b, name in re.findall(r"^ *([0-9a-f]+)-([0-9a-f]+) : (.*)$", iomem, re.M):
        if name in ("System RAM", "reserved"):
            (ram if name == "System RAM" else reserved).append((int(a, 16), int(b, 16) + 1))
    if not any(b > 1 for _, b in ram):
        raise SystemExit("/proc/iomem shows no addresses: this has to run as root")
    own = [(int(a, 16) & -PAGE, (int(b, 16) + PAGE) & -PAGE)
           for a, b in re.findall(r"^ *\d+: 0x([0-9a-f]+)\.\.0x([0-9a-f]+) .*\bRSV_KERN\b", memblock, re.M)]
    if not own:
        raise SystemExit("no list of Linux's own memory in /sys/kernel/debug/memblock/reserved: is debugfs mounted?")
    named = [(int(a, 16), int(b, 16) + 1, name) for a, b, name in
             re.findall(r"OF: reserved mem: 0x([0-9a-f]+)\.\.0x([0-9a-f]+) \(.*\) (?:no)?map \S+ (\S+)", log)]
    own += device_tree(memblock, tree_size, named) + disk + kernel(iomem)
    wrong = []
    for piece in pieces:
        bad = [(a, b, "is not System RAM") for a, b in without(piece, ram)]
        for a, b in reserved:
            a, b = max(a, piece[0]), min(b, piece[1])
            if a < b:
                bad += [(x, y, "is reserved, and not by Linux for itself") for x, y in without((a, b), own)]
        bad += [(max(a, piece[0]), min(b, piece[1]), f"belongs to {name}") for a, b, name in named if a < piece[1] and piece[0] < b]
        wrong += [f"  {a:#x}-{b - 1:#x} {why}" for a, b, why in sorted(bad)]
    if wrong:
        raise SystemExit("not started: in the memory that the image gives to macOS\n" + "\n".join(wrong))
    print(f"macOS's {len(pieces)} pieces of memory are free; {len(named)} areas known by name")


def read(path: str) -> str:
    try:
        with open(path) as file:
            return file.read()
    except OSError as error:
        raise SystemExit(f"cannot check macOS's memory: {error}")


def main() -> None:
    if len(sys.argv) not in (2, 3):
        raise SystemExit(__doc__)
    if sys.argv[1] == "--unload":
        load(0, [])
        print("kexec_loaded:", loaded())
        return
    if sys.argv[1] == "--go":
        if loaded() != "1":
            raise SystemExit("nothing is loaded")
        libc.reboot(0x45584543)  # LINUX_REBOOT_CMD_KEXEC
        raise SystemExit(f"kexec: {os.strerror(ctypes.get_errno())}")
    with open(sys.argv[1], "rb") as image:
        head = image.read(0x20000)
    size = struct.unpack_from("<Q", head, 0x10)[0]
    if head[0x38:0x3C] != b"ARM\x64" or size != os.path.getsize(sys.argv[1]):
        raise SystemExit("not a whole boot image")
    at = head.index(struct.pack("<I", 0x31525453))  # struct plan of loader.c
    _, count, _, _, macos_from, macos_to = struct.unpack_from("<IIQQQQ", head, at)
    segments = [segment(sys.argv[1], IMAGE_AT)] + [segment(path, DISK_AT) for path in sys.argv[2:]]
    places = [struct.unpack_from("<QQQ", head, at + 40 + 24 * i)[1:] for i in range(count)]
    for there in segments[1:]:
        if there.to < macos_from or there.to + there.bytes > macos_to:
            raise SystemExit("the RAM disk does not fit into macOS's memory")
        if any(to < there.to + there.bytes and there.to < to + n for to, n in places):
            raise SystemExit("the RAM disk would be over a part of the image")
    taken = places + [(macos_from, macos_to - macos_from), (0x4D010000, 0xE0000), (0x78200000, 0x100000)]
    for to, n in taken:
        if to < IMAGE_AT + segments[0].bytes and IMAGE_AT < to + n:
            raise SystemExit(f"the image at {IMAGE_AT:#x} would be where {to:#x} is needed")
    pieces = pieces_of(head)
    if pieces:
        log = subprocess.run(["journalctl", "-k", "-b", "-o", "cat", "--no-pager"], capture_output=True, text=True, errors="replace").stdout
        if "OF: reserved mem:" not in log:  # no journal, in the boot menu
            log = subprocess.run(["dmesg"], capture_output=True, text=True, errors="replace").stdout
            if "Linux version" not in log:
                raise SystemExit("the kernel's log does not go back to its start, so the firmware's areas are not known")
        check_pieces(pieces, read("/proc/iomem"), read("/sys/kernel/debug/memblock/reserved"), log, os.path.getsize("/sys/firmware/fdt"), ram_disk())
    else:
        print("an older image without a list of its memory: not compared with Linux's map")
    load(IMAGE_AT, segments)
    print("loaded: " + ", ".join(f"{s.bytes >> 20} MiB at {s.to:#x}" for s in segments) + "\nkexec_loaded:", loaded())


if __name__ == "__main__":
    main()
