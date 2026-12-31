#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""On the Astro's Debian, as root: loads the boot menu for kexec, so that it can be tried without flashing. `systemctl kexec` starts it, and any
reset goes back to what is in boot_a.   Usage: try.py KERNEL RAMDISK [more for the kernel's command line] (build/bootmenu/kernel and ramdisk.gz)

The panel may stay dark: the menu draws in the way the boot loader leaves the display, and Debian has changed that. Keys work, and the rescue
shell answers over USB."""
import ctypes
import gzip
import os
import sys
import tempfile

KEXEC_FILE_LOAD = 294  # arm64


def main() -> None:
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    with open(sys.argv[1], "rb") as file:
        kernel = file.read()
    if kernel[:2] == b"\x1f\x8b":
        kernel = gzip.decompress(kernel)
    if kernel[0x38:0x3C] != b"ARM\x64":
        raise SystemExit("not a kernel for arm64")
    line = open("/proc/cmdline").read().strip().encode() + "".join(" " + a for a in sys.argv[3:]).encode() + b"\0"
    libc = ctypes.CDLL(None, use_errno=True)
    with tempfile.NamedTemporaryFile(delete=False) as plain:
        plain.write(kernel)
    with open(plain.name, "rb") as image, open(sys.argv[2], "rb") as ramdisk:  # the kernel takes no file that is still open for writing
        os.unlink(plain.name)
        if libc.syscall(ctypes.c_long(KEXEC_FILE_LOAD), ctypes.c_long(image.fileno()), ctypes.c_long(ramdisk.fileno()), ctypes.c_ulong(len(line)), line, ctypes.c_ulong(0)):
            raise SystemExit(f"kexec_file_load: {os.strerror(ctypes.get_errno())}")
    print("kexec_loaded:", open("/sys/kernel/kexec_loaded").read().strip())


if __name__ == "__main__":
    main()
