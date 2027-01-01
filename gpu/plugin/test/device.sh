#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Tests of the device that need more than build.sh gives: device_open.m, where each part fails to open, and device_refusals.m, which calls everything that is refused.
# Then device_plants.txt: a mistake at a time in a copy, and a test has to find it.
#   OUT=build/step4/NAME/plugin gpu/plugin/test/device.sh [plants]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
if [ ! -d /ac/gpu ]; then
  OUT=$(cd "$ROOT" && realpath -m "${OUT:-build/plugin-test}"); case $OUT in "$ROOT"/build/*) ;; *) echo "OUT has to be in build/"; exit 2;; esac
  OUT=$OUT PARTS=device FORMS="plain address" "$ROOT/gpu/plugin/test/build.sh" -r device_claims
  CLANG_RT=$(realpath "$(clang -print-resource-dir)/lib")
  exec podman run --rm --init --security-opt label=disable --cap-add=SYS_PTRACE -v "$ROOT/build:/w" -v /nix:/nix:ro -v "$ROOT/../ProjectMalum:/malum:ro" -v "$ROOT/gpu/macos:/mac:ro" -v "$ROOT:/ac:ro" \
    -v "$ROOT/gpu/shader-check:/src:ro" -v "$CLANG_RT:/usr/lib/clang/22/lib:ro" -w /w -e OUT="/w/${OUT#"$ROOT"/build/}" astrocrisp-gpu bash /ac/gpu/plugin/test/device.sh "$@"
fi
OBJC=$(ls -d /nix/store/*-gnustep-libobjc-*/lib | tail -n 1)
WRAP=-Wl; for f in g57k_open g57k_close g57m_{memory,order,encoding,pipelines}_{open,close} IOObjectRetain IOObjectRelease; do WRAP+=,--wrap=$f; done
WITHOUT=(-DWITHOUT_resources -DWITHOUT_encoders -DWITHOUT_copies -DWITHOUT_pipelines)
export ASAN_OPTIONS=detect_leaks=1:detect_stack_use_after_return=1 UBSAN_OPTIONS=halt_on_error=1 LSAN_OPTIONS=suppressions=/ac/gpu/plugin/test/lsan.supp:print_suppressions=0
# all FORM FOLDER PLUGIN: compiles the device's own files from PLUGIN, with the objects of build.sh for everything else, and runs the three tests
all() {
  local form=$1 to=$2 p=$3 f o=() bad=0 flags="-O2 -g"; mkdir -p "$to"
  [ "$form" = plain ] || flags="-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined"
  flags="-I$p $flags @$OUT/flags -std=gnu11 -Wall -Wno-unused-parameter"
  local m="$flags -fobjc-runtime=gnustep-1.9 -fblocks -fno-objc-arc"
  # shellcheck disable=SC2086
  { clang $m -c "$p/device.m" -o "$to/device.o"; clang $m -c "$p/refusals.m" -o "$to/refusals.o"; clang $flags -c "$p/g57_claims.c" -o "$to/claims.o"
    clang $m "${WITHOUT[@]}" -c "$p/test/device_missing.m" -o "$to/missing.o"; clang $m -c "$p/test/device_open.m" -o "$to/open.o"; clang $m -c "$p/test/device_refusals.m" -o "$to/calls.o"
    clang $flags -c "$p/test/device_claims_test.c" -o "$to/claims_test.o"; }
  for f in "$OUT/$form"/o/gpu_plugin_test_{stub_*,fake_*}.m.o; do case $f in *_test.m.o) ;; *) o+=("$f");; esac; done
  local sanitize=; [ "$form" = plain ] || sanitize="-fsanitize=address,undefined"
  # shellcheck disable=SC2086
  link() { clang++ $sanitize -rdynamic -o "$@" -Wl,--start-group "$OUT/$form/libplain.a" "$OUT/$form/libnative.a" -Wl,--end-group -L"$OBJC" -Wl,-rpath,"$OBJC" -lobjc -lm -lpthread -ldl; }
  link "$to/device_open" $WRAP "$to"/{open,device,refusals,claims}.o "${o[@]}"
  link "$to/device_refusals" "$to"/{calls,refusals,device,claims,missing}.o "${o[@]}"
  clang $sanitize -o "$to/device_claims" "$to"/{claims_test,claims}.o
  for f in device_open device_refusals device_claims; do
    timeout -k 5 60 "$to/$f" > "$to/$f.log" 2>&1 && echo "ok   $form/$f: $(tail -n 1 "$to/$f.log")" || { bad=1; echo "FAIL $form/$f: $(grep -m1 -aE "FAIL|ERROR|runtime error" "$to/$f.log" | cut -c1-200)"; }
  done
  return $bad
}
W=$OUT/device; mkdir -p "$W"
if [ "${1:-}" != plants ]; then all plain "$W/plain" /ac/gpu/plugin; all address "$W/address" /ac/gpu/plugin; exit; fi
missed=0 n=0
while IFS='|' read -r file what; do
  case $file in ''|\#*) continue;; esac
  rm -rf "$W/p"; mkdir -p "$W/p/gpu/native" "$W/p/gpu/metal-test"; cp -r /ac/gpu/plugin "$W/p/gpu/"; cp -r /ac/gpu/native/test "$W/p/gpu/native/"; cp /ac/gpu/metal-test/metal_test.m "$W/p/gpu/metal-test/"
  sed -i "$what" "$W/p/gpu/plugin/$file"; n=$((n + 1))
  if cmp -s "$W/p/gpu/plugin/$file" "/ac/gpu/plugin/$file"; then echo "NOT PLANTED $file: $what"; missed=$((missed + 1)); continue; fi
  if said=$(all address "$W/p/out" "$W/p/gpu/plugin" 2>&1); then echo "NOT FOUND $file: $what"; missed=$((missed + 1)); else echo "found $file: $what -- $(grep -m1 -E "^FAIL|error:" <<< "$said" | cut -c1-170)"; fi
done < /ac/gpu/plugin/test/device_plants.txt
echo "$n plants, $missed not found"; [ $missed = 0 ]
