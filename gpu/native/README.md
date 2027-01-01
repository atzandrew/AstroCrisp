# The native driver

The GPU driver that will take the place of today's Metal plug-in ([design](../../docs/gpu-driver-design.md)): Metal's calls become the Mali-G57's own jobs and
descriptors, without OpenGL's model or the Raspberry Pi's in between. This is step 1, the base: shaders and jobs, tried on the Astro under Debian ([results](../../docs/gpu-driver-design.md#questions-for-step-1-answered)).
Metal isn't here yet, and macOS doesn't use it.

| File | |
|---|---|
| `air2nir.patch` | Today's translator from Apple's AIR to Mesa's NIR, with pointers that are the GPU's addresses, and textures and samplers that are handles |
| `mali_bindings.c` | Where a shader finds its buffers, textures, samplers and system values: a table of words. What a shader uses goes into registers that the hardware loads, the rest into memory |
| `mali_compile.c` | From AIR to the GPU's code. The fragment function reads its inputs from where the vertex function put them |
| `imageblock.patch` | Tile functions, with those handles |
| `mali_jobs.c` | Textures, samplers, programs, stacks and compute jobs as the hardware wants them |
| `mali_draw.c` | Draws and render passes. So far: color targets with clear and store, no blending, depth, samples or loading |

`mali_jobs.c` and `mali_draw.c` know neither Metal nor the kernel: they get memory from a function and give back the address of a chain of jobs.

## Tests

`build.sh`, then `test/build.sh`, in the container of `../shader-check`. Each test is built twice, for Debian on the Astro and with `fake_panfrost.c` in the
place of the kernel. That one runs nothing, but the job check sees every job.

- `native_questions`: what the design supposes about the hardware, one question at a time. `handles` comes first: the model of the bindings stands on it.
- `native_cases`: the kernels of `../shader-test`, compared with a processor's results. `-t`: textures in tiles.
- `native_draw FOLDER`: rectangles with a texture that the GPU finds in an argument buffer behind another one, checked pixel by pixel. Also instances, indices,
  scissor, a kernel that fills in a draw, and the order of draws.

```sh
NO_GPU=1 JOB_CHECK=2 fake/native_draw run     # on the computer
./run.sh native_questions handles             # on the Astro, in the folder run
```

Under Debian all memory is below 4 GB, so addresses above that are tried in macOS only.
