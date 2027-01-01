# Shader check

Compiles every shader function in an Apple `.metallib` for the Mali-G57, on a Linux computer and without the GPU.
Project Malum's translator turns Apple's shader format (AIR) into Mesa's NIR. Mesa's Panfrost compiler turns that
into G57 code. The results are in [docs/gpu-plan.md](../../docs/gpu-plan.md).

"ok" means that the compiler, with its internal checks on, produced machine code. It does not show that the code
draws the right picture. That needs the GPU.
A file with the AIR of one kernel (`llvm-as` output, named after the function) can be given instead of a `.metallib`.

## Running it

From the root of this repo, with ProjectMalum (`add7cab`) next to it, on arm64 Linux:

```sh
podman build -t astrocrisp-gpu gpu/shader-check

# Mesa 26.3.2 with Malum's Mali patches
mkdir -p build/mesa-src
curl -fO --output-dir build https://archive.mesa3d.org/mesa-26.3.2.tar.xz
echo "a517285df253e605b5f5cb3ed600c2b2d44540e32ce46aa118d244bec89b103d  build/mesa-26.3.2.tar.xz" | sha256sum -c
tar -xf build/mesa-26.3.2.tar.xz -C build/mesa-src --strip-components 1
(cd build/mesa-src && for p in ../../../ProjectMalum/drivers/experimental/mali-g610/metal/mesa-patches/*.patch ../../gpu/shader-check/mesa-{cache,fetch,primitive-id,far-spills,clip,tasks}.patch; do
  GIT_CEILING_DIRECTORIES="$(dirname "$PWD")" git apply -p1 < "$p"; done)
(cd build/mesa-src && for p in ../../gpu/macos/mesa-samples.patch ../../gpu/native/mesa/*.patch; do
  GIT_CEILING_DIRECTORIES="$(dirname "$PWD")" git apply -p1 < "$p"; done)

box() { podman run --rm --security-opt label=disable -v "$PWD:/a" -v "$PWD/build:/w" \
  -v "$PWD/../ProjectMalum:/malum:ro" -v "$PWD/gpu/shader-check:/src:ro" -w /w astrocrisp-gpu "$@"; }
box meson setup mesa-build mesa-src --wrap-mode=nodownload -Dbuildtype=debugoptimized -Dgallium-drivers=panfrost \
  -Dvulkan-drivers= -Dtools=panfrost -Dpanfrost-rust=false -Dllvm=enabled -Dplatforms= -Dglx=disabled -Degl=disabled \
  -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dvulkan-layers= -Dzstd=enabled \
  -Dlibunwind=disabled -Dlmsensors=disabled -Dvalgrind=disabled -Dbuild-tests=false -Dvideo-codecs=
box ninja -C mesa-build
box bash /src/build.sh

# Apple's shaders, from your own IPSW. 7-Zip reads the APFS image.
mkdir -p build/osimage
box python3 /src/get_os_image.py /a/downloads/UniversalMac_27.2.1_26B131_Restore.ipsw 141-12228-174.dmg.aea /w/osimage
SKY=System/Library/PrivateFrameworks/SkyLight.framework/Versions/A/Resources/SkyLightShaders.air64.metallib
QC=System/Library/Frameworks/QuartzCore.framework/Versions/A/Resources/default.metallib
7z x -obuild/osimage/shaders build/osimage/141-12228-174.dmg $SKY $QC

gpu/shader-check/run.sh skylight build/osimage/shaders/$SKY 40
gpu/shader-check/run.sh quartzcore build/osimage/shaders/$QC 40
```

The last argument is the number of function-constant sets to try besides "none set". 40 sets take about a minute
on eight cores. Each result is a line in `build/shader-check/NAME.tsv`: set, result, stage, function, detail.
