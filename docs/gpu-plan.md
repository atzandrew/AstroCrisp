# GPU plan

The goal is Metal on the Astro's Mali-G57 MC4, enough for macOS to draw its desktop. The work can start before
macOS boots on the device. Apple's window server shaders draw correctly on the Astro's GPU under Debian (step 2).
macOS itself does not use the GPU yet.

## What exists

Malum has an experimental Metal driver for the Mali-G610 in RK3588 boards. The G610 is Valhall v10; the G57 is
Valhall v9. The shader cores are close relatives. The way work reaches the GPU is different.

| Layer | In Malum | For the G57 |
|---|---|---|
| Metal plug-in | Yes, shared with its Raspberry Pi driver | Expected to carry over |
| Apple's shader format to Mesa's NIR | `air2nir.c`, `mali_air_nir.c` | Carries over, with one line changed (tested, step 1) |
| Shader compiler | Mesa Panfrost | Supports v9 already |
| Building command buffers | Mesa Panfrost through Gallium | Mesa supports v9; Malum's code around it needs v9 paths |
| Kernel driver | Written for CSF, the G610's firmware-run queues | New: the G57 has a job manager and no such firmware |
| Power, clocks, interrupts | RK3588 | New: MT6873 |
| Showing the picture | RK3588 display | New, and needed before anything is visible |

Linux drives the G57 with `panfrost`, which already works on the Astro, so a reference is at hand. Check the licence
of each file before taking code from it: GPL code cannot go into an MIT driver.

## Steps

### 1. Compile Apple's desktop shaders for the G57 (done, 2026-12-30)

[gpu/shader-check](../gpu/shader-check/README.md) takes the shaders from macOS 27.2.1 (`26B131`) through Malum's
translator and Mesa 26.3.2's compiler, for GPU ID 0x9093 as the Astro reports.

| Library | Used by | Functions | Compiled with no constants set | With 41 sets of constants |
|---|---|---|---|---|
| `SkyLightShaders.air64` | WindowServer | 33 | 33 | 1,353 of 1,353 |
| `default` (its AIR part) | QuartzCore (Core Animation) | 240 | 240 | 9,816 of 9,840 |

Function constants are options that macOS sets when it builds a pipeline. With none set, much of a shader can
drop out, so each function was also compiled with 40 other sets: all true, and 39 mixes of 0 and 1. macOS may use
values that these do not cover, and may never use some of them.

- The 24 failures are one gap in the translator, `unsupported constant of type ptr addrspace(1)`. It affects
  `fixed_frag_lph_cph`, `fixed_frag_lph_cpf` and `fixed_frag_lpf_cpf`, in 8 of the 41 sets.
- Some QuartzCore variants are very large: up to 270 KB of code, and 105 of them need stack memory. They may be slow.
- Compiling is not drawing. Whether the results are right is step 2.

### 2. Run them on the Astro under Debian (done, 2026-12-30)

[gpu/device-test](../gpu/device-test/README.md) runs Malum's render code for macOS on Linux's `panfrost`, with Apple's
shaders from `SkyLightShaders.air64`. Every pixel is compared with a calculation on the CPU.

| Case | Shaders | Result |
|---|---|---|
| Colours, also blended | `SimpleColorVertex`, `SimpleColorFragment` | right |
| Texture, same size and enlarged | `SimpleVertex`, `SimpleTextureFragment` | right |
| Tint, group fade, grayscale | `SimpleTextureTintFragment`, `GroupFadeTextureFragment`, `SimpleGrayscale` | right |
| Reading the target while drawing on it | `InPlaceSover`, `InPlaceAlphaUnpremultiply` | right |
| A window: plain, with five effects on, warped | `UberCompositeVertex`, `UberCompositeFragment` | right |
| Compute | Malum's own function for filling a buffer | right |

"Right" means that no channel of any pixel is off by more than 1 of 255. A frame of the panel's size takes 1.3 ms from start
to finish. That is one rectangle on an idle system, not a desktop.

Not tried on the GPU: blurs, shadows, colour correction, noise, YCbCr, and all of QuartzCore's shaders.

### 3. Write the job-manager core

The part of the kernel driver that does not depend on macOS: page tables, job slots, interrupts, faults and
resets. Test it on a computer against a model of the registers, as Malum does for the G610.

### 4. Record how the GPU is powered up

Clocks, rails, power domains and their order, from the working Linux driver. The GPU's supply is a PMIC rail, and
the first macOS boots leave the PMIC alone, so this is a record only.

## Later

- The Metal plug-in has to be built on macOS with Xcode, on an Apple silicon Mac.
- The kernel driver needs macOS running on the Astro with interrupts and memory mapping working, which is after
  stage 4 of the [first boot plan](first-boot-plan.md).
