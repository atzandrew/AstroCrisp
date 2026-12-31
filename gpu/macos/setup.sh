#!/usr/bin/env bash
# Once, outside the container: zig, the compilers under one name each, LLVM's source, and Mesa's with our patch.
# After ../shader-check, which makes build/mesa-src.
set -euo pipefail
cd "$(dirname "$0")/../.."; mkdir -p build/mac/bin; cd build/mac
nix --extra-experimental-features 'nix-command flakes' build nixpkgs#zig -o zig
Z=$(readlink -f zig)/bin/zig
for t in cc c++; do printf '#!/bin/sh\nexec %s %s -target aarch64-macos.15.0 -mcpu=cortex_a55 "$@"\n' "$Z" $t > bin/mac-$t; done
for t in ar ranlib; do printf '#!/bin/sh\nexec %s %s "$@"\n' "$Z" $t > bin/mac-$t; done
chmod +x bin/*
echo 'export ZIG_GLOBAL_CACHE_DIR=/w/mac/zc ZIG_LOCAL_CACHE_DIR=/w/mac/zc PATH=/w/mac/bin:$PATH' > env.sh
[ -f llvm.tar.xz ] || curl -fL -o llvm.tar.xz https://github.com/llvm/llvm-project/releases/download/llvmorg-22.1.8/llvm-project-22.1.8.src.tar.xz
echo "922f1817a0df7b1489272d18134ee0087a8b068828f87ac63b9861b1a9965888  llvm.tar.xz" | sha256sum -c
[ -d llvm-src ] || { mkdir llvm-src; tar xf llvm.tar.xz -C llvm-src --strip-components 1 --wildcards '*/llvm/*' '*/cmake/*' '*/third-party/*' '*/libc/*'; }
[ -d mesa-src ] || { cp -r ../mesa-src mesa-src; patch -p1 -d mesa-src < ../../gpu/macos/mesa.patch; }
