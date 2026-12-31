#!/bin/sh
# run_box.sh COMMAND...: in the container of ../shader-check, with the folders that the scripts here expect
cd "$(dirname "$0")/../.." || exit 1
exec podman run --rm --security-opt label=disable -v "$PWD/build:/w" -v /nix:/nix:ro -v "$PWD/../ProjectMalum:/malum:ro" -v "$PWD/gpu/macos:/mac:ro" \
  -v "$PWD:/ac:ro" -v "$PWD/gpu/shader-check:/src:ro" -v "$PWD/gpu/device-test:/test:ro" -w /w astrocrisp-gpu "$@"
