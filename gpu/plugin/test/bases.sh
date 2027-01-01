#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# bases_test on macOS's own Metal, in Recovery under QEMU, and what it sees there beside what it sees on the stand-in here. About a minute, without a phone.
#   OUT=build/step4/NAME/bases gpu/plugin/test/bases.sh LOG     LOG: of bases_test under Linux, from build.sh. Ends well if both see the same
# KERNEL is the image from kext/build.py. After gpu/macos's setup.sh
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../../.." && pwd); LOG=$(realpath "$1"); cd "$ROOT"; OUT=$(realpath -m "${OUT:?}"); mkdir -p "$OUT"/{o,zig}; E=/System/Library/Extensions
case $OUT in "$ROOT"/build/*) ;; *) echo "OUT has to be in build/"; exit 2;; esac
podman run --rm --init --cpus 2 --security-opt label=disable -v "$ROOT/build:/w" -v "$ROOT:/ac:ro" -v "$ROOT/gpu/macos:/mac:ro" -v /nix:/nix:ro -v "$ROOT/../ProjectMalum:/malum:ro" \
  -v "$ROOT/gpu/shader-check:/src:ro" -w /w -e O="/w/${OUT#"$ROOT"/build/}" astrocrisp-gpu bash -c '. /mac/flags.sh; export ZIG_GLOBAL_CACHE_DIR=$O/zig ZIG_LOCAL_CACHE_DIR=$O/zig
  mac-cc -O1 -Wall -fblocks -fno-objc-exceptions -fno-objc-arc -I/ac/gpu/plugin -I/ac/gpu/plugin/test -I/ac/gpu/plugin/test/fake -c /ac/gpu/plugin/test/bases_test.m -o $O/o/bases_test.o'
python3 -B - "$OUT" <<'P'
import importlib.util, subprocess, sys
from pathlib import Path
spec = importlib.util.spec_from_file_location("plugin_link", "gpu/plugin/link.py"); link = importlib.util.module_from_spec(spec); spec.loader.exec_module(link)
out = Path(sys.argv[1]); o = out / "o/bases_test.o"
subprocess.run(["ld64.lld", "-arch", "arm64", "-platform_version", "macos", "15.0", "27.0", "-fixup_chains", "-adhoc_codesign", "-o", out / "bases_test", o, *link.stubs(out / "o", link.undefined([o]))], check=True)
link.build.finish(out / "bases_test")
P
trap 'rm -f "$OUT"/recovery.{disk,ram,img}' EXIT
python3 -B boot/pack.py --machine qemu --recovery --kernel "${KERNEL:-build/kext/vma2_astro.img}" --program "$OUT/bases_test" --disk "$OUT/recovery.disk" --out "$OUT/recovery.img" \
  --script "mount_tmpfs $E" --script "dd if=/dev/disk0s2 of=$E/t bs=64k; chmod +x $E/t" --script "$E/t 2>&1" | tail -n 1
timeout 300 python3 -B boot/run_qemu.py --image "$OUT/recovery.img" --disk "$OUT/recovery.disk" --log "$OUT/recovery.log" --timeout "${LIMIT:-200}" --quiet 60 > /dev/null 2>&1 || true
grep -aoE "(SEEN|FAIL) .*|bases: [0-9]+ right.*" "$OUT/recovery.log" | tr -d '\r' > "$OUT/macos" || true
grep -aoE "(SEEN|FAIL) .*|bases: [0-9]+ right.*" "$LOG" > "$OUT/here"
grep -q '^bases: .* 0 wrong' "$OUT/macos" || { echo "it did not get to its end in macOS"; grep -aE "dyld|not valid|[Kk]illed|Abort|Segm|uncaught|exception" "$OUT/recovery.log" | tail -n 5; }
if diff --label macOS --label "the stand-in" -U0 "$OUT/macos" "$OUT/here" > "$OUT/difference"; then echo "$(grep -c . "$OUT/macos") lines, the same on both"; else grep -v '^@@' "$OUT/difference"; exit 1; fi
