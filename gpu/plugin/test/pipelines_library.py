#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""pipelines_library.py TO.metallib [/TYPE:]NAME=FILE.bc...: a shader library of our own functions, as Metal loads it, without Apple's compiler. TYPE: vertex, fragment, kernel, visible.
It has no reflection. Only for tests."""
import hashlib
import struct
import sys
import uuid
from pathlib import Path

TYPES = {"vertex": 0, "fragment": 1, "kernel": 2, "visible": 4}


def tag(name: str, value: bytes) -> bytes:
    return name.encode() + struct.pack("<H", len(value)) + value


def library(functions: list[tuple[str, str, bytes]]) -> bytes:
    """functions: (type, name, bitcode)"""
    table, code, empty = struct.pack("<I", len(functions)), b"", struct.pack("<I", 8) + b"ENDT"
    for i, (kind, name, text) in enumerate(functions):
        entry = (tag("NAME", name.encode() + b"\0") + tag("TYPE", bytes([TYPES[kind]])) + tag("HASH", hashlib.sha256(text).digest()) + tag("MDSZ", struct.pack("<Q", len(text)))
                 + tag("OFFT", struct.pack("<3Q", 8 * i, 8 * i, len(code))) + tag("VERS", struct.pack("<4H", 2, 8, 4, 0)) + b"ENDT")
        table, code = table + struct.pack("<I", len(entry) + 4) + entry, code + text
    more = tag("UUID", uuid.uuid5(uuid.NAMESPACE_OID, hashlib.sha256(code).hexdigest()).bytes) + b"ENDT"
    public = 0x58 + len(table) + len(more)
    private = public + len(functions) * len(empty)
    start = private + len(functions) * len(empty)
    head = b"MTLB" + bytes.fromhex("0180020009000081 1b000000") + struct.pack("<9Q", start + len(code), 0x58, len(table) - 4, public, private - public, private, start - private, start, len(code))
    return head + table + more + empty * (2 * len(functions)) + code


if __name__ == "__main__":
    made = []
    for a in sys.argv[2:]:
        what, file = a.split("=", 1)
        made.append((*what.split(":", 1), Path(file).read_bytes()))
    Path(sys.argv[1]).write_bytes(library(made))
