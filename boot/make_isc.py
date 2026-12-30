#!/usr/bin/env python3
"""Makes build/recovery/isc.apfs: the small container that a Mac has for its hardware's settings, with only the
volume that Recovery does not start without, xART. APFS wants 512 MB for each further one, and this is in RAM. Apple's newfs_apfs makes it, in macOS's shell in QEMU, on a RAM disk that can be written
to, and prints it. It does not give out the role xART, so Malum's core/installer/apfs_isc.py sets that one afterwards."""
from __future__ import annotations

import gzip
import re
import subprocess
import sys
from pathlib import Path

import pack

BUILD, BYTES = pack.HERE.parent / "build", 128 << 20
LINES = (f"hdik -nomount ram://{BYTES >> 9}", "newfs_apfs -v xART /dev/disk2", "sync; sleep 2; echo BEGIN",
         "dd if=/dev/disk2 bs=1m | gzip -9 | gzip -9 | od -An -v -tx1; echo END")


def main() -> None:
    isc, image, disk, log = BUILD / "recovery/isc.apfs", BUILD / "boot/isc.img", BUILD / "boot/isc.disk", BUILD / "boot/isc.log"
    command = [sys.executable, pack.HERE / "pack.py", "--machine", "qemu", "--out", image, "--disk", disk]
    subprocess.run(command + [word for line in LINES for word in ("--script", line)], check=True)
    subprocess.run([sys.executable, pack.HERE / "run_qemu.py", "--image", image, "--disk", disk, "--log", log, "--timeout", "75", "--quiet", "20"], check=True)
    text = log.read_text("ascii", "replace").replace("\r", "").rsplit("\nBEGIN\n", 1)[1]
    rows = re.findall(r"^ +((?:[0-9a-f]{2} +){1,16})$", re.sub(r"$", " ", text, flags=re.M), re.M)
    content = gzip.decompress(gzip.decompress(bytes.fromhex("".join(rows))))
    if len(content) != BYTES:
        raise SystemExit(f"make_isc.py: {len(content)} bytes came out")
    isc.write_bytes(content)
    subprocess.run([sys.executable, pack.MALUM / "core/installer/apfs_isc.py", isc], check=True)
    for path in (image, disk, disk.with_suffix(".ram")):
        path.unlink()


if __name__ == "__main__":
    main()
