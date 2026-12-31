#!/usr/bin/env python3
"""Builds the small macOS programs of this folder on Linux: build/macos/NAME, and NAME.cdhash for boot/pack.py's trust cache.
Needs clang and lld. The linker makes arm64 programs, but the libraries on Apple's RAM disk are only for arm64e. So this
turns the result into arm64e and signs it again (ad hoc). The idea is from Malum's packaging/slice.hpp."""
from __future__ import annotations

import hashlib
import struct
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
OUT = HERE.parent / "build/macos"
SYSTEM = "/System/Library/Frameworks/{0}.framework/Versions/A/{0}"
LIBRARIES = {
    "/usr/lib/libSystem.B.dylib": "_printf _atoi _clock_gettime_nsec_np _sleep _mach_task_self_ _memset _memcpy _open _pread _valloc _pthread_create _pthread_join dyld_stub_binder",
    SYSTEM.format("CoreFoundation"): "_CFDictionaryCreateMutable _CFNumberCreate _CFDictionarySetValue _kCFTypeDictionaryKeyCallBacks _kCFTypeDictionaryValueCallBacks",
    SYSTEM.format("IOKit"): "_IOServiceMatching _IOServiceGetMatchingService",
    SYSTEM.format("IOSurface"): "_IOSurfaceCreate _IOSurfaceLock _IOSurfaceUnlock _IOSurfaceGetBaseAddress _IOSurfaceGetBytesPerRow _kIOSurfaceWidth _kIOSurfaceHeight _kIOSurfaceBytesPerElement _kIOSurfacePixelFormat",
    SYSTEM.replace("Frameworks", "PrivateFrameworks").format("IOMobileFramebuffer"): "_IOMobileFramebufferGetMainDisplay _IOMobileFramebufferOpen _IOMobileFramebufferGetDisplaySize _IOMobileFramebufferSwapBegin _IOMobileFramebufferSwapEnd _IOMobileFramebufferSwapSetLayer",
}
ARM64E = 0x80000002  # with version 0 of the pointer authentication ABI
SEGMENT, SIGNATURE, FIXUPS = 0x19, 0x1D, 0x80000034


def commands(data: bytes):
    at = 32
    for _ in range(struct.unpack_from("<I", data, 16)[0]):
        kind, size = struct.unpack_from("<II", data, at)
        yield kind, at
        at += size


def to_arm64e(data: bytearray) -> None:
    """Pointers that dyld fills in: the same information in the format for arm64e, without authentication"""
    segments = [struct.unpack_from("<4Q", data, at + 24) for kind, at in commands(data) if kind == SEGMENT]
    base = min(address for address, _, _, size in segments if size)
    fixups = next(struct.unpack_from("<I", data, at + 8)[0] for kind, at in commands(data) if kind == FIXUPS)
    image = fixups + struct.unpack_from("<I", data, fixups + 4)[0]
    for i in range(struct.unpack_from("<I", data, image)[0]):
        offset = struct.unpack_from("<I", data, image + 4 + 4 * i)[0]
        if not offset:
            continue
        at = image + offset
        _, page_size, form, _, _, pages = struct.unpack_from("<IHHQIH", data, at)
        if form not in (2, 6):
            raise SystemExit(f"pointer format {form}")
        struct.pack_into("<H", data, at + 6, 12)  # DYLD_CHAINED_PTR_ARM64E_USERLAND24
        for page in range(pages):
            start = struct.unpack_from("<H", data, at + 22 + 2 * page)[0]
            if start == 0xFFFF:
                continue
            where = segments[i][2] + page * page_size + start
            while True:
                word = struct.unpack_from("<Q", data, where)[0]
                step = word >> 51 & 0xFFF
                if step % 2 or where % 8:
                    raise SystemExit("a pointer that is not at a multiple of 8")
                if word >> 63:  # from a library: number, addend
                    new = 1 << 62 | (word & 0xFFFFFF) | (word >> 24 & 0xFF) << 32
                else:
                    target = (word & 0xFFFFFFFFF) - (base if form == 2 else 0)
                    new = target | (word >> 36 & 0xFF) << 43
                struct.pack_into("<Q", data, where, new | step // 2 << 51)
                if not step:
                    break
                where += 4 * step
    struct.pack_into("<I", data, 8, ARM64E)


def sign(data: bytearray) -> bytes:
    """New hashes in the linker's signature. Returns what the trust cache lists"""
    blob = next(struct.unpack_from("<I", data, at + 8)[0] for kind, at in commands(data) if kind == SIGNATURE)
    directory = blob + struct.unpack_from(">I", data, blob + 16)[0]
    magic, length, _, _, hashes, _, _, pages, limit = struct.unpack_from(">9I", data, directory)
    size, kind, _, shift = struct.unpack_from("4B", data, directory + 36)
    if (magic, size, kind) != (0xFADE0C02, 32, 2):
        raise SystemExit("not the signature that lld makes")
    for page in range(pages):
        first = page << shift
        data[directory + hashes + 32 * page:directory + hashes + 32 * (page + 1)] = hashlib.sha256(data[first:min(first + (1 << shift), limit)]).digest()
    return hashlib.sha256(data[directory:directory + length]).digest()[:20]


def finish(program: Path) -> None:
    data = bytearray(program.read_bytes())
    to_arm64e(data)
    cdhash = sign(data)
    program.write_bytes(data)
    program.with_name(program.name + ".cdhash").write_text(cdhash.hex() + "\n")
    print(f"{program}: {len(data)} bytes, {cdhash.hex()}")


def main() -> None:
    OUT.mkdir(parents=True, exist_ok=True)
    stubs = []
    for path, symbols in LIBRARIES.items():
        stub = OUT / (Path(path).name + ".tbd")
        stub.write_text(f"--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\ninstall-name: '{path}'\nexports:\n"
                        f"  - targets: [ arm64-macos ]\n    symbols: [ {', '.join(symbols.split())} ]\n...\n")
        stubs.append(stub)
    for source in sorted(HERE.glob("*.c")):
        program, objects = OUT / source.stem, OUT / f"{source.stem}.o"
        subprocess.run(["clang", "--target=arm64-apple-macos27", "-O2", "-Wall", "-Wextra", "-Werror", "-ffreestanding",
                        "-fno-stack-protector", "-mcpu=cortex-a76", "-c", source, "-o", objects], check=True)
        subprocess.run(["ld64.lld", "-arch", "arm64", "-platform_version", "macos", "27.0", "27.0", "-fixup_chains", "-adhoc_codesign",
                        "-o", program, objects, *stubs], check=True)
        finish(program)


if __name__ == "__main__":
    main()
