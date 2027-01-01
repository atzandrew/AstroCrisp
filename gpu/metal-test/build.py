#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Builds metal_test, gpu_open and surface_probe for macOS: build.py [OUT], by default build/metal-test. After gpu/macos's setup.sh; compiled in the container with the open headers of macOS,
linked here, and signed as ../../macos/build.py does. macOS's libraries are only named."""
import importlib.util
import shutil
import subprocess
import sys
from pathlib import Path

HERE, ROOT = Path(__file__).resolve().parent, Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("plugin_link", ROOT / "gpu/plugin/link.py")
link = importlib.util.module_from_spec(spec)
spec.loader.exec_module(link)
build = link.build
# The plug-in may not load these; a program may
link.NAMES[:0] = [(build.SYSTEM.format("CoreGraphics"), r"_CG.*"), (build.SYSTEM.format("CoreVideo"), r"_k?CV.*"), (link.SYSTEM, r"_posix_spawn.*|_bootstrap_.*|__NSGetExecutablePath")]

OUT = Path(sys.argv[1] if sys.argv[1:] else ROOT / "build/metal-test").resolve()
PROGRAMS = {"metal_test": ["main.m", "metal_test.m", "order.m", "memory.m", "drawing.m", "features.m", "claims.m"], "gpu_open": ["gpu_open.c"], "surface_probe": ["surface_probe.m"]}


def main() -> None:
    for d in ("o", "zig"):
        (OUT / d).mkdir(parents=True, exist_ok=True)
    out = "/w/" + str(OUT.relative_to(ROOT / "build"))
    script = f". /mac/flags.sh; export ZIG_GLOBAL_CACHE_DIR={out}/zig ZIG_LOCAL_CACHE_DIR={out}/zig; r=0\n"
    for f in sum(PROGRAMS.values(), []):
        script += f"mac-cc -O1 -Wall -Wno-objc-root-class -Werror=objc-method-access -mcpu=cortex_a55 -fblocks -fno-objc-exceptions -fno-objc-arc -c /ac/gpu/metal-test/{f} -o {out}/o/{f}.o || r=1\n"
    subprocess.run(["podman", "run", "--rm", "--init", "--cpus", "2", "--security-opt", "label=disable", "-v", f"{ROOT}/build:/w", "-v", f"{ROOT}:/ac:ro", "-v", f"{ROOT}/gpu/macos:/mac:ro", "-v", "/nix:/nix:ro",
                    "-v", f"{ROOT.parent}/ProjectMalum:/malum:ro", "-v", f"{ROOT}/gpu/shader-check:/src:ro", "-w", "/w", "astrocrisp-gpu", "bash", "-c", script + "exit $r"], check=True)
    for name, files in PROGRAMS.items():
        objects, d = [OUT / "o" / (f + ".o") for f in files], OUT / "o" / name
        d.mkdir(exist_ok=True)
        subprocess.run(["ld64.lld", "-arch", "arm64", "-platform_version", "macos", "15.0", "27.0", "-fixup_chains", "-adhoc_codesign", "-o", OUT / name, *objects, *link.stubs(d, link.undefined(objects))], check=True)
        if name == "metal_test":
            shutil.copy(OUT / name, OUT / "metal_test_arm64")  # the plug-in has two slices: this one gets the other
        build.finish(OUT / name)
        print(f"{OUT / name}: {(OUT / name).stat().st_size} bytes")


main()
