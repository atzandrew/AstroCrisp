#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# The translator's sources with all our patches, as ../../shader-check/build.sh and ../../native/build.sh make them, in a folder of our own: translator.sh FOLDER
set -euo pipefail
O=$1; rm -rf "$O"; mkdir -p "$O/malum/drivers/v3d71/air2v3d"; export GIT_CEILING_DIRECTORIES=$O
cp -r /malum/drivers/v3d71/air2v3d/runtime "$O/malum/drivers/v3d71/air2v3d/"; cp -r /malum/drivers/experimental/mali-g610 "$O/"
M=$O/mali-g610/metal
for p in mali cache vertex-buffers; do git -C "$M" apply "/ac/gpu/shader-check/$p.patch"; done
(cd "$O/malum"; git apply "$M/air.patch"; git apply /ac/gpu/shader-check/air2nir.patch; git apply -p0 /ac/gpu/native/air2nir.patch)
patch -s -d "$M" -p0 < /ac/gpu/native/imageblock.patch
ln -s mali-g610/metal "$O/metal"
