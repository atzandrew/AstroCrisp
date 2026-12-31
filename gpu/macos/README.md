# The GPU from a macOS program

`gpu.c` is a macOS program that uses the Astro's Mali-G57 through our kernel driver ([kext/](../../kext)). All of it is built
on Linux, without a Mac and without Apple's SDK.

| Command | What it does |
|---|---|
| `gpu jobs` | Single jobs without Mesa: 1,001 that must work, one that must fail, and the way back after that |
| `gpu draw` | The [device test](../device-test/README.md): Apple's window server shaders, every pixel checked |
| `gpu show 10` | A moving picture on the panel for ten seconds, drawn into IOSurfaces |

From top to bottom:

1. Malum's translator and render code (`air2nir`, `mali_gallium_*.c`), with the changes of the device test
2. Mesa's Panfrost driver, for macOS (Malum's patches and `mesa.patch`)
3. `panfrost_calls.c`: Mesa's calls to Linux's `panfrost`, translated to Malum's `drm` layer for `panthor`, which is unchanged
4. Malum's service, buffers and address spaces in the kernel, unchanged but for the GPU's name
5. [`kext/astro_jobs.cpp`](../../kext/astro_jobs.cpp) and [`gpu_jobs.hpp`](../../kext/gpu_jobs.hpp): the job slots, instead of the G610's firmware

## Building

After [shader-check](../shader-check/README.md) and the `functions.py` step of the device test, from the root of this repo.
`setup.sh` needs Nix, for zig, which brings a C library for macOS.

```sh
gpu/macos/setup.sh
gpu/macos/run_box.sh bash /mac/build_llvm.sh
gpu/macos/run_box.sh bash /mac/build_mesa.sh
gpu/macos/run_box.sh bash /mac/build.sh
python3 gpu/macos/link.py                      # build/macos/gpu
python3 boot/pack.py --machine astro --extra-args astro_gpu=1 --program build/macos/gpu --script 'mount_tmpfs /mnt1' \
    --script 'dd if=/dev/disk0s2 of=/mnt1/gpu bs=64k' --script 'chmod +x /mnt1/gpu' --script '/mnt1/gpu draw'
```

The program contains Apple's shader functions, so it stays out of the repo like everything in `build/`.

## Limits

- One job at a time on the whole GPU. It could run pixels and vertices side by side.
- The tiler's memory grows 2 MB at a time, up to 128 MB, when a job runs into a missing page, as with Linux (kext/astro_heap.cpp). A program can have one such heap.
- After a failed job the GPU is reset. Only the program whose job failed notices.
