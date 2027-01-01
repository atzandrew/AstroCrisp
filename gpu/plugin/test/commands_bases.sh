#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# commands_metal_test on macOS's own Metal, in Recovery under QEMU and with the stand-in for the kernel: once as arm64e, once as arm64. Without a phone, some minutes.
#   OUT=build/step4/NAME/bases gpu/plugin/test/commands_bases.sh [ROUNDS]     ROUNDS: of 8 threads, 60. Ends well if both are right
# It is one program, device/ and commands/ with the test, as the test looks inside. KERNEL is the image from kext/build.py. All that was said is in OUT/recovery.log
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../../.." && pwd); cd "$ROOT"; OUT=$(realpath -m "${OUT:?}"); E=/System/Library/Extensions; TEST=(commands_metal_test commands_macos)
case $OUT in "$ROOT"/build/*) ;; *) echo "OUT has to be in build/"; exit 2;; esac
OUT=$OUT PARTS="device commands" gpu/plugin/build.sh fake | tail -n 1
podman run --rm --init --cpus 2 --security-opt label=disable -v "$ROOT/build:/w" -v "$ROOT:/ac:ro" -v "$ROOT/gpu/macos:/mac:ro" -v /nix:/nix:ro -v "$ROOT/../ProjectMalum:/malum:ro" \
  -v "$ROOT/gpu/shader-check:/src:ro" -w /w -e O="/w/${OUT#"$ROOT"/build/}" astrocrisp-gpu bash -c '. /mac/flags.sh; export ZIG_GLOBAL_CACHE_DIR=$O/zig ZIG_LOCAL_CACHE_DIR=$O/zig
  for t; do mac-cc -std=gnu11 -O1 -Wall -fblocks -fno-objc-exceptions -fno-objc-arc -I/ac/gpu/plugin -I/ac/gpu/plugin/test -I/ac/gpu/plugin/test/fake -I/ac/gpu/native -I/ac/gpu/native/test -I/ac/kext/g57 -I/mac/include \
    -c /ac/gpu/plugin/test/$t.m -o $O/$t.o || exit 1; done' - "${TEST[@]}"
python3 -B - "$OUT" "${TEST[@]}" <<'P'
import importlib.util, shutil, subprocess, sys
from pathlib import Path
spec = importlib.util.spec_from_file_location("plugin_link", "gpu/plugin/link.py"); link = importlib.util.module_from_spec(spec); spec.loader.exec_module(link)
out = Path(sys.argv[1]); libraries = link.link.libraries()
objects = [Path("build") / Path(o).relative_to("/w") for o in (out / "objects").read_text().split() if not o.endswith("/device_bundle.o")] + [out / f"{t}.o" for t in sys.argv[2:]]
have = {n for f in libraries for n in subprocess.run(["llvm-nm", "--defined-only", "-j", f], capture_output=True, text=True, check=True).stdout.split()}
(out / "test").mkdir(exist_ok=True)
stubs = link.stubs(out / "test", {n for n in link.undefined(objects) - have if not n.startswith("l_")})
subprocess.run(["ld64.lld", "-arch", "arm64", "-platform_version", "macos", "15.0", "27.0", "-fixup_chains", "-adhoc_codesign", "-dead_strip", "-dead_strip_dylibs", "-map", out / "on.map", "-o", out / "on_arm64",
                *objects, *libraries, *stubs], check=True)
shutil.copy(out / "on_arm64", out / "on_arm64e"); link.build.finish(out / "on_arm64e")
P
[ -z "${BUILD_ONLY:-}" ] || exit 0
trap 'rm -f "$OUT"/recovery.{disk,ram,img}' EXIT
python3 -B boot/pack.py --machine qemu --recovery --kernel "${KERNEL:-build/kext/vma2_astro.img}" --program "$OUT/on_arm64e" --program "$OUT/on_arm64" --disk "$OUT/recovery.disk" \
  --out "$OUT/recovery.img" --script "mount_tmpfs $E; dd if=/dev/disk0s2 of=$E/arm64e bs=64k; dd if=/dev/disk0s3 of=$E/arm64 bs=64k; chmod +x $E/arm64e $E/arm64" \
  --script "for p in arm64e arm64; do echo COMMANDS begin \$p; $E/\$p ${1:-60} 2>&1; echo COMMANDS result \$p \$?; done" | tail -n 1
timeout 1700 python3 -B boot/run_qemu.py --image "$OUT/recovery.img" --disk "$OUT/recovery.disk" --log "$OUT/recovery.log" --timeout "${LIMIT:-900}" --quiet 200 > /dev/null 2>&1 || true
grep -aE "^(COMMANDS|FAIL|commands, as Metal|  lives)|with a port|^round |^single|dyld|not valid|[Kk]illed|Abort|Segm|uncaught|^[0-9]+ +[^ ]+ +0x" "$OUT/recovery.log" | tr -d '\r' || true
[ "$(grep -acE "^commands, as Metal: [0-9]+ right, 0 wrong" "$OUT/recovery.log")" = 2 ] && [ "$(grep -acE "^COMMANDS result arm64e? 0" "$OUT/recovery.log")" = 2 ]
