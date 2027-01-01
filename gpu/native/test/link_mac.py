#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Links what build_mac.sh has compiled, as gpu/macos/link.py does with the program gpu: build/native/mac/run/NAME and NAME.cdhash.
OUT and MAC in the environment: other folders than build/native/mac and build/mac."""
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "gpu/macos"))
import link  # noqa: E402

OUT = Path(os.environ.get("OUT", ROOT / "build/native/mac")).resolve()
link.MAC = Path(os.environ.get("MAC", link.MAC)).absolute()
FOUNDATION, SURFACE = (link.build.SYSTEM.format(name) for name in ("CoreFoundation", "IOSurface"))
NAMES = {**link.MORE, FOUNDATION: link.MORE[FOUNDATION] + " _kCFBooleanTrue", SURFACE: link.MORE[SURFACE] + " _IOSurfaceLookup _kIOSurfaceIsGlobal"}
ALONE = {"kernel_test"}  # without Mesa


def main() -> None:
    run = OUT / "run"
    run.mkdir(parents=True, exist_ok=True)
    stubs = []
    for path, symbols in {"/usr/lib/libSystem.B.dylib": " ".join(sorted(link.system_names())), **NAMES}.items():
        stubs.append(OUT / (Path(path).name + ".tbd"))
        stubs[-1].write_text(f"--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\ninstall-name: '{path}'\nexports:\n"
                             f"  - targets: [ arm64-macos ]\n    symbols: [ {', '.join(symbols.split())} ]\n...\n")
    programs = ALONE | {p.stem for p in (OUT / "o").glob("native_*.o")}
    shared = sorted(p for p in (OUT / "o").glob("*.o") if p.stem not in programs)
    for name in sorted(programs):
        parts = [] if name in ALONE else [*shared, *link.libraries()]
        subprocess.run(["ld64.lld", "--error-limit=0", "-arch", "arm64", "-platform_version", "macos", "15.0", "27.0", "-fixup_chains", "-adhoc_codesign", "-dead_strip",
                        "-dead_strip_dylibs", "-S", "-x", "-o", run / name, OUT / "o" / f"{name}.o", *parts, *stubs], check=True)
        link.build.finish(run / name)


if __name__ == "__main__":
    main()
