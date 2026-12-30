#!/usr/bin/env bash
# run.sh NAME FILE.metallib [SETS]: checks one library (a path under build/) with no function constants, then with
# the constant sets 1 to SETS. Writes build/shader-check/NAME.tsv; its first column is the set.
set -uo pipefail
cd "$(dirname "$0")/../.."
podman run --rm --security-opt label=disable -v "$PWD/build:/w" astrocrisp-gpu bash -c '
  one() { /w/shader-check/g57_shader_check -c "$3" "/w/$2" 2> "/tmp/err.$3" | sed "s/^/$3\t/" > "/tmp/out.$3"; }
  export -f one
  seq 0 "$3" | xargs -P 6 -I{} bash -c "one \"$1\" \"$2\" {}"
  for i in $(seq 0 "$3"); do cat "/tmp/out.$i"; done > "/w/shader-check/$1.tsv"
  for i in $(seq 0 "$3"); do cat "/tmp/err.$i"; done > "/w/shader-check/$1.err"' _ "$1" "${2#build/}" "${3:-0}"
cut -f2,3 "build/shader-check/$1.tsv" | sort | uniq -c
