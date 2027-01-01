#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Planted mistakes that the tests of pipelines/ have to find. Each one is a changed copy of one file, which the container sees in its place: the tree stays as it is.
#   OUT=build/step4/NAME/plants gpu/plugin/test/pipelines_plants.sh [BEGINNING OF A NAME]
# The list is pipelines_plants.txt: name, test, form, file, and a Python expression on its text 's', separated by tabs. Ends with a table; 1 if one wasn't found.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../../.." && pwd); OUT=${OUT:-build/step4/shaders/plants}; case $OUT in build/*);; *) echo "OUT has to be in build/"; exit 2;; esac
mkdir -p "$ROOT/$OUT/changed"; MISSED=0; CLANG_RT=$(realpath "$(clang -print-resource-dir)/lib")
run() { # FORM TEST [mounts]
  podman run --rm --init --security-opt label=disable --cap-add=SYS_PTRACE -v "$ROOT/build:/w" -v /nix:/nix:ro -v "$ROOT/../ProjectMalum:/malum:ro" -v "$ROOT/gpu/macos:/mac:ro" -v "$ROOT:/ac:ro" \
    -v "$ROOT/gpu/shader-check:/src:ro" -v "$CLANG_RT:/usr/lib/clang/22/lib:ro" "${@:3}" -w /w -e OUT="/w/${OUT#build/}" -e PARTS="pipelines resources" -e FORMS="$1" -e LIMIT=120 \
    astrocrisp-gpu bash /ac/gpu/plugin/test/build.sh -r "$2" 2>&1; }
# ninja goes by time, and the real file is older than what was built from its changed copy
forget() { case $2 in *.patch) rm -f "$ROOT/$OUT/translator.stamp";; esac; rm -f "$ROOT/$OUT/$1"/o/*"$(basename "$2")".o "$ROOT/$OUT/$1/o/t_$(basename "$2" | sed 's/\.[a-z]*$//').o" "$ROOT/$OUT/$1"/o/*"$3"*.o; }
# First without any: a test that fails anyway finds everything
declare -A CLEAN
while IFS=$'\t' read -r name test form file change; do
  case $name in ''|\#*) continue;; "${1:-}"*);; *) continue;; esac
  if [ -z "${CLEAN[$form $test]:-}" ]; then
    forget "$form" "$file" "$test"; said=$(run "$form" "$test"); CLEAN[$form $test]=1
    grep -aq '^FAIL \|^FAILED\|^0 passed' <<< "$said" && { echo "without a mistake $form/$test fails: $(grep -m1 FAIL <<< "$said")"; exit 2; }
  fi
  copy="$ROOT/$OUT/changed/$name-$(basename "$file")"
  python3 - "$ROOT/$file" "$copy" "$change" <<'P' || { echo "NO PLACE  $name"; MISSED=1; continue; }
import sys
s = open(sys.argv[1]).read(); n = eval(sys.argv[3]); open(sys.argv[2], 'w').write(n); sys.exit(n == s)
P
  said=$(run "$form" "$test" -v "$copy:/ac/$file:ro")
  if grep -aq '^FAIL ' <<< "$said"; then echo "found     $name: $(grep -am1 '^FAIL ' <<< "$said" | cut -c1-170)"
  else echo "MISSED    $name: $(tail -n 3 <<< "$said" | cut -c1-300)"; MISSED=1; fi
  forget "$form" "$file" "$test"
done < "$(dirname "$0")/pipelines_plants.txt"
exit $MISSED
