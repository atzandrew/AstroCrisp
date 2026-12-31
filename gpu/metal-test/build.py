#!/usr/bin/env python3
"""Compiles and signs build/metal-test/metal_test, as ../../macos/build.py does. macOS's libraries are only named here."""
import subprocess
import sys
from pathlib import Path

HERE, ROOT = Path(__file__).resolve().parent, Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "macos"))
import build  # noqa: E402

OUT = ROOT / "build/metal-test"
OUT.mkdir(parents=True, exist_ok=True)
subprocess.run(["clang", "--target=arm64-apple-macos15", "-O1", "-Wall", "-Wno-objc-root-class", "-Werror=objc-method-access", "-nostdinc", "-isystem", subprocess.check_output(["clang", "-print-resource-dir"], text=True).strip() + "/include",
                "-fno-stack-protector", "-mcpu=cortex-a55", "-fno-objc-arc", "-c", HERE / "metal_test.m", "-o", OUT / "metal_test.o"], check=True)
wanted = {line.split()[-1] for line in subprocess.run(["llvm-nm", "-u", OUT / "metal_test.o"], capture_output=True, text=True, check=True).stdout.splitlines()}
objc = {n for n in wanted if n.startswith(("_objc_", "__objc_"))}
metal = {n for n in wanted if n.startswith("_MTL")}
graphics = {n for n in wanted if n.startswith("_CG")}  # no default device without it
stubs = []
for path, names in {"/usr/lib/libobjc.A.dylib": objc, build.SYSTEM.format("Metal"): metal, build.SYSTEM.format("CoreGraphics"): graphics, "/usr/lib/libSystem.B.dylib": wanted - objc - metal - graphics | {"dyld_stub_binder"}, build.SYSTEM.replace("Versions/A", "Versions/C").format("Foundation"): {"_NSLog"}}.items():
    stubs.append(OUT / (Path(path).name + ".tbd"))
    stubs[-1].write_text(f"--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\ninstall-name: '{path}'\nexports:\n  - targets: [ arm64-macos ]\n    symbols: [ {', '.join(sorted(names))} ]\n...\n")
subprocess.run(["ld64.lld", "-arch", "arm64", "-platform_version", "macos", "15.0", "27.0", "-fixup_chains", "-adhoc_codesign", "-o", OUT / "metal_test", OUT / "metal_test.o", *stubs], check=True)
build.finish(OUT / "metal_test")

# gpu_open: the driver without Metal
stubs = []
for path, names in {"/usr/lib/libSystem.B.dylib": "_printf _atoi _mach_task_self_ _clock_gettime_nsec_np _memset dyld_stub_binder", build.SYSTEM.format("IOKit"): "_IOServiceMatching _IOServiceGetMatchingService _IOServiceOpen _IOServiceClose _IORegistryEntryGetName _IOConnectCallScalarMethod _IOConnectCallStructMethod"}.items():
    stubs.append(OUT / ("open_" + Path(path).name + ".tbd"))
    stubs[-1].write_text(f"--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\ninstall-name: '{path}'\nexports:\n  - targets: [ arm64-macos ]\n    symbols: [ {', '.join(names.split())} ]\n...\n")
subprocess.run(["clang", "--target=arm64-apple-macos15", "-O1", "-Wall", "-ffreestanding", "-fno-stack-protector", "-mcpu=cortex-a55", "-c", HERE / "gpu_open.c", "-o", OUT / "gpu_open.o"], check=True)
subprocess.run(["ld64.lld", "-arch", "arm64", "-platform_version", "macos", "15.0", "27.0", "-fixup_chains", "-adhoc_codesign", "-o", OUT / "gpu_open", OUT / "gpu_open.o", *stubs], check=True)
build.finish(OUT / "gpu_open")

# surface_probe: surfaces with Apple's lossless compression
subprocess.run(["clang", "--target=arm64-apple-macos15", "-O1", "-Wall", "-Wno-objc-root-class", "-ffreestanding", "-fno-stack-protector", "-mcpu=cortex-a55", "-fno-objc-arc", "-c", HERE / "surface_probe.m", "-o", OUT / "surface_probe.o"], check=True)
wanted = {line.split()[-1] for line in subprocess.run(["llvm-nm", "-u", OUT / "surface_probe.o"], capture_output=True, text=True, check=True).stdout.splitlines()}
groups = {"/usr/lib/libobjc.A.dylib": ("_objc_", "__objc_"), build.SYSTEM.format("Metal"): ("_MTL",), build.SYSTEM.format("CoreGraphics"): ("_CG",), build.SYSTEM.format("CoreVideo"): ("_CV", "_kCV"), build.SYSTEM.format("CoreFoundation"): ("_CF", "_kCF"),
          build.SYSTEM.replace("Versions/A", "Versions/C").format("Foundation"): ("_OBJC_CLASS",)}
stubs = []
for path, starts in {**groups, "/usr/lib/libSystem.B.dylib": None}.items():
    names = {n for n in wanted if starts and n.startswith(starts)} or ({n for n in wanted if not n.startswith(sum(groups.values(), ()))} | {"dyld_stub_binder"} if not starts else set())
    stubs.append(OUT / ("probe_" + Path(path).name + ".tbd"))
    stubs[-1].write_text(f"--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\ninstall-name: '{path}'\nexports:\n  - targets: [ arm64-macos ]\n    symbols: [ {', '.join(sorted(names))} ]\n...\n")
subprocess.run(["ld64.lld", "-arch", "arm64", "-platform_version", "macos", "15.0", "27.0", "-fixup_chains", "-adhoc_codesign", "-o", OUT / "surface_probe", OUT / "surface_probe.o", *stubs], check=True)
build.finish(OUT / "surface_probe")
