# The native driver

The GPU driver that will take the place of today's Metal plug-in ([design](../../docs/gpu-driver-design.md)): Metal's calls become the Mali-G57's own jobs and
descriptors, without OpenGL's model or the Raspberry Pi's in between. This is its lower half: shaders, compute jobs, draws and render passes, tried on the Astro under Debian ([results](../../docs/gpu-driver-design.md#results-of-step-2)).
Metal's side is in [../plugin](../plugin), the kernel's in [../../kext/g57](../../kext/g57). The desktop doesn't use it yet.

| File | |
|---|---|
| `air2nir.patch` | Today's translator from Apple's AIR to Mesa's NIR, with pointers that are the GPU's addresses, and textures and samplers that are handles |
| `mali_bindings.c` | Where a shader finds its buffers, textures, samplers and system values: a table of words. What a shader uses goes into registers that the hardware loads, the rest into memory |
| `mali_compile.c` | From AIR to the GPU's code. Vertex and fragment functions are made for each other, and blending that the hardware lacks goes into the fragment function |
| `imageblock.patch` | Tile functions, with those handles |
| `mali_jobs.c` | Textures, samplers, programs, stacks and compute jobs as the hardware wants them |
| `mali_draw.c` | Pipelines and draws: attributes, blending, depth, stencil, counting |
| `mali_pass.c` | Render passes: loading, clearing, storing and resolving targets |

`mali_jobs.c`, `mali_draw.c` and `mali_pass.c` know neither Metal nor the kernel: they get memory from a function and give back the address of a chain of jobs.
There are separate functions for what the GPU only reads (descriptors, tables), which can then be read-only for it, for its code, and for what it writes (job headers, the tiler's state).
A render pass comes back as one `struct mali_work`: the chain for vertices and tiler, the fragment chain, and the heap. The fragment chain can have several jobs, for resolves.

## Tests

`build.sh`, then `test/build.sh`, in the container of `../shader-check`. Each test is built for Debian on the Astro, and with `fake_panfrost.c` in the
place of the kernel. That one runs nothing, but the job check sees every job, and `jobs.c` looks whether each descriptor is in the right kind of memory.

The tests know the kernel by `kernel.h` only. Behind it is `panfrost.c` (Linux), or `g57_kernel.c` for [our own driver](../../kext/g57) in macOS. With the whole checkout at
`/ac` in the container, `test/build.sh` also builds the latter for Linux, in `fake_g57`, with `fake_g57.cpp` in the place of IOKit and the driver.

- `native_questions`: what the design supposes about the hardware, one question at a time. `handles` comes first: the model of the bindings stands on it.
- `native_cases`: the kernels, fragment and vertex functions of `../shader-test`, compared with a processor's results. `-t`: textures in tiles.
- `native_draw FOLDER`: rectangles with a texture that the GPU finds in an argument buffer behind another one, checked pixel by pixel. Also instances, indices,
  scissor, a kernel that fills in a draw, and the order of draws.
- `native_states FOLDER`: blending, alpha to coverage and to one, depth, stencil, 4 samples, resolves, attributes, interpolation, clipping and counting, with every sample checked.
- `native_windows FOLDER`: the window server's own shaders, 65,536 draws in a pass, and the time a draw takes. The functions are Apple's and not in the repository
  (`../device-test/functions.py` takes them out of macOS).

- `native_long FOLDER [stops|endless]`: shaders that run for long while another program wants the GPU, and shaders without an end. `STOPS=n`: stops in the middle of jobs.

- `kernel_test [NAME...]`: our kernel driver from a program's side, without Mesa: memory, rights, limits, order, faults, priorities, many programs, and programs that die.
  `FAKE_BUG=1` to `10` makes a mistake in the fake driver, which the test has to find.

`ONLY=linear` or `ONLY=tiles` runs half of a test. For times on the Astro set `JOB_CHECK=0`: the check takes 1.5 to 2.5 ms a draw there.

```sh
NO_GPU=1 JOB_CHECK=2 fake/native_draw run     # on the computer
./run.sh native_questions handles             # on the Astro, in the folder run
```

Under Debian all memory is below 4 GB, so addresses above that are tried in macOS only: `HIGH=1` to `4`, see `test/g57_kernel.c`, which also has `CACHED=1` and `READ_ONLY=0`.

For macOS, after the steps of [gpu/macos](../macos/README.md):

```sh
gpu/macos/run_box.sh bash /ac/gpu/native/test/build_mac.sh
python3 gpu/native/test/link_mac.py           # build/native/mac/run
```
