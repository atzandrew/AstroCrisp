#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Builds AstroG57Metal.bundle for macOS. From anywhere on the computer; what compiles runs in the container of ../macos/run_box.sh, after its setup.sh, build_llvm.sh
# and build_mesa.sh, and after ../shader-check/build.sh. Mesa there has to be the one that the tests under Linux use.
#   OUT=build/plugin gpu/plugin/build.sh [fake]
#   fake   for macOS without the GPU, under QEMU: our kernel driver's code runs inside the program, on the stand-in of gpu/native/test/fake_g57.cpp. Never to be installed.
#          There PARTS="device commands" takes only these parts, and test/stub_PART.{c,m} for the others
#   JOBS   2
# Every .c and .m outside of test/ belongs to it. Writes to OUT only: AstroG57Metal.bundle, and beside its program a NAME.ARCH.cdhash for each slice.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd); FAKE=; [ "${1:-}" != fake ] || FAKE=1
if [ ! -d /ac/gpu ]; then
  OUT=$(cd "$ROOT" && realpath -m "${OUT:-build/plugin}"); case $OUT in "$ROOT"/build/*) ;; *) echo "OUT has to be in build/"; exit 2;; esac
  [ -z "${PARTS:-}" ] || [ -n "$FAKE" ] || { echo "PARTS only goes with fake"; exit 2; }
  podman run --rm --init --cpus "${JOBS:-2}" --security-opt label=disable -v "$ROOT/build:/w" -v /nix:/nix:ro -v "$ROOT/../ProjectMalum:/malum:ro" -v "$ROOT/gpu/macos:/mac:ro" -v "$ROOT:/ac:ro" \
    -v "$ROOT/gpu/shader-check:/src:ro" -w /w -e OUT="/w/${OUT#"$ROOT"/build/}" -e JOBS="${JOBS:-2}" -e PARTS="${PARTS:-}" astrocrisp-gpu bash /ac/gpu/plugin/build.sh ${FAKE:+fake}
  exec python3 -B "$ROOT/gpu/plugin/link.py" "$OUT" ${FAKE:+fake}
fi
P=/ac/gpu/plugin; N=/ac/gpu/native; mkdir -p "$OUT/o" "$OUT/zig"
. /mac/flags.sh
export ZIG_GLOBAL_CACHE_DIR=$OUT/zig ZIG_LOCAL_CACHE_DIR=$OUT/zig # not that of build/mac
T=$OUT/translator; [ "$T/stamp" -nt "$N/air2nir.patch" ] && [ "$T/stamp" -nt "$N/imageblock.patch" ] || { bash $P/test/translator.sh "$T" && touch "$T/stamp"; }
RT=$T/malum/drivers/v3d71/air2v3d/runtime
INC=(-I$P -I$N -I/ac/kext/g57 -I/mac/include -I"$RT" -I"$T/metal")
WARN=(-Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers -Werror=implicit-function-declaration -Werror=incompatible-pointer-types -Werror=int-conversion)
# Mesa's flags without its warnings switched off, which are for its own headers
MESA=("${INC[@]}"); for f in "${FLAGS[@]}"; do [ "$f" = -w ] || MESA+=("$f"); done

LIST=$OUT/list; : > "$LIST"
add() { local to=$1 from=$2; shift 2; printf '%s\n' "$OUT/o/$to.o" >> "$OUT/objects.new"; printf '%q ' "$to" "$from" "$@" >> "$LIST"; echo >> "$LIST"; }
: > "$OUT/objects.new"
part_of() { case $1 in $P/kernel_mach.c) echo kernel;; $P/encoders/blit.m) echo copies;; $P/*/*) basename "$(dirname "$1")";; *) echo device;; esac; }
ALL="device commands resources encoders copies pipelines"; FILES=()
while read -r f; do p=$(part_of "$f"); [ -z "${PARTS:-}" ] || [ "$p" = kernel ] || [[ " $PARTS " = *" $p "* ]] || continue; FILES+=("$f"); done < <(find $P -path $P/test -prune -o -name '.*' -prune -o \( -name '*.c' -o -name '*.m' \) -print | sort)
[ -z "${PARTS:-}" ] || for p in $ALL; do [[ " $PARTS " = *" $p "* ]] || for f in $P/test/stub_"$p".{c,m}; do [ ! -e "$f" ] || FILES+=("$f"); done; done
for f in "${FILES[@]}"; do
  n=${f#"$P"/}; n=${n//\//_}
  case $f in *.m) add "$n" "$f" mac-cc "${WARN[@]}" -fblocks -fno-objc-exceptions -fno-objc-arc "${MESA[@]}" -DPAN_ARCH=9 -I$P/test;; *) add "$n" "$f" mac-cc "${WARN[@]}" "${MESA[@]}" -DPAN_ARCH=9 -I$P/test;; esac
done
HEAVY=1; [ -z "${PARTS:-}" ] || [[ "$PARTS" =~ resources|encoders|copies|pipelines ]] || HEAVY= # commands and the device need neither Mesa nor the translator
if [ -n "$HEAVY" ]; then
for f in $N/*.c; do [ "$(basename "$f")" = cases_on_cpu.c ] || add "native_$(basename "$f")" "$f" mac-cc "${INC[@]}" "${FLAGS[@]}" -Werror=implicit-function-declaration -DNATIVE -DPAN_ARCH=9; done
for f in "$RT/air2nir.c" "$T/metal/mali_imageblock.c" "$T/metal/mali_air_nir.c" /src/combine_threads.c /src/meet_at_barriers.c; do
  add "translator_$(basename "$f")" "$f" mac-cc "${INC[@]}" "${FLAGS[@]}" -Werror=implicit-function-declaration -DNATIVE -DPAN_ARCH=9; done
add translator_passes "$RT/air2nir_passes.cpp" mac-c++ -std=c++17 -O2 -fno-rtti -fno-exceptions -DNDEBUG -I/w/mac/llvm-src/llvm/include -I/w/mac/llvm-build/include
fi
if [ -n "$FAKE" ]; then
  add fake_g57 $N/test/fake_g57.cpp mac-c++ -std=c++20 -O2 -fno-rtti -fno-exceptions -I/ac/kext/g57 -I/mac/include -I$N/test -include $P/test/device_mac.h
  without=(); [ -z "${PARTS:-}" ] || for p in $ALL; do [[ " $PARTS " = *" $p "* ]] || without+=("-DWITHOUT_$p"); done
  add device_missing $P/test/device_missing.m mac-cc -O2 -fblocks -fno-objc-arc "${INC[@]}" -I$N/test "${without[@]}"
  add device_bundle $P/test/device_bundle.m mac-cc -O2 -Wall -fblocks -fno-objc-exceptions -fno-objc-arc "${INC[@]}" -I$P/test
fi

# Compiled again if the file, or something that it includes, is newer, or if the command has changed
one() {
  eval "set -- $1"; local to=$OUT/o/$1 from=$2 d; shift 2; local command="$* $from"
  if [ -e "$to.o" ] && [ "$(cat "$to.cmd" 2> /dev/null)" = "$command" ]; then
    d=$(sed 's/^[^:]*://; s/\\$//' "$to.d" | tr -s ' \n' '\n\n' | grep . | while read -r h; do [ ! "$h" -nt "$to.o" ] && [ -e "$h" ] || { echo new; break; }; done)
    [ -n "$d" ] || return 0
  fi
  rm -f "$to.o"; "$@" -MMD -MF "$to.d" -c "$from" -o "$to.part" && mv "$to.part" "$to.o" && echo "$command" > "$to.cmd" || { echo "FAILED $from" >&2; return 1; }
}
export -f one; export OUT
tr '\n' '\0' < "$LIST" | xargs -0 -P "${JOBS:-2}" -I{} bash -c 'one "$1"' - {}
mv "$OUT/objects.new" "$OUT/objects"
echo "compiled $(wc -l < "$OUT/objects") files"
