# Device test

Draws with Apple's window server shaders on the Astro's Mali-G57, under Debian, and checks every pixel.

The code is what macOS is to use later: Malum's translator for Apple's shaders, its render code for Mali
(`mali_gallium_*.c`), and Mesa's Panfrost compiler and driver for Valhall v9. `panfrost_bo.c` stands in for Malum's kernel
driver, with Linux's `panfrost` below it. `linux/` has the few macOS headers that code wants. The expected pixels are
calculated on the CPU in `device_test.c`, from what each shader does according to its disassembly.

Three changes to Malum's code, all made on copies by the build scripts:

- the compiler options are those for v9, not v10 (`../shader-check/mali.patch`)
- threads are combined in kernels with groups that are too large for the G57 (`../shader-check/combine_threads.c`)
- the table for `link_shader` in `mali_gallium_pipeline.c` has a slot for every stage that Mesa's check looks at

## Running it

First everything in [shader-check](../shader-check/README.md) up to Apple's shaders. Then, from the root of this repo:

```sh
box() { podman run --rm --security-opt label=disable -v "$PWD/build:/w" -v "$PWD/../ProjectMalum:/malum:ro" \
  -v "$PWD/gpu/shader-check:/src:ro" -v "$PWD/gpu/device-test:/test:ro" -w /w astrocrisp-gpu "$@"; }
box ninja -C mesa-build src/gallium/auxiliary/libgallium.a
box bash /test/build.sh
python3 gpu/device-test/functions.py build/osimage/shaders/$SKY build/device-test/air
```

Copy `build/device-test/run` and `build/device-test/air` to the Astro, and run `run/run.sh $PWD/air` there. `PICTURES=1`
writes what was drawn as `.ppm` files into `air/`. The `.air` files are Apple's and stay out of the repo.
