#!/usr/bin/env python3
"""On the Astro, as root: loads an image and its RAM disk for kexec, or takes them out again. It does not start anything:
`systemctl kexec` does.

The kernel's own system call, as Debian there has no kexec-tools. Both files go straight to their places. Refuses an image
that would be in the way of something.   Usage: kexec_load.py IMAGE [DISK] | kexec_load.py --unload"""
import ctypes
import mmap
import os
import struct
import sys

KEXEC_LOAD, ARM64 = 104, 183 << 16
IMAGE_AT, DISK_AT, PAGE = 0xC0000000, 0x146400000, mmap.PAGESIZE  # DISK_AT: RD_PA of pack.py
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


if len(sys.argv) not in (2, 3):
    raise SystemExit(__doc__)
if sys.argv[1] == "--unload":
    load(0, [])
    print("kexec_loaded:", loaded())
    raise SystemExit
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
load(IMAGE_AT, segments)
print("loaded: " + ", ".join(f"{s.bytes >> 20} MiB at {s.to:#x}" for s in segments) + "\nkexec_loaded:", loaded())
