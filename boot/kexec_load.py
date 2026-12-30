#!/usr/bin/env python3
"""On the Astro, as root: loads an image for kexec, or takes it out again. It does not start it: `systemctl kexec` does.

The kernel's own system call, as Debian there has no kexec-tools. Prints where Linux will put the image, and refuses a
place that the image itself needs.   Usage: kexec_load.py IMAGE | kexec_load.py --unload"""
import ctypes
import os
import re
import struct
import subprocess
import sys

KEXEC_FILE_LOAD, UNLOAD, NO_INITRAMFS, DEBUG = 294, 1, 4, 8  # arm64
libc = ctypes.CDLL(None, use_errno=True)


def call(fd: int, flags: int) -> None:
    line = b"\0"
    if libc.syscall(ctypes.c_long(KEXEC_FILE_LOAD), ctypes.c_long(fd), ctypes.c_long(-1), ctypes.c_long(len(line)), line, ctypes.c_long(flags)):
        error = ctypes.get_errno()
        raise SystemExit(f"kexec_file_load: {os.strerror(error)}")


def loaded() -> str:
    return open("/sys/kernel/kexec_loaded").read().strip()


if len(sys.argv) != 2:
    raise SystemExit(__doc__)
if sys.argv[1] == "--unload":
    call(-1, UNLOAD)
    print("kexec_loaded:", loaded())
    raise SystemExit
image = open(sys.argv[1], "rb")
head = image.read(0x20000)
size = struct.unpack_from("<Q", head, 0x10)[0]
if head[0x38:0x3C] != b"ARM\x64" or size != os.path.getsize(sys.argv[1]):
    raise SystemExit("not a whole boot image")
at = head.index(struct.pack("<I", 0x31525453))  # struct plan of loader.c
_, count, _, _, clean_from, clean_to = struct.unpack_from("<IIQQQQ", head, at)
taken = [struct.unpack_from("<QQQ", head, at + 40 + 24 * i)[1:] for i in range(count)]
taken += [(clean_from, clean_to - clean_from), (0x4D010000, 0xE0000), (0x78200000, 0x100000)]
before = len(subprocess.run(["dmesg"], capture_output=True, text=True).stdout)
call(image.fileno(), NO_INITRAMFS | DEBUG)
log = subprocess.run(["dmesg"], capture_output=True, text=True).stdout[before:]
print(log.strip())
place = re.search(r"Loaded kernel at (0x[0-9a-f]+)", log)
if not place:
    call(-1, UNLOAD)
    raise SystemExit("Linux did not say where the image goes: unloaded")
place = int(place[1], 16)
for to, size_there in taken:
    if place < to + size_there and to < place + size:
        call(-1, UNLOAD)
        raise SystemExit(f"the image at {place:#x} would be where {to:#x} is needed: unloaded")
print(f"image at {place:#x} to {place + size:#x}: clear of everything it needs\nkexec_loaded:", loaded())
