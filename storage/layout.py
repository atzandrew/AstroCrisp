#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Works out the Astro's new partition table: `userdata` gets shorter, and macOS's partitions go between it and the next one.

    layout.py START END OUT [--macos GiB] [--system GiB] [--boot GiB]

START: the unit's first 6 blocks, END: its last 8 (both from the Astro, never into git). Writes into OUT both tables, old and new, and `layout`, which
repartition.sh reads. Only the entry of `userdata` changes, only in its end; three entries are new; nothing else but the checksums."""
import argparse
import hashlib
import struct
import uuid
import zlib
from pathlib import Path

BLOCK, ENTRIES, ENTRY = 4096, 128, 128
APFS, SYSTEM, LINUX = (uuid.UUID(u) for u in ("7C3457EF-0000-11AA-AA11-00306543ECAC", "69646961-6700-11AA-AA11-00306543ECAC", "0FC63DAF-8483-4772-8E79-3D69D8477DE4"))
ALIGN = 256  # blocks: 1 MiB
GIB = 1 << 18


def header(block: bytes, entries: bytes) -> tuple:
    f = struct.unpack_from("<8sIIIIQQQQ16sQIII", block)
    if f[0] != b"EFI PART" or f[2] != 92 or f[3] != zlib.crc32(block[:16] + bytes(4) + block[20:92]) or f[11:13] != (ENTRIES, ENTRY) or f[13] != zlib.crc32(entries):
        raise SystemExit("a partition table is damaged")
    return f


def with_entries(block: bytes, entries: bytes) -> bytes:
    new = bytearray(block)
    struct.pack_into("<I", new, 88, zlib.crc32(entries))
    struct.pack_into("<I", new, 16, 0)
    struct.pack_into("<I", new, 16, zlib.crc32(new[:92]))
    return bytes(new)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("start", type=Path), ap.add_argument("end", type=Path), ap.add_argument("out", type=Path)
    for name, size in (("macos", 48), ("system", 2), ("boot", 1)):
        ap.add_argument(f"--{name}", type=int, default=size)
    args = ap.parse_args()
    start, end = args.start.read_bytes(), args.end.read_bytes()
    if len(start) != 6 * BLOCK or len(end) != 8 * BLOCK:
        raise SystemExit("START has 6 blocks, END has 8")
    entries = start[2 * BLOCK:]
    first, spare = header(start[BLOCK:], entries), header(end[7 * BLOCK:], end[:4 * BLOCK])
    blocks = first[6] + 1
    if (first[5], first[10], spare[5], spare[6], spare[10]) != (1, 2, blocks - 1, 1, blocks - 8) or end[:4 * BLOCK] != entries or first[7:10] != spare[7:10]:
        raise SystemExit("the two tables do not belong together, or are not where they are on the Astro")
    table = [entries[i * ENTRY:(i + 1) * ENTRY] for i in range(ENTRIES)]
    span = lambda e: struct.unpack_from("<QQ", e, 32)
    name = lambda e: e[56:].decode("utf-16le").rstrip("\0")
    used = [i for i in range(ENTRIES) if any(table[i][:16])]
    data, = [i for i in used if name(table[i]) == "userdata"]
    begin, last = span(table[data])
    after = min(span(table[i])[0] for i in used if span(table[i])[0] > last)
    if after != last + 1:
        raise SystemExit("there is room behind userdata already")
    sizes = [("macos", APFS, args.macos * GIB), ("macos-system", SYSTEM, args.system * GIB), ("astroboot", LINUX, args.boot * GIB)]
    at = (after - sum(s for _, _, s in sizes)) // ALIGN * ALIGN
    keep = at - begin
    if keep < 20 * GIB:
        raise SystemExit("too little would be left for Debian")
    table[data] = table[data][:40] + struct.pack("<Q", at - 1) + table[data][48:]
    if used != list(range(len(used))):
        raise SystemExit("the table has holes")
    lines = [f"BLOCKS={blocks}", f"DATA={data + 1}", f"DATA_FIRST={begin}", f"DATA_OLD={last - begin + 1}", f"DATA_NEW={keep}", f"NEW_FIRST={at}"]
    for i, (label, kind, size) in enumerate(sizes, len(used)):
        own = uuid.uuid4()
        table[i] = kind.bytes_le + own.bytes_le + struct.pack("<QQQ", at, at + size - 1, 0) + label.encode("utf-16le").ljust(72, b"\0")
        key = label.replace("-", "_").upper()
        lines += [f"{key}={i + 1}", f"{key}_FIRST={at}", f"{key}_BLOCKS={size}", f"{key}_GUID={own}"]
        at += size
    assert at <= after
    new = b"".join(table)
    args.out.mkdir(parents=True, exist_ok=True)
    files = {"old-start": start, "old-end": end, "new-start": start[:BLOCK] + with_entries(start[BLOCK:2 * BLOCK], new) + new,
             "new-end": new + end[4 * BLOCK:7 * BLOCK] + with_entries(end[7 * BLOCK:], new)}
    for file, content in files.items():
        (args.out / file).write_bytes(content)
        lines.append(f"{file.replace('-', '_').upper()}={hashlib.sha256(content).hexdigest()}")
    header(files["new-start"][BLOCK:], new), header(files["new-end"][7 * BLOCK:], new)
    (args.out / "layout").write_text("\n".join(lines) + "\n")
    print(f"Debian {(last - begin + 1) / GIB:.1f} -> {keep / GIB:.1f} GiB; " + ", ".join(f"{n} {s // GIB} GiB" for n, _, s in sizes))


if __name__ == "__main__":
    main()
