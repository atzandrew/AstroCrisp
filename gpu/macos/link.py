#!/usr/bin/env python3
"""Links build/macos/gpu from what build.sh has compiled, LLVM and Mesa, and signs it as macos/build.py does. The libraries of
macOS that it uses are only named here: the C library's names come with zig, the few others are listed."""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "macos"))
import build  # noqa: E402

MAC, OUT = ROOT / "build/mac", ROOT / "build/mac/gpu"
MORE = {
    "/usr/lib/libz.1.dylib": "_adler32 _compress _compress2 _compressBound _crc32 _deflate _deflateEnd _deflateInit_ _deflateInit2_ _deflateReset _gzclose _gzflush _gzopen _gzwrite _inflate _inflateEnd _inflateInit_ _inflateInit2_ _inflateReset _uncompress",
    build.SYSTEM.format("CoreFoundation"): build.LIBRARIES[build.SYSTEM.format("CoreFoundation")],
    build.SYSTEM.format("IOKit"): "_IOServiceMatching _IOServiceGetMatchingService _IOServiceOpen _IOServiceClose _IOObjectRelease _IOConnectCallMethod "
                                  "_IOConnectCallScalarMethod _IOConnectCallStructMethod _IOConnectMapMemory64 _IOConnectUnmapMemory64",
    build.SYSTEM.format("IOSurface"): build.LIBRARIES[build.SYSTEM.format("IOSurface")] + " _IOSurfaceGetID _kIOSurfaceBytesPerRow",
    build.SYSTEM.replace("Frameworks", "PrivateFrameworks").format("IOMobileFramebuffer"): "_IOMobileFramebufferGetMainDisplay _IOMobileFramebufferGetDisplaySize "
        "_IOMobileFramebufferSwapBegin _IOMobileFramebufferSwapEnd _IOMobileFramebufferSwapSetLayer",
}


def system_names() -> set[str]:
    """Every name in zig's list; lld does not read the file itself. A wrong one would show when the program starts."""
    zig = (MAC / "zig").resolve()
    names = set(re.findall(r"(?<![\w$'./-])_[A-Za-z_0-9]+(?![\w$'])", (zig / "lib/zig/libc/darwin/libSystem.tbd").read_text()))
    names |= {f"_{name}$DARWIN_EXTSN" for name in ("realpath", "syslog")}
    return names | {"dyld_stub_binder"}


def libraries() -> list[Path]:
    # zig builds the C++ library and what the compiler calls when it links something, and keeps them
    runtime = [max((MAC / "zc").rglob(name), key=lambda p: p.stat().st_mtime) for name in ("libc++.a", "libc++abi.a", "libcompiler_rt.a")]
    return [MAC / "mesa-build" / name for name in (MAC / "mesa.libs").read_text().split()] + sorted((MAC / "llvm-build/lib").glob("libLLVM*.a")) + runtime


def main() -> None:
    stubs = []
    for path, symbols in {"/usr/lib/libSystem.B.dylib": " ".join(sorted(system_names())), **MORE}.items():
        stubs.append(OUT / (Path(path).name + ".tbd"))
        stubs[-1].write_text(f"--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\ninstall-name: '{path}'\nexports:\n"
                             f"  - targets: [ arm64-macos ]\n    symbols: [ {', '.join(symbols.split())} ]\n...\n")
    program = build.OUT / "gpu"
    build.OUT.mkdir(parents=True, exist_ok=True)
    subprocess.run(["ld64.lld", "--error-limit=0", "-arch", "arm64", "-platform_version", "macos", "15.0", "27.0", "-fixup_chains", "-adhoc_codesign", "-dead_strip", "-S", "-x",
                    "-stack_size", "0x1000000", "-o", program, *[ROOT / "build" / Path(o).relative_to("/w") for o in (OUT / "objects").read_text().split()],
                    *libraries(), *stubs], check=True)
    build.finish(program)


if __name__ == "__main__":
    main()
