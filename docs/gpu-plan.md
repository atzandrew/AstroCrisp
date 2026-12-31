# GPU plan

The goal is Metal on the Astro's Mali-G57 MC4, enough for macOS to draw its desktop. The work can start before
macOS boots on the device. Apple's window server shaders draw correctly on the Astro's GPU under Debian (step 2).
In macOS, our kernel driver starts the GPU and has run a first job (steps 3 and 4). Nothing draws with it yet.

## What exists

Malum has an experimental Metal driver for the Mali-G610 in RK3588 boards. The G610 is Valhall v10; the G57 is
Valhall v9. The shader cores are close relatives. The way work reaches the GPU is different.

| Layer | In Malum | For the G57 |
|---|---|---|
| Metal plug-in | For the Pi; for the Mali in an open pull request | Works for Recovery's screen ([gpu/metal](../gpu/metal/README.md)) |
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
- **Large groups of threads.** The G57 runs at most 512 threads in a group, and 256 if a kernel needs many registers. Apple's GPUs and the
  G610 run 1024, and Core Animation's glass (`backdrop_capture_compute_tile_*`) has 32x32. Malum has a pass for the same on the Pi, which lets
  each of 256 threads do the work of several. `gpu/shader-check/combine_threads.c` uses it, only for kernels that do not fit. All 54 kernels of
  QuartzCore compile this way with groups of 32x32. In macOS the errors are gone; no test has compared the pixels.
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

### 3. Write the kernel driver (done for programs, 2026-12-30)

[`kext/gpu_hw.hpp`](../kext/gpu_hw.hpp) has the registers and [`kext/gpu_jobs.hpp`](../kext/gpu_jobs.hpp) decides whose job runs.
Neither needs macOS, and `kext/gpu_test.cpp` tests both against a model. `kext/astro_jobs.cpp` connects them to Malum's service,
buffers and page tables for the G610, which are otherwise unchanged. It is on with `pack.py --extra-args astro_gpu=1`.

[gpu/macos](../gpu/macos/README.md) is the program that uses it. In macOS on the Astro:

| Test | Result |
|---|---|
| 1,000 jobs, on both slots | all right, 0.52 ms each on average with everything around them |
| A job that writes where there is no memory | reported to its program, GPU reset, later jobs run |
| The 15 drawings of step 2 | all right, no channel off by more than 1 |
| Three programs at once, one with the failing job | all 30 drawings of the other two right |
| One rectangle of the panel's size | 7.1 ms from start to finish. It was 1.3 ms under Debian; the cause is not known |
| A moving picture on the panel, 7 things on it | 273 pictures in 15 s; 5.5 ms each until the GPU is done |

So about 18 pictures a second reach the panel, and the GPU is not what limits that. The display driver copies every picture
(52 ms for the first one), which is the first thing to look at.

Not tried: a job that never ends (only in the model), and programs that are killed in the middle of a job.

### 4. Record how the GPU is powered up

Clocks, rails, power domains and their order, from the working Linux driver. The GPU's supply is a PMIC rail, and
the first macOS boots leave the PMIC alone, so this is a record only.

**Not needed for now (2026-12-30).** Our Linux never switches the GPU off, also when idle: supply 0.5625 V, clock 358 MHz, MFG0 to
MFG6 on. `boot/stage2.sh` also keeps the driver awake until kexec, and macOS takes the GPU over like that. The driver reads the
power controller's status (`0x1000616c` and `0x10006170`, bits 2 to 8) before it touches the GPU. It changes no voltage, clock or
domain, so the GPU keeps the speed that Linux gave it. That was 358 MHz, the lowest of Linux's steps; the highest is 748 MHz.

**564 MHz since 2026-12-30.** `boot/stage2.sh` has Linux's driver set it, with its voltage of 0.625 V, right before kexec. In Debian, with the GPU
and five cores busy at macOS's speeds, the hottest sensor stayed at 56 degrees for four minutes, and 39 of 39 pictures were right to the
bit. In macOS a window that is moved went from 19 pictures a second to about 30, at 2340 x 1080. A picture takes about 11 ms of the GPU's time
now, and 28 before. The rest is waiting: macOS begins the next picture only when the last one is on the panel.

**The rims are not explained yet, 2026-12-31.** The user sees clean text in the boot loader's logo and warning, and the harsh look from the moment Linux's
display driver starts, so the paragraph below, which blames the panel's chip, is a guess that does not fit. The display controller's registers were read on the
Astro in both states. What our driver changes: brightness 512 of 1023 where the boot loader sets full; the curve for the greys; CCORR and DITHER0 on where the
boot loader bypasses them (DITHER0 is set up for 10 bits, as the panel driver does not declare 8); the timing of the DSI link; the overlay's layers. Tried: DITHER0
as it is, for 8 bits, and bypassed, on one picture; the user saw no fix in any. An older test in Linux (astro-linux618, `docs/desktop.md`, 2026-11-26) points to
the brightness: at 1023 the user saw a more accurate pattern and less blurred text than at 512. Not tried: full brightness from the takeover on, and the same picture in
the boot loader's state with our changes added one by one.

**The panel's light rims, 2026-12-30.** Dark shapes on grey have a light rim above and below them, about 30 % brighter and three pixels wide in a
photo, and hardly any at their sides. So something sharpens along the panel's rows, probably its driver chip (SH8802B, no public manual). The curve
for the greys (`boot/screen.h`) makes it much weaker. Softening the picture in the last draw against the rest was tried and dropped: what
hid the rim of a large square (four neighbours on each side, 5 % each) made text look bold, a softening light enough for text could
not be told from none, and the strong one took 5 ms of the GPU's time for each picture.

Interrupts, from Linux's device tree: SPI 365 (job), 364 (MMU), 363 (GPU), all level, active high.

## Later

- The pictures for the panel: the GPU should turn them and convert their colours, instead of the CPU. **Done** (`gpu/metal/present.c`,
  `kext/astro_display.cpp`): about 37 pictures a second on the Astro, before it was one or two. The CPU still copies a picture when the plug-in
  does not take it in time, which was seen on one core.
