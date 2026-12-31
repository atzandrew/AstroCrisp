# Device test

Draws with Apple's window server shaders on the Astro's Mali-G57, under Debian, and checks every pixel.

The code is what macOS is to use later: Malum's translator for Apple's shaders, its render code for Mali
(`mali_gallium_*.c`), and Mesa's Panfrost compiler and driver for Valhall v9. `panfrost_bo.c` stands in for Malum's kernel
driver, with Linux's `panfrost` below it. `linux/` has the few macOS headers that code wants. The expected pixels are
calculated on the CPU in `device_test.c`, from what each shader does according to its disassembly.

Six changes to Malum's code, all made on copies by the build scripts:

- the compiler options are those for v9, not v10 (`../shader-check/mali.patch`)
- threads are combined in kernels with groups that are too large for the G57 (`../shader-check/combine_threads.c`)
- barriers that some threads of a group never come to, because they have ended, are moved to where all of them pass
  (`../shader-check/meet_at_barriers.c`)
- `[[position]]` is the middle of the pixel; Panfrost gives its corner (`../shader-check/mali.patch`)
- a second draw from the same vertex buffer has its vertices (`../shader-check/vertex-buffers.patch`)
- the table for `link_shader` in `mali_gallium_pipeline.c` has a slot for every stage that Mesa's check looks at

## Running it

First everything in [shader-check](../shader-check/README.md) up to Apple's shaders. Then, from the root of this repo:

```sh
box() { podman run --rm --security-opt label=disable -v "$PWD/build:/w" -v "$PWD/../ProjectMalum:/malum:ro" \
  -v "$PWD/gpu/shader-check:/src:ro" -v "$PWD/gpu/device-test:/test:ro" \
  -v "$PWD/gpu/shader-test:/st:ro" -v "$PWD/gpu/metal:/metal:ro" -v "$PWD/boot:/boot:ro" -w /w astrocrisp-gpu "$@"; }
box ninja -C mesa-build src/gallium/auxiliary/libgallium.a
box bash /test/build.sh
python3 gpu/device-test/functions.py build/osimage/shaders/$SKY build/device-test/air
```

Copy `build/device-test/run` and `build/device-test/air` to the Astro, and run `run/run.sh $PWD/air` there. `PICTURES=1`
writes what was drawn as `.ppm` files into `air/`. The `.air` files are Apple's and stay out of the repo.

`samples_test` is a second program (`PROGRAM=samples_test run/run.sh $PWD/run/samples`). It draws with 4 samples per pixel
and with depth and stencil in one texture, with shaders of its own (`samples/*.ll`), and checks every sample, the
resolved pixels, the depth, the stencil, and the linear filtering of float formats.
It also checks `[[primitive_id]]`, `[[clip_distance]]`, a triangle as lines, and what a kernel writes to R8 and A8. The A8 check fails: the
G57 does not store the alpha there yet. The right one for `[[clip_distance]]` has not run on the GPU.

`present_test` is a third one (`PROGRAM=present_test run/run.sh`). It runs `../metal/present.c`, which draws the desktop's
picture onto the panel, with a picture in which every pixel says where it is from, and counts those that are wrong,
missing or doubled on the panel. `PRESENT=/metal/present.c` before `build.sh` names another version of that file.
