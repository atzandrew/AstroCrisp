#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Each line of commands_plants.txt is a mistake: NAME|FILE of ../commands|TEST that has to find it|TEXT|WHAT IT BECOMES ("\n": new line, "\|": a bar).
#   OUT=build/step4/NAME/plants gpu/plugin/test/commands_plants.sh [part of a name]
# Found: the test fails, crashes or doesn't end. First each test has to be right without any. EXTRA="-v FROM:TO:ro" are more files to put in place of ours.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../../.." && pwd); OUT=$(realpath -m "${OUT:-$ROOT/build/step4/commands/plants}"); ONLY=${1:-}
case $OUT in "$ROOT"/build/*) ;; *) echo "OUT has to be in build/"; exit 2;; esac
RT=$(realpath "$(clang -print-resource-dir)/lib"); mkdir -p "$OUT"; cp "$ROOT"/gpu/plugin/commands/* "$OUT/"
declare -A ARGS=([order]="400000 1" [cases]="" [sched]="20000 1" [metal]="")
run() { # TEST: the box sees the files of OUT instead of ../commands
  podman run --rm --init --security-opt label=disable -v "$ROOT/build:/w" -v /nix:/nix:ro -v "$ROOT/../ProjectMalum:/malum:ro" -v "$ROOT/gpu/macos:/mac:ro" -v "$ROOT:/ac:ro" \
    -v "$ROOT/gpu/shader-check:/src:ro" -v "$RT:/usr/lib/clang/22/lib:ro" -v "$OUT:/ac/gpu/plugin/commands:ro" ${EXTRA:-} -w /w -e OUT="/w/${OUT#"$ROOT"/build/}/b" -e PARTS=commands \
    -e FORMS=plain -e LIMIT=150 -e ARGS="${ARGS[$1]}" astrocrisp-gpu bash /ac/gpu/plugin/test/build.sh -r "commands_$1" > "$OUT/log" 2>&1
}
for t in order cases sched metal; do run $t || { echo "commands_$t is wrong without any mistake:"; tail -n 5 "$OUT/log"; exit 1; }; done
found=0; missed=0
while IFS= read -r line; do
  [[ -z $ONLY || $line == *"$ONLY"* ]] || continue
  IFS=$'\t' read -r name file test < <(python3 -B - "$line" "$ROOT/gpu/plugin/commands" "$OUT" <<'P'
import re, sys
name, file, test, old, new = (x.replace('\\|', '|').replace('\\n', '\n') for x in re.split(r'(?<!\\)\|(?!\|)', sys.argv[1], maxsplit=4))
s = open(f'{sys.argv[2]}/{file}').read()
if s.count(old) != 1: print(f'{name}\t{file}\tNONE'); sys.exit()
open(f'{sys.argv[3]}/{file}', 'w').write(s.replace(old, new)); print(f'{name}\t{file}\t{test}')
P
)
  if [ "$test" = NONE ]; then echo "GONE    $name: its text isn't there once"; missed=$((missed + 1)); continue; fi
  if run "$test"; then echo "MISSED  $name ($test)"; missed=$((missed + 1))
  elif grep -qE "error: |ld.bfd|undefined reference" "$OUT/log"; then echo "BROKEN  $name: $(grep -m1 -E 'error: |undefined reference' "$OUT/log" | cut -c1-150)"; missed=$((missed + 1))
  else echo "found   $name: $(grep -m1 -aE '^FAIL' "$OUT/log" | cut -c1-170)"; found=$((found + 1)); fi
  cp "$ROOT/gpu/plugin/commands/$file" "$OUT/$file"
done < "$ROOT/gpu/plugin/test/commands_plants.txt"
echo "$found found, $missed not"; [ $missed = 0 ]
