#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# The bundle's pipelines on macOS's own Metal, in Recovery under QEMU and with the stand-in for the kernel: once as arm64e, once as arm64. Without a phone, some minutes.
#   OUT=build/plugin-fake gpu/plugin/build.sh fake; OUT=build/plugin-fake gpu/plugin/test/pipelines_bundle.sh
# KERNEL is the image from kext/build.py. BUILD_ONLY=1: without QEMU. All that was said is in OUT/pipelines.log
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../../.." && pwd); cd "$ROOT"; OUT=$(realpath -m "${OUT:-build/plugin-fake}"); T=$OUT/pipelines; E=/System/Library/Extensions; mkdir -p "$T"
case $OUT in "$ROOT"/build/*) ;; *) echo "OUT has to be in build/"; exit 2;; esac
podman run --rm --init --cpus 2 --security-opt label=disable -v "$ROOT/build:/w" -v "$ROOT:/ac:ro" -v "$ROOT/gpu/macos:/mac:ro" -v /nix:/nix:ro -v "$ROOT/../ProjectMalum:/malum:ro" \
  -v "$ROOT/gpu/shader-check:/src:ro" -w /w -e O="/w/${OUT#"$ROOT"/build/}" astrocrisp-gpu bash -c 'set -e; . /mac/flags.sh; export ZIG_GLOBAL_CACHE_DIR=$O/zig ZIG_LOCAL_CACHE_DIR=$O/zig; T=$O/pipelines
  for f in slow_add corner pair linked shape spread gather; do llvm-as /ac/gpu/native/test/shaders/$f.ll -o $T/$f.bc; done; head -c 1000 $T/slow_add.bc > $T/broken.bc
  python3 -B /ac/gpu/plugin/test/pipelines_library.py $T/own.metallib kernel:slow_add=$T/slow_add.bc vertex:corner=$T/corner.bc fragment:pair=$T/pair.bc kernel:linked=$T/linked.bc \
    visible:shape=$T/shape.bc vertex:spread=$T/spread.bc fragment:gather=$T/gather.bc kernel:broken=$T/broken.bc
  mac-cc -std=gnu11 -O1 -Wall -fblocks -fno-objc-exceptions -fno-objc-arc "${FLAGS[@]}" -DPAN_ARCH=9 -I/ac/gpu/plugin -I/ac/gpu/plugin/test -I/ac/gpu/native -I/ac/kext/g57 -I/mac/include \
    -c /ac/gpu/plugin/test/pipelines_bundle.m -o $T/test.o'
python3 -B - "$T" <<'P'
import importlib.util, shutil, subprocess, sys
from pathlib import Path
spec = importlib.util.spec_from_file_location("plugin_link", "gpu/plugin/link.py"); link = importlib.util.module_from_spec(spec); spec.loader.exec_module(link)
t = Path(sys.argv[1]); o = t / "test.o"
subprocess.run(["ld64.lld", "-arch", "arm64", "-platform_version", "macos", "15.0", "27.0", "-fixup_chains", "-adhoc_codesign", "-sectcreate", "__TEXT", "__library", t / "own.metallib",
                "-o", t / "on_arm64", o, *link.stubs(t, link.undefined([o]) - {"__mh_execute_header"})], check=True)
shutil.copy(t / "on_arm64", t / "on_arm64e"); link.build.finish(t / "on_arm64e")
P
[ -z "${BUILD_ONLY:-}" ] || exit 0
trap 'rm -f "$T"/recovery.{disk,ram,img}' EXIT
python3 -B boot/pack.py --machine qemu --recovery --kernel "${KERNEL:-build/kext/vma2_astro.img}" --program "$OUT/AstroG57Metal.bundle/Contents/MacOS/AstroG57Metal" --program "$T/on_arm64e" --program "$T/on_arm64" \
  --disk "$T/recovery.disk" --out "$T/recovery.img" --script "mount_tmpfs $E; dd if=/dev/disk0s2 of=$E/b bs=64k; dd if=/dev/disk0s3 of=$E/arm64e bs=64k; dd if=/dev/disk0s4 of=$E/arm64 bs=64k; chmod +x $E/b $E/arm64*" \
  --script "L=\$(find /System /usr -name '*.metallib' ! -path '*GPUCompiler*' ! -name 'ci_*' ! -name CoreImage.metallib 2>/dev/null); echo PIPELINES libraries: \$L; find /System -name '*MTLCompiler*' 2>/dev/null" \
  --script "for p in arm64e arm64; do echo PIPELINES begin \$p; $E/\$p $E/b \$L 2>&1; echo PIPELINES result \$p \$?; done" | tail -n 1
timeout 1700 python3 -B boot/run_qemu.py --image "$T/recovery.img" --disk "$T/recovery.disk" --log "$OUT/pipelines.log" --timeout "${LIMIT:-900}" --quiet 200 > /dev/null 2>&1 || true
grep -aE "^(PIPELINES|FAIL)|dyld|not valid|[Kk]illed|Abort|Segm|uncaught" "$OUT/pipelines.log" | tr -d '\r' | cut -c1-300 || true
[ "$(grep -acE "^PIPELINES end: [0-9]+ right, 0 wrong" "$OUT/pipelines.log")" = 2 ] && [ "$(grep -acE "^PIPELINES result arm64e? 0" "$OUT/pipelines.log")" = 2 ]
