#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# The bundle on macOS's own Metal, without a GPU and without the phone: in Recovery under QEMU, with the stand-in for the kernel in the bundle itself. Once for each
# slice, arm64e first. About three minutes.
#   OUT=build/plugin-fake [PARTS="device commands"] gpu/plugin/build.sh fake; OUT=build/plugin-fake gpu/plugin/test/device_bundle.sh
# KERNEL is the image from kext/build.py. All that was said is in OUT/recovery.log
set -euo pipefail
cd "$(dirname "$0")/../../.."; OUT=$(realpath "${OUT:-build/plugin-fake}"); E=/System/Library/Extensions; C=$E/AstroG57Metal.bundle/Contents
trap 'rm -f "$OUT"/recovery.{disk,ram,img}' EXIT
python3 -B boot/pack.py --machine qemu --recovery --kernel "${KERNEL:-build/kext/vma2_astro.img}" --program "$OUT/AstroG57Metal.bundle/Contents/MacOS/AstroG57Metal" --program "$OUT/device_bundle" \
  --program "$OUT/device_bundle_arm64" --disk "$OUT/recovery.disk" --out "$OUT/recovery.img" --script "C=$C; mount_tmpfs $E; mkdir -p \$C/MacOS" \
  --script "dd if=/dev/disk0s2 of=\$C/MacOS/AstroG57Metal bs=64k; dd if=/dev/disk0s3 of=$E/t bs=64k; dd if=/dev/disk0s4 of=$E/u bs=64k" \
  --script "chmod +x $E/t $E/u \$C/MacOS/*; for p in t u; do $E/\$p $E/AstroG57Metal.bundle 2>&1; done" | tail -n 1
timeout 500 python3 -B boot/run_qemu.py --image "$OUT/recovery.img" --disk "$OUT/recovery.disk" --log "$OUT/recovery.log" --timeout "${LIMIT:-420}" --quiet 90 > /dev/null 2>&1 || true
grep -aE "^(BUNDLE|FAIL)|dyld|not valid|[Kk]illed|Abort|Segm" "$OUT/recovery.log" || true
[ "$(grep -acE "^BUNDLE end: [0-9]+ right, 0 wrong" "$OUT/recovery.log")" = 2 ]
