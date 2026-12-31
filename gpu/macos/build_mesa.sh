#!/usr/bin/env bash
# Builds Mesa's Panfrost for macOS on Linux. Runs in the container of ../shader-check with
#   /w      AstroCrisp's build folder; mac/mesa-src is a copy of mesa-src with mesa.patch, mesa-build the one for Linux
#   /mac    this folder, /malum the ProjectMalum checkout (both read-only)
set -euo pipefail
. /w/mac/env.sh
B=/w/mac/mesa-build
cat > /w/mac/bin/mac-pkg-config <<'P'
#!/bin/bash
for a in "$@"; do case "$a" in --version) echo 0.29.2; exit;; --modversion) m=v;; --cflags) m=c;; --libs) m=l;; --variable=*) exit 1;; -*) ;; *) p=${p:-$a};; esac; done
case "$p:${m:-}" in
  libdrm:v) echo 2.4.131;; libdrm:c) echo "-I/malum/drivers/experimental/mali-g610/metal/drm/include -I/w/mac/mesa-src/include -I/mac/include";; libdrm:*) ;;
  zlib:v) echo 1.2.12;; zlib:c) echo -I/w/mac/zlib;; zlib:l) echo -lz;; zlib:*) ;; *) exit 1;; esac
P
chmod +x /w/mac/bin/mac-pkg-config
mkdir -p /w/mac/zlib; cp /usr/include/{zlib,zconf,zlib_name_mangling}.h /w/mac/zlib/ # the interface is the same as that of macOS's libz
cat > /w/mac/mesa.cross <<'P'
[binaries]
c = '/w/mac/bin/mac-cc'
cpp = '/w/mac/bin/mac-c++'
objc = '/w/mac/bin/mac-cc'
ar = '/w/mac/bin/mac-ar'
ranlib = '/w/mac/bin/mac-ranlib'
strip = '/usr/bin/true'
pkg-config = '/w/mac/bin/mac-pkg-config'
[host_machine]
system = 'darwin'
cpu_family = 'aarch64'
cpu = 'cortex-a55'
endian = 'little'
[properties]
needs_exe_wrapper = true
P
cat > /w/mac/mesa.native <<'P'
[binaries]
mesa_clc = '/w/mesa-build/src/compiler/clc/mesa_clc'
vtn_bindgen2 = '/w/mesa-build/src/compiler/spirv/vtn_bindgen2'
panfrost_compile = '/w/mesa-build/src/panfrost/clc/panfrost_compile'
P
[ -f $B/build.ninja ] || meson setup $B /w/mac/mesa-src --cross-file /w/mac/mesa.cross --native-file /w/mac/mesa.native --wrap-mode=nodownload \
  -Dbuildtype=release -Db_ndebug=true -Dgallium-drivers=panfrost -Dvulkan-drivers= -Dtools= -Dpanfrost-rust=false -Dpanfrost-disassemble=false \
  -Dmesa-clc=system -Dprecomp-compiler=system -Dllvm=disabled -Dplatforms= -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=false \
  -Dgles1=disabled -Dgles2=disabled -Dvulkan-layers= -Dzstd=disabled -Dexpat=disabled -Dxmlconfig=disabled -Dshader-cache=enabled \
  -Dlibunwind=disabled -Dlmsensors=disabled -Dvalgrind=disabled -Dbuild-tests=false -Dvideo-codecs= -Dperfetto=false
mapfile -t LIBS < <(ninja -C $B -t targets all | grep -oE '^[^:]*lib(panfrost[-_a-z0-9]*|pan[-_a-z0-9]*|pankmod_lib|gallium|nir|compiler|mesa_util[_a-z0-9]*|blake3|xmlconfig)[^:]*\.a' | grep -v galliumvl | sort -u)
nice ninja -C $B -j ${JOBS:-6} "${LIBS[@]}"
printf '%s\n' "${LIBS[@]}" > /w/mac/mesa.libs
