# SPDX-License-Identifier: MIT
"""What is on the disk of the installed macOS, read straight from its APFS, also while macOS runs from it: of the network disk, so the image
and what Malum's pi5_netdisk_server.py has written beside it. Nothing here writes."""
from __future__ import annotations

import hashlib
import os
import struct
import zlib
from pathlib import Path

import gpt  # both are Malum's, from core/installer
from apfs_read import BLOCK, FILE_EXTENT, ID_MASK, INODE, LENGTH_MASK, ApfsError, Container

SECTOR = 512
TRIES = 3  # a running macOS can use a block again between two reads


class Disk:
    """As OverlayDisk in pi5_netdisk_server.py: one bit in .map for each sector that is in .ovl, newer ones in the log .new"""

    def __init__(self, image: Path, overlay: Path | None) -> None:
        self.base = open(image, "rb", buffering=0)
        self.written = self.map = None
        self.new: set[int] = set()
        if overlay and (stem := overlay / image.name).with_name(image.name + ".ovl").exists():
            log = stem.with_name(image.name + ".new").read_bytes()  # before .map: the server fills that first, then empties the log
            self.written, self.map = (open(stem.with_name(image.name + end), "rb", buffering=0) for end in (".ovl", ".map"))
            tag = zlib.crc32(Path("/proc/sys/kernel/random/boot_id").read_text().strip().encode())
            for at in range(0, len(log) - 15, 16):
                first, count, check = struct.unpack_from("<QII", log, at)
                if check != zlib.crc32(log[at:at + 12], tag):
                    break
                self.new.update(range(first // 8, (first + count + 7) // 8))

    def read(self, offset: int, size: int) -> bytes:
        """Whole blocks of 4096 bytes, which macOS writes as such: a byte of .map each"""
        if not self.map:
            return os.pread(self.base.fileno(), size, offset)
        first = offset // BLOCK
        bits = os.pread(self.map.fileno(), size // BLOCK, first)
        parts = []
        for i, have in enumerate(bits):
            if have not in (0, 0xFF) and first + i not in self.new:
                raise ApfsError(f"block {first + i} of the disk is written in part")
            parts.append(os.pread((self.written if have or first + i in self.new else self.base).fileno(), BLOCK, offset + i * BLOCK))
        return b"".join(parts)


class Installed(Container):
    def read(self, number: int, count: int = 1) -> bytes:
        data = self.file.read(self.offset + number * BLOCK, count * BLOCK)
        if len(data) != count * BLOCK:
            raise ApfsError(f"short read at block {number}")
        return data


def read_file(volume, path: str) -> bytes:
    inode = next(value for key, value in volume.records_of(volume.lookup(path)) if key[7] >> 4 == INODE)
    stream = struct.unpack_from("<Q", inode, 8)[0]
    data = bytearray()
    for key, value in volume.records_of(stream):
        if key[7] >> 4 == FILE_EXTENT and struct.unpack_from("<Q", key)[0] & ID_MASK == stream:
            (at,), (length, block) = struct.unpack_from("<Q", key, 8), struct.unpack_from("<QQ", value)
            if at != len(data) or not block:
                raise ApfsError(f"{path} has a hole")
            data += volume.container.read(block, (length & LENGTH_MASK) // BLOCK)
    return bytes(data)


def code_hash(program: bytes) -> str:
    """The hash of a signed arm64 program's code directory, by which the kernel's trust cache knows it"""
    magic, commands = struct.unpack_from("<I", program)[0], struct.unpack_from("<I", program, 16)[0]
    at = 32
    for _ in range(commands if magic == 0xFEEDFACF else 0):
        command, size, where = struct.unpack_from("<3I", program, at)
        if command == 0x1D:  # LC_CODE_SIGNATURE
            best = None
            for i in range(struct.unpack_from(">I", program, where + 8)[0]):
                begin = where + struct.unpack_from(">I", program, where + 16 + 8 * i)[0]
                kind, length = struct.unpack_from(">2I", program, begin)
                if kind == 0xFADE0C02 and (best is None or program[begin + 37] > best[0]):  # a code directory; the strongest hash counts
                    best = program[begin + 37], program[begin:begin + length]
            if best and best[0] in (1, 2):
                return (hashlib.sha1 if best[0] == 1 else hashlib.sha256)(best[1]).hexdigest()[:40]
        at += size
    raise ApfsError("not a signed program for arm64")


def program_hash(image: Path, overlay: Path | None, path: str) -> str:
    for left in reversed(range(TRIES)):
        try:
            with image.open("rb") as plain:
                start = next(p["first_lba"] for p in gpt.partitions(plain) if p["type"].upper().startswith("7C3457EF-"))
            return code_hash(read_file(Installed(Disk(image, overlay), start * SECTOR).volumes[0], path))
        except (ApfsError, struct.error):
            if not left:
                raise
    raise AssertionError
