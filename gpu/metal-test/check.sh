#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# What can be known of metal_test without a phone:   OUT=build/step4/NAME/metal gpu/metal-test/check.sh
#  1. claims.py: every question and need has a check, and the lists fit the driver's
#  2. each test runs once on an object that does nothing (linux/metal_linux.m): none may end, hang or call what isn't there. Its results are wrong, of course
#  3. linux/shaders.py reads the shaders that came by
#  4. over the plug-in itself and the stand-ins for Metal and the kernel: what needs neither a compiler nor a GPU has to be right
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd); cd "$ROOT"; OUT=$(realpath -m "${OUT:?}"); IN=/w/${OUT#"$ROOT"/build/}; BAD=0
case $OUT in "$ROOT"/build/*) ;; *) echo "OUT has to be in build/"; exit 2;; esac
box() { podman run --rm --init --memory 3g --security-opt label=disable -v "$ROOT/build:/w" -v /nix:/nix:ro -v "$ROOT:/ac:ro" -w /w "$@"; }
say() { if [ "$1" = 0 ]; then echo "ok   $2"; else echo "FAIL $2"; BAD=1; fi; }
mkdir -p "$OUT"
r=0; python3 -B gpu/metal-test/claims.py > "$OUT/claims.log" || r=1; say $r "claims: $(tail -n 1 "$OUT/claims.log")"
OUT=$OUT PARTS="device commands resources encoders copies pipelines" FORMS="plain address" gpu/plugin/test/build.sh metal_linux > "$OUT/build.log" 2>&1 || { grep -m 5 -E "error|undefined" "$OUT/build.log"; echo "FAIL it doesn't build"; exit 1; }
rm -rf "$OUT/shaders"; mkdir "$OUT/shaders"
box -e METAL_DRY="$IN/shaders" astrocrisp-gpu timeout 600 "$IN/plain/metal_test" > "$OUT/dry.log" 2>&1 || true
r=0; grep -aE "^OFF [a-z_0-9]+: (not done after|ended by signal|ended with|said nothing)|unrecognized selector|can't be written" "$OUT/dry.log" && r=1; grep -qaE "^[0-9]+ passed, .* \(0 of them" "$OUT/dry.log" || r=1
say $r "every line once: $(grep -caE '^(ok |OFF|not) ' "$OUT/dry.log") results, $(tail -n 1 "$OUT/dry.log" | grep -oE '[0-9]+ of them ended or hung')"
r=0; python3 -B gpu/metal-test/linux/shaders.py "$OUT/shaders" > "$OUT/shaders.log" 2>&1 || { r=1; head -n 20 "$OUT/shaders.log"; }; say $r "shaders: $(tail -n 1 "$OUT/shaders.log")"
r=0; box -e ASAN_OPTIONS=detect_leaks=0 -e UBSAN_OPTIONS=halt_on_error=1 astrocrisp-gpu timeout 300 "$IN/address/metal_test" ${TESTS:-claims refusals} > "$OUT/plugin.log" 2>&1 || true
grep -aE "^OFF|^FAIL|ERROR|said nothing" "$OUT/plugin.log" | grep -v "no Metal compiler here" | head -n 20 | grep . && r=1; grep -qaE "^[0-9]+ passed" "$OUT/plugin.log" || r=1
say $r "over the plug-in: $(tail -n 1 "$OUT/plugin.log")"
exit $BAD
