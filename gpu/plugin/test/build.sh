#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Builds the plug-in for Linux, on the stand-in for macOS in fake/, with its tests, and runs them. From anywhere, outside of the container or in it:
#   OUT=build/step4/NAME/plugin PARTS="commands resources" gpu/plugin/test/build.sh [-r] [-d] [TEST ...]
#   PARTS   device commands resources encoders copies pipelines; the others are replaced by stub_PART.{c,m}. Not set: every part
#   FORMS   plain address thread (address: with undefined behaviour). Not set: all three
#   TEST    the beginning of names of NAME_test.{c,m}. Without: those of PARTS, and those that belong to no part
#   -r      runs them, each for at most LIMIT seconds (300), and ends with a table. ARGS are their arguments
#   -d      for Debian on the phone: kernel_panfrost.c in place of our driver and its stand-in, plain only, with all libraries in OUT/run
#   -p      kernel_panfrost.c here, on panfrost's calls without a GPU: nothing runs, but every chain is looked at
#   JOBS    2. Other environment for the tests: put it into SET, as SET="FAKE_BUG=3"
# Writes to OUT only. Programs are OUT/FORM/NAME_test, what they said is OUT/FORM/NAME_test.log.
set -euo pipefail
if [ ! -d /ac/gpu ]; then
  ROOT=$(cd "$(dirname "$0")/../../.." && pwd); OUT=${OUT:-build/step4/tests/plugin}
  OUT=$(cd "$ROOT" && realpath -m "$OUT"); case $OUT in "$ROOT"/build/*) OUT=/w/${OUT#"$ROOT"/build/};; *) echo "OUT has to be in build/"; exit 2;; esac
  args=(); for v in PARTS FORMS LIMIT ARGS JOBS SET MESA; do [ -z "${!v+x}" ] || args+=(-e "$v=${!v}"); done
  CLANG_RT=$(realpath "$(clang -print-resource-dir)/lib") # the container has no sanitizers
  exec podman run --rm --init --security-opt label=disable --cap-add=SYS_PTRACE -v "$ROOT/build:/w" -v /nix:/nix:ro -v "$ROOT/../ProjectMalum:/malum:ro" \
    -v "$ROOT/gpu/macos:/mac:ro" -v "$ROOT:/ac:ro" -v "$ROOT/gpu/shader-check:/src:ro" -v "$CLANG_RT:/usr/lib/clang/22/lib:ro" -w /w -e OUT="$OUT" "${args[@]}" \
    astrocrisp-gpu bash /ac/gpu/plugin/test/build.sh "$@"
fi
RUN=; DEBIAN=; PANFROST=; TESTS=()
for a; do case $a in -r) RUN=1;; -d) DEBIAN=1;; -p) PANFROST=1 SET="NO_GPU=1 ${SET:-}";; -*) sed -n '3,13p' "$0"; exit 2;; *) TESTS+=("$a");; esac; done
mkdir -p "$OUT"
DEBIAN=$DEBIAN PANFROST=$PANFROST python3 -B /ac/gpu/plugin/test/ninja.py "$OUT" "${TESTS[@]}"
ninja -C "$OUT" -j "${JOBS:-2}" --quiet -k 0
[ -z "$DEBIAN" ] || bash "$OUT/collect.sh"
[ -n "$RUN" ] || { echo "built $(wc -l < "$OUT/programs") programs in $OUT"; exit 0; }
BAD=0
export ASAN_OPTIONS=detect_leaks=1:abort_on_error=0:allocator_may_return_null=1:detect_stack_use_after_return=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
  TSAN_OPTIONS=halt_on_error=0:second_deadlock_stack=1:history_size=4:suppressions=/ac/gpu/plugin/test/tsan.supp LSAN_OPTIONS=suppressions=/ac/gpu/plugin/test/lsan.supp:print_suppressions=0
while read -r p; do
  from=$SECONDS; r=0
  (cd "$OUT"; exec env ${SET:-} timeout -k 5 "${LIMIT:-300}" "./$p" ${ARGS:-}) > "$OUT/$p.log" 2>&1 || r=$?
  [ $r != 124 ] || echo "no end in ${LIMIT:-300} s" >> "$OUT/$p.log"
  if [ $r = 0 ]; then echo "ok   $p, $((SECONDS - from)) s: $(tail -n 1 "$OUT/$p.log" | cut -c1-150)"
  else BAD=$((BAD + 1)); echo "FAIL $p ($r), $((SECONDS - from)) s: $(grep -m1 -aE 'FAIL|ERROR:|WARNING: Thread|runtime error|no end' "$OUT/$p.log" | cut -c1-200)"; fi
done < "$OUT/programs"
echo "$(($(wc -l < "$OUT/programs") - BAD)) passed, $BAD failed"; [ $BAD = 0 ]
