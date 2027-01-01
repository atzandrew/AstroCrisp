#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Mistakes that the tests of encoders/ and of gpu/native's recorder, draws and passes have to find. The list is encoders_plants.txt.
#   OUT=build/step4/NAME/encoders_plants gpu/plugin/test/encoders_plants.sh [WORD ...]      WORD: part of a name
# Builds in OUT only, and a changed file is a copy there: the tree stays as it is. Ends with 0 if all are found.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../../.." && pwd); cd "$ROOT"; OUT=$(realpath -m "${OUT:?}"); RT=$(realpath "$(clang -print-resource-dir)/lib")
case $OUT in "$ROOT"/build/*) ;; *) echo "OUT has to be in build/"; exit 2;; esac
OUT=$OUT PARTS="encoders commands resources" FORMS=plain gpu/plugin/test/build.sh encoders
exec podman run --rm --init --security-opt label=disable -v "$ROOT/build:/w" -v /nix:/nix:ro -v "$ROOT/../ProjectMalum:/malum:ro" -v "$ROOT/gpu/macos:/mac:ro" -v "$ROOT:/ac:ro" -v "$ROOT/gpu/shader-check:/src:ro" \
  -v "$RT:/usr/lib/clang/22/lib:ro" -w /w -e OUT="/w/${OUT#"$ROOT"/build/}" astrocrisp-gpu python3 -B /ac/gpu/plugin/test/encoders_plants.py "$@"
