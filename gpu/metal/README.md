# The Metal plug-in

macOS's window server draws only through Metal, and Metal needs a plug-in for the GPU. Without one there is no desktop. This directory
makes `MalumMaliMetal`, the plug-in for the Astro's Mali-G57.

Little of it is ours:

- **The plug-in** is Project Malum's for the Raspberry Pi 5 (`drivers/v3d71/metal`, MIT). `compile.sh` takes it from the Malum checkout.
- **Its Mali side** (`pr107/`) is by kuudori, from Malum's open pull request #107 (commit `26dde21`, MIT), written for the Mali-G610 of the
  RK3588. The files are here because the pull request is not merged.
- **The drawing** is done by Mesa's panfrost with Malum's Gallium code, as in `../macos`.
- **Ours** are `backend.c`, which turns the plug-in's calls to the Pi's kernel driver into calls to the Mali's, and the build for Linux.

| File | |
|---|---|
| `compile.sh` | takes Malum's plug-in, applies the pull request, and compiles it |
| `backend.c` | buffers and questions about the GPU, for `../../kext/astro_jobs.cpp` |
| `applications.patch` | what applications need beyond the desktop: true answers about the GPU's features and limits, argument buffers, checked accesses, log lines when no device can be opened |
| `present.c` | draws the desktop's pictures into the panel's memory with the GPU, turned by 90 degrees. |
| `link.py` | links and signs `build/metal/MalumMaliMetal` and writes its `Info.plist` |
| `pack_recovery.sh` | Recovery with the plug-in, for the Astro |
| `malum_programs.h`, `not_merged.h` | names and numbers that the pull request expects |

Build `../macos` first, then run `compile.sh` and `link.py`. macOS looks for the bundle `MalumMaliMetal.bundle` in
`/System/Library/Extensions`.

In Recovery that directory has to be a RAM disk of its own, and only after Recovery has mounted `/System/Volumes/Data`: just before that, its
start script takes away every RAM disk there is.
