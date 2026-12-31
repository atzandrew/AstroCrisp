#!/usr/bin/env bash
# RECORD=1: a test build that can write down what programs draw (../replay)
# Compiles Malum's Metal plug-in for the Mali: the Pi's plug-in with pr107/plugin.patch. It declares what it uses of macOS itself.
set -euo pipefail
cd "$(dirname "$0")/../.."; HERE=$PWD/gpu/metal; OUT=$PWD/build/metal; MALUM=${MALUM:-$PWD/../ProjectMalum}; MALI=$MALUM/drivers/experimental/mali-g610
rm -rf "$OUT/tree"; mkdir -p "$OUT/tree" "$OUT/inc"
git -C "$MALUM" archive HEAD drivers/v3d71 | tar x -C "$OUT/tree"
(cd "$OUT/tree"; GIT_CEILING_DIRECTORIES=$OUT git apply -p1 "$HERE/pr107/plugin.patch"; for p in "$HERE"/*.patch; do [ ! -e "$p" ] || GIT_CEILING_DIRECTORIES=$OUT git apply -p1 "$p"; done)
python3 -B - "$OUT/tree/drivers/v3d71/metal" "$OUT/inc" <<'P'
import re, sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
import build_malum_metal as b
d = Path(sys.argv[2])
(d / "math.h").write_text(b.MATH_H)
(d / "stdio.h").write_text("#pragma once\n")
source = Path(b.__file__).read_text()
(d / "string.h").write_text(re.search(r'"string.h"\)\.write_text\("""(.*?)"""', source, re.S)[1])
P
T=$OUT/tree/drivers/v3d71
cp "$HERE/pr107/late_completion.inc" "$OUT/inc/"
RECORDER=(); [ -z "${RECORD:-}" ] || RECORDER=(-include "$PWD/gpu/replay/record.h")
sed -i 's/MalumV3DMTLDevice/MalumMaliMTLDevice/g' "$T"/metal/plugin/*.inc "$OUT/inc/late_completion.inc"
clang -target arm64-apple-macos15.0 -mcpu=cortex-a55 -x objective-c -nostdinc -I "$OUT/inc" -I "$HERE" -I "$T/metal" -isystem "$(clang -print-resource-dir)/include" \
  -I "$T/metal/freestanding" -I "$PWD/build/mac/mesa-src/src" -O2 -fno-stack-protector -fno-builtin -DMALUM_GRAPHICS_DIAGNOSTICS=0 -DIOConnectCallScalarMethod=astro_call_scalar -DIOConnectCallStructMethod=astro_call_struct -DIOConnectMapMemory64=astro_map_memory -DMALUM_RK3588_MALI_METAL -include "$HERE/not_merged.h" "${RECORDER[@]}" \
  -fobjc-runtime=macosx-15.0 -fno-objc-arc -fobjc-weak -I "$T/metal/compositor" -I "$PWD/build/shader-check/malum/drivers/v3d71/air2v3d/runtime" -I "$HERE/pr107" -I "$MALI/metal" -I "$MALI" \
  -ferror-limit=0 -c "$T/metal/MalumV3DMetal.m" -o "$OUT/plugin.o"
gpu/macos/run_box.sh bash -c '. /mac/flags.sh; mac-cc "${FLAGS[@]}" -Wall -I/ac/gpu/metal/pr107 -c /ac/gpu/metal/present.c -o /w/metal/present.o; M=/malum/drivers/experimental/mali-g610; mac-cc -std=gnu11 -O2 -Wall -I/mac/include -I/ac/gpu/metal/pr107 \
  -I/w/shader-check/malum/drivers/v3d71/air2v3d/runtime -I$M/metal/drm -I$M/metal/drm/include -I$M/metal -I$M -I/malum/drivers/v3d71/metal/compositor \
  -I/w/mac/mesa-src/include -I/malum/drivers/v3d71/metal -c /ac/gpu/metal/backend.c -o /w/metal/backend.o'
rm -f "$OUT/record.o"; [ -z "${RECORD:-}" ] || gpu/macos/run_box.sh bash -c '. /mac/flags.sh; mac-cc "${FLAGS[@]}" -Wall -c /ac/gpu/replay/record.c -o /w/metal/record.o'
