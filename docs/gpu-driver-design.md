# A native GPU driver: design

**Status: agreed in outline, 2026-12-31. Steps 0 to 3 are done; the kernel driver is in [kext/g57](../kext/g57).** What runs today is described in [gpu-plan.md](gpu-plan.md) and
[gpu/metal](../gpu/metal/README.md).

This is the second version. Five studies of the G57 went into it (kernel side, command building, bindings, compiler, memory). They read Mesa, Linux, Arm's
kernel driver and our own earlier measurements; none of them ran anything on the GPU. So the text keeps three things apart:

- *measured*: a number from this GPU, mostly under Linux or Android at 748 MHz. macOS runs at 564 MHz, so the ratios carry over and the milliseconds do not;
- plain statements: read in a source, not tried by us;
- ***to prove***: an expectation. The step that settles it is named.

## Goal

A Metal driver made for the Mali-G57 (Valhall v9, revision r0p0, four cores, job manager), as a GPU maker would build it: Metal's objects become the GPU's
jobs directly, and one kernel driver of our own runs them.

```
Now:   Metal > the Pi's plug-in > Gallium > calls of panfrost > calls of panthor > Malum's G610 service > job slots
Then:  Metal > our plug-in > our kernel driver > job slots
```

Not goals: other GPUs, a Vulkan or OpenGL driver, and passing for an Apple GPU.

### Decided

1. **One answer for every program**, and only what is true, also if WebGL goes away for a while and the window server's blur gets slower.
2. **Step 0 goes into today's driver now.** It stays in the new one.
3. **The old plug-in gets no new features** once step 1 has passed. Only faults are repaired there.

### Why not go on with what there is

- The plug-in was written for the Pi's GPU. About 35 of its functions are stand-ins on the Mali (`backend.c`), and it carries a compositor for the Pi.
- `panfrost_calls.c` makes a job manager look like firmware queues. The job's slot travels in a field named `latest_flush`.
- A connection can send one stream at a time, and the call lasts until the GPU is done. Priorities reach the kernel and are ignored there.
- All drawing of a program goes through one Gallium context with a lock, while Metal lets several threads encode at once.
- Argument buffers are read by the CPU at encoding time. Metal means the GPU to read them.

## What is kept, ported and new

| Part | Source |
|---|---|
| Registers, start, stop, faults, page tables, power, clocks, heat | Kept: `kext/gpu_hw.hpp`, `gpu_tables.hpp`, `gpu_power.hpp`, `astro_gpu_power.cpp`, `astro_thermal.cpp` |
| Address space registers | Our own copy for the G57; `gpu_hw.hpp` includes Malum's for the G610 today |
| Kernel service, buffers, queues, fences | New |
| Shaders: AIR to NIR | `air2nir.c` with a patch: a new model for pointers, about 1,000 to 1,300 of its 6,900 lines. The rest stays |
| Shaders: where bindings lie | New: `mali_bindings.c` |
| Shaders: NIR to Mali code | Kept: the compiler of **Mesa 26.3.2** with our patches for v9 |
| Descriptor formats, texture layouts, format tables | Kept: Mesa's `src/panfrost/genxml` and `lib` |
| Command building: draws, tiler, render passes, queries | New for Metal. Mesa's PanVK (`vulkan/jm`) is the reference, with our own fixes for v9 |
| Metal's objects and encoders | New |
| Tests, profiler, build for Linux | Kept: `gpu/metal-test`, `device-test`, `shader-test`, `profile` |

Mesa's compiler is a library in the driver. Gallium, the Vulkan runtime and `libdrm`'s calls are not used in the end. Mesa's files are MIT, and each file's
licence is checked before anything is copied from it. Linux's `panfrost` and Arm's kernel driver are GPL: facts only, no code.

**Which Mesa.** Our compiler fixes for v9 exist only in our PanVK tree, which is another version with another interface. The base is 26.3.2, a release with fixes
that the other lacks. Ported onto it, in this order: FP32 subnormals flushed, weak early kill, 64-bit shifts by a constant, stores in vertex functions, tight
varyings, handle pairs in FAU. The shifts matter more than before, since shaders now compute with real addresses. Switches read from the environment are
decided and removed: one left set would put wrong code into the cache.

## Kernel driver

### Rules

1. The interface is the G57's own. No firmware, no streams, no fields with a second meaning.
2. A program can only reach its own memory. The kernel does not read job descriptors: they hold GPU addresses, and those go through the program's page tables.
3. No call waits for the GPU, except the one whose purpose is to wait.
4. Rights come from what a connection is allowed to do, decided once when it opens, and not from names in the middle of the code.

### Calls

| Group | Calls |
|---|---|
| Device | `get_info`: registers that describe the GPU, limits, version of the interface |
| Memory | `create`, `create` from an IOSurface, `free`, `purge`, and a tiler heap as an object of its own. Memory keeps its address until it is freed, and the CPU's caches are part of a submission |
| Queues | `create` with a priority |
| Work | `submit`, `wait` |
| Timelines | `create`, `signal`; to share them between programs comes with step 4 |
| Display | `wait_swap`, `begin_picture`, `end_picture`, only for the window server. Not before step 5 |
| Measuring | `counters`: the GPU's own counters, only for root, since they show what other programs do |

The plug-in chooses the GPU addresses, as with PanVK. How memory is mapped for the GPU:

| Memory | GPU may |
|---|---|
| Shader code | read, execute |
| Descriptor tables, FAU, attribute tables | read. With plain addresses a wrong pointer in a shader could overwrite them otherwise |
| Job chains, tiler memory, stacks | read, write. The GPU writes its progress into the job headers, so a chain is good for one run unless it is reset |
| Address 0 and a wide range above it | nothing, so that a null pointer with an offset faults |

A **submission** is a list of these, in order:

- **passes**: the chain of vertices and tiler, the fragment job, and the number of the tiler heap they use. They are one unit, see below;
- **compute chains**;
- for each, the earlier ones it has to wait for;

and for the whole submission:

- timeline points to wait for and to signal;
- the IOSurfaces it reads and writes;
- two lists of memory ranges for the CPU's caches: what the GPU reads, and what it writes.

`submit` checks it, puts it into the queue and returns. A **timeline** is a number that only grows. Its value lies in a page that the program can read,
so a finished job costs no call. Who has to sleep uses `wait`, and the plug-in has a thread that waits like that for Metal's completion handlers. Timelines carry
`MTLEvent`, `MTLSharedEvent` and the order between queues.

### Surfaces shared between programs

The kernel keeps the last writer and the readers of each IOSurface, as timeline points. A submission that reads a surface waits for its writer, also if
that is another program. The order is made when a submission's own points are reached: one that still waits for something else holds no surface back. IOSurface
itself is told about writers as well, through its use count and its fences, for programs that lock a surface for the CPU. So the window server never shows half a picture, and no program has to wait on a CPU for another one.

### Job slots

Slot 0 takes fragment jobs, slot 1 vertices, tiler and compute. Slot 2 is for a second group of cores, which the G57 here does not have.

- **A tiler heap belongs to a pass from the start of its vertex chain to the end of its fragment job.** Two vertex chains in a row with one heap destroy the first
  one's bins. The kernel enforces that a heap is in one pass at a time.
- Each slot has registers for the *next* chain. Filling them while one runs saves the gap between two jobs. On slot 0 that is always possible, on slot 1 only for
  compute or a pass with another heap. Step 3 runs one chain at a time and has the rest ready; filling them comes with step 5, when the gain can be measured.
- Two chains on a slot need three things: the *chain flag*, opposite for each job, so that a stop cannot hit the job after the one that was meant; reading
  `JS_STATE` after each clear, since one interrupt may stand for two jobs; and taking the next chain back when the first has failed.
- An address space is taken from a program only when none of its jobs is on a slot or in the next registers: a use count for each space.

### Scheduling

- One scheduler thread. The job interrupt wakes it, and it starts what is ready.
- Three priorities: the window server, normal, background. The highest goes first; a waiting job rises with time, so that none starves.
- **Interrupting a long job.** The soft stop lets a chain be continued later. It is how Arm's own driver gives way to a higher priority on this GPU, and none of the
  known faults of soft stop is listed for it. It can take up to four tasks of a long compute job until it stops. Stopped and continued more than
  10,000 times each in step 3, without a wrong value; [a large vertex job is slow to stop](#results-of-step-3).
- **Pixels beside vertices.** Slots 0 and 1 can run together, and Arm's driver allows it. *Measured* gain: 15 % in one replay, about 0 to 3 % in most programs, and
  some became slower; our traces of the desktop allow 12 to 14 % at best. It hung the GPU twice under Linux. That was two events with an unknown cause, possibly
  a lost page fault in Linux's driver and not the hardware. It needs a second heap and a second stack area for each program. The submission format has the heap's
  number from the first day; the rest is a change of the scheduler, made last.

### Memory

- Page tables and tiler memory grow when needed, as now (`gpu_tables.hpp`, `astro_heap.cpp`). Unused tiler memory is given back when no chain uses the heap.
- Limits for each program and for all together stay. A program that reaches its limit gets an error from Metal, and the others go on.
- Freed memory and table entries are reused only after the newest submission at that time has finished. With argument buffers the driver cannot know which
  submission read them. `free` does not wait: the kernel holds the memory until then.
- New pages need only their range of the address tables flushed. Today every change flushes everything.
- **Thread stacks** are counted by the highest core number, and ours are 0, 2, 16 and 18: 19 areas and not 4. At 1,024 threads that is 304 KB for each 16 bytes of
  stack. *Measured* (step 1): only the areas of cores 0, 2, 16 and 18 are ever written. So all 19 get addresses and four get memory, which saves 79 %.
- **Threadgroup memory** is counted the same way: 32 KB for a group of one thread would ask for 608 MB. The driver sets a limit and lets fewer groups run at once.
- `setPurgeableState` does something: a volatile buffer leaves the GPU's tables, then macOS may take it. Today the answer is always "kept".

### CPU caches

The GPU does not see the CPU's caches. Shared buffers are cached for the CPU, so the kernel does this for each submission:

| The GPU | Before the job | After it |
|---|---|---|
| reads the range | clean | |
| **writes** the range | **clean**: an old line written back later would destroy the result | **invalidate, before the timeline is raised**. Otherwise a program sees "done" and reads old bytes |

- Buffers with `MTLCPUCacheModeWriteCombined` need neither. The driver's own descriptors and chains are such memory, and are never read back.
- Pieces of one allocation start and end at 64 bytes, a line of the cache; what a program gets from a heap at 128.
- A known limit: if the CPU and the GPU write different bytes of the *same line* of a shared buffer at the same time, one of the two is lost. Only write-combined
  memory avoids that, and it is slow to read. Shared stays cached.
- *Measured* in today's driver: cleaning takes 0.3 to 0.4 % as long as the GPU's work, so it is not worth tricks. The GPU's own flushes at the start and end of a job:
  all variants within 1 %.

### Faults

| Event | What happens |
|---|---|
| Page fault in the tiler's range | Memory is added, the tables are cleaned, the fault bit is cleared, then the range is locked and flushed, in this order. Also if the page is there already: a second fault could be lost otherwise |
| The tiler's range is full | Its own error, "too much geometry in one pass" |
| Any other page fault | The program's jobs are stopped and its address space is closed. The command buffer ends with an error, the address goes to the log. **The GPU is not restarted**, so others notice nothing |
| A bus fault (status `0x48`) | As above, and the GPU starts again before the next job (TTRX-3076) |
| A heap can't grow within 100 ms | The pass ends with "no memory" |
| A job that takes too long: 2 s while the window server waits for it, otherwise 5 s of GPU time, added up over all its turns | Soft stop, then hard stop, then the GPU starts again; the submission ends with an error |
| An innocent job during a restart | Soft stop. What stopped is continued afterwards, since its progress is in its headers. Only a job that does not stop fails |
| Soft reset without an answer | Hard reset |
| Hard reset without an answer | Power off and on, then no GPU any more, said once in the log |

### Known faults of the hardware (r0p0)

| Erratum | What it wants | State |
|---|---|---|
| TTRX-2968, 3162 | `0xf04` bit 29 after each reset | Done, step 0 |
| TTRX-3076 | A reset after a bus fault | Holds today, as every failure restarts the GPU. Has to stay when that changes |
| TTRX-3485 | A dummy job after each power-on: a fragment job over 128 tiles that writes nothing. Arm's driver does not start without it | Missing. We build our own from Mesa's formats; Arm's file is not shipped, as no licence for it was found |
| TTRX-921 | The L2 cleaned before the cores go off | Hidden today by the flush at the end of each job |
| GPU2017-1336 | The L2 is not switched off at full clock. Arm never switches it off by itself: caches cleaned, then the whole domain | Missing. `astro_gpurest=1` breaks it |

### Power

The driver owns the GPU's domains and clock, as now. Off after 50 ms without work becomes the default **only when the last three errata above are handled**, and it has
run together with the USB driver. Until then `astro_gpurest=1` stays off. The supply's voltage is set by Linux before macOS starts, and limits the clock to
564 MHz. Changing it means writing to the PMIC, which needs its own decision.

## Metal plug-in

### Shape

One bundle, written in Objective-C for Metal's objects and C for the rest. Three parts that know only the one below:

1. **Objects and encoders:** Metal's protocols, checks, errors, lifetimes.
2. **Command building:** draws, passes, dispatches, copies, into memory of the command buffer. No Objective-C, no macOS: it also runs under Debian.
3. **Kernel access:** the calls above. Under Debian this part is `panfrost`'s own interface instead.

The second part is what makes tests under Debian possible, where a fault costs seconds and not a restart of macOS.

### From Metal to jobs

| Metal | G57 |
|---|---|
| `MTLCommandQueue` | A kernel queue |
| `MTLCommandBuffer` | One submission, or several if it is long. Its memory comes from a pool and goes back at its end |
| Encoder | Its own memory for commands, so several threads encode without a common lock |
| Render pass | One chain for vertices and tiler, one fragment job for each layer. A pass without draws still has its fragment job, for clears |
| Draws | Do not wait for each other in the chain, as in Arm's driver. Gallium lets each wait for the one before |
| Clear, "don't care", store | Settings of the fragment job. Nothing is loaded that is cleared or overwritten |
| Load | A small shader at the start of each tile. Colour only where there is geometry, depth always |
| Resolve of 4 samples | Fixed for formats that blend, except float ones. A shader for the others, and for depth with minimum or maximum |
| Memoryless textures | Only in the tile buffer, unless the pass has to be split |
| Reading the target in a shader | `LD_TILE`. The target is then loaded, whatever the pass says |
| Compute encoder | One chain. A serial encoder lets each dispatch wait for the one before; a concurrent one only at barriers |
| A dispatch | Cut into tasks along an axis that has something to cut. Otherwise it runs on one core of four |
| Indirect draws and dispatches | The hardware has none. One small compute job at the head of the chain fills in the counts of all of them |
| Copies | Compute or draws; the CPU only for memory that the GPU cannot use |
| `MTLFence`, tracked resources | Dependencies between chains |
| Occlusion queries | Counters that jobs write, without splitting the pass |

There is no way to draw on the CPU. What the GPU cannot do is refused with an error that says so.

**Tiler memory.** 512 MiB of addresses for each heap, filled as needed. Nothing in this GPU helps when it runs out within a pass, so the encoder keeps an estimate and
splits the pass only above that: store everything, load everything, go on. *Measured*: splitting without need cost up to 35 % of the fragment time.

**Settings that Arm's driver uses and Mesa's Gallium does not** (*measured* in PanVK): weak early kill for shaders that also write depth (a shadow scene from 66 to
43 ms), reordering of opaque triangles, tight varyings (6 to 18 % less time for vertices). The varyings are in since step 2. The other two come in step 4.

### Bindings

This is the largest change to existing code, and the choice that is hardest to change later.

- **Buffers** are plain 64-bit GPU addresses, and `gpuAddress` is the real one. Each thread can have its own address, so nothing special is needed for pointers.
- **Textures and samplers** have their descriptors in two tables that belong to the device. `gpuResourceID` **is the hardware's handle** (`table << 24 | index`), used by
  the shader without any conversion. 0 is nil, and the first 32 entries of the texture table stay empty.
- **What a function has bound to slots** lies in the registers that the hardware loads at the start (FAU, 512 bytes): addresses of buffers, and sampler and texture
  handles as a pair in one register. So a changed texture costs a draw 8 bytes, and no descriptor is copied. What does not fit goes to a block in memory whose
  address is in FAU.
- **Argument buffers** hold what Metal says they hold: addresses and handles, also nested, and also copied or written by the GPU. The shader reads them itself, with
  indices that are only known on the GPU.
- **A texture that shaders write** has several entries: one to sample, and one for each mip level to write.
- `useResource`, `useHeap` and residency sets say what a pass touches. That feeds hazards, surfaces and cache cleaning. It is not a condition for access.

The tables of the hardware, the same in all stages: 0 textures, 1 samplers, 2 vertex attributes, 3 vertex buffers.

**Threads with different textures.** The first version of this text concluded from PanVK that the hardware can do this. That was wrong: PanVK says that it is *not*
native, and adds a loop that serves the threads of a SIMD group handle by handle. We add the same loop. Metal's code carries no mark where it is needed, so every
handle that is not a constant or in FAU gets it, and the compiler removes it where all threads have the same one. *Measured* (step 1): without the loop only 256 of
1,024 threads got their own texture. Where all threads have the same one the loop costs nothing that can be measured.

**No checks.** A plain address has no limits. A wrong one ends the command buffer with an error, or changes the program's own data, as on other GPUs. Nil in a slot reads
as 0 today, and Apple's shaders rely on that, so the driver puts an address there that reads as 0: the hardware's own for this, bit 63
(*measured*: loads and atomics give 0, and writes vanish). Nil *inside* an argument buffer faults when it is followed.

**Constants.** Most of the window server's shaders wait for loads: 105 of 147 fragment functions in QuartzCore, by Mesa's model. Gallium moves constants of small
buffers into FAU before the shader starts, and with plain addresses that is lost. But a pipeline is compiled before anybody knows whether a slot will get `setBytes` or
a buffer, and a buffer may still change until the GPU runs, so the CPU must not read it while encoding. In PanVK the gain was within the noise (*measured*,
Heaven). So: plain loads first, joined where they are neighbours. The translator records which words *could* be moved, and one of the window server's shaders is
measured with and without it (step 2). If it pays, a small GPU job copies the words.

### Shaders

- Compiled in the program, on two threads, at a lower priority than drawing. An asynchronous pipeline call does not hold its caller. *Measured* on the build
  computer: four threads gave the same code as one for all 273 functions; the typical function takes 1.5 ms, the slowest 104 ms.
- **Drawing never compiles.** Depth state, culling, blending that the hardware does, and all bindings stay out of the key, so every variant is known when the pipeline is
  made. The one exception is a kernel for an unusually large group.
- A cache on disk for each program. The key is the function, its constants, the other stage's inputs or outputs, the state that changes code, and the driver's build. A hit
  does not start LLVM.
- **Vertex and fragment functions are always linked**, since Metal has both when the pipeline is made: outputs that nobody reads go, and the rest is packed. An input
  that the vertex function does not write is zero.
- Blending that the hardware lacks is compiled into the fragment shader. With 4 samples Mesa's way reads only the first one, so there it needs a blend shader, or a run
  for each sample.
- Large thread groups: the registers say 1,024 threads a core, at most 512 in a group, and room for half as many threads when a kernel needs more than 32 registers (*measured*).
  `combine_threads.c` stays, and `maxTotalThreadsPerThreadgroup` tells the truth for each pipeline.
- `meet_at_barriers.c` stays. A loop with a barrier that some threads skip is refused until it is handled, since it could hang the GPU.

### Textures

Tiled for the GPU's own, linear for surfaces that other parts read. A linear surface whose rows are not a multiple of 64 bytes is refused or copied.

- Arm's compression (AFBC) comes last and only for textures that never leave the GPU. It saves bandwidth and not memory, the G57 has none for half floats, and little gain was
  *measured* on this desktop.
- The hardware can leave out writing tiles that did not change. The place for its checksums is planned, and it comes after step 5.
- Apple's lossless compression is never offered, as the G57 cannot read it. BC1 to BC3 are in the chip, BC4 to BC7 are not.

### What the device says about itself

The same answers for every program, and only what is true. The name is Mali-G57, and SIMD groups have 16 threads.

| Today | With one answer for all | Cost |
|---|---|---|
| The window server is told Apple1 to Apple4 | **At most Apple3.** Apple4 asks for tile shaders, imageblocks and raster order groups, which the G57 lacks. Whether we meet all of Apple3 is *to prove* (step 4) | It picks another renderer. Perhaps more passes for blur; *to prove* (step 5) |
| WebKit's WebGL is told Mac2 | No Mac2: it wants BC4 to BC7 | No WebGL, a feature that is there now |

Not offered at first, and said so: tessellation, mesh shaders, ray tracing, drawing as lines, and choosing a layer in the vertex function. The last exists in the hardware, but
lost triangles in PanVK for a reason not found.

### The panel

The window server's plug-in turns each picture onto the panel with the GPU, as now. The difference: `end_picture` names a timeline point, and the kernel
shows the picture when that is reached. No thread waits for the GPU in between. The copy by the CPU remains only for the time before a plug-in is there.

*Measured*: the turn takes about 2 of the 6.9 ms of a picture. Two ways to save it are left for later, as each is a decision of its own: turning only what changed, with
the checksums above as the map of changes, or a driver for the display engine's own rotation.

## Living beside the old driver

Only one driver can have the GPU. `astro_gpu=1` stays the old one and `astro_gpu=2` starts the new one, each with its own bundle and both in the trust cache.
So a start with the old driver is always one boot argument away while the new one grows. After the switch the old one is deleted, not kept as a reserve.

## Steps

Each has to be passed before the next begins.

| | Work | Passed when |
|---|---|---|
| 0 | In today's driver: the errata bit, the hard reset, and three faults (a finished job taken for a failed one, a fault bit left behind for the next job, 1 ms of patience where Linux and Arm have about 100) | The tests of today still pass on the Astro. *State:* the GPU tests do, from a RAM disk (1,000 jobs, 15 drawings, a job that must fail), and the desktop runs on it without a GPU fault (minutes, not days) |
| 1 | Under Debian: the new pointers and bindings, a compute job, and a rectangle with a texture from an argument buffer read by the GPU | Right to the pixel, on Linux's `panfrost`, and the questions below are answered. *State:* passed on 2026-12-31 |
| 2 | Under Debian: the window server's shaders, then blending, depth, 4 samples, queries, 65,536 draws, a pass without draws | The 15 cases of the device test, each channel within 1 of 255. Each shader's result compared with a run on the CPU. CPU time for a draw below Gallium's. *State:* passed on 2026-12-31, [with what is left open](#results-of-step-2) |
| 3 | Kernel driver: memory, queues, timelines, priorities, faults, errata | The model tests, then on the Astro: many programs at once, a job that never ends, a program killed in the middle of a job, 10,000 soft stops of each kind. *State:* passed on 2026-12-31, [with what is left open](#results-of-step-3) |
| 4 | Metal: compute, then drawing. Also what step 2 left out: weak early kill with depth writes, reordering of opaque triangles, constants in registers, and `bfloat` in shaders | All of `gpu/metal-test`, with `claims` changed to the honest answers. The two kernels of `gpu/shader-test` with `bfloat` run, and the three settings are measured with and without |
| 5 | Programs, then the window server | Desktop, Safari and System Settings without refused passes; a moved window at least as fast as today (6.9 ms of the GPU a picture); a long run without a restart of the GPU |
| 6 | The old plug-in, `panfrost_calls.c`, `backend.c`, `pr107/` and the changed copies of Malum's service go | Nothing refers to them |

If step 2 is not faster on the CPU than Gallium, stop and look again before going on: that is the main gain expected. The first traces point that way (GPU busy
24 to 36 % of the time in Control Center and Mission Control, with 23 to 32 ms of the window server's CPU a frame), but they were trial runs and no baseline.

### How each step is tested

What can run there is tested under Debian first. The kernel driver's core has no macOS in it and runs against a model of the GPU on a computer, with
faults planted to see that the tests find them; after that it is tested in macOS on the Astro. Since 2026-12-31 the Debian part has three tools that don't depend on the driver:

- **[Job check](../gpu/job-check/README.md):** refuses a job that can't work before the GPU gets it. With the increment of 0 back in the driver
  it refuses 107 of 204 recorded jobs by name, instead of a GPU that hangs.
- **[Replay](../gpu/replay/README.md):** 299 different jobs of the desktop (window server, Dock, Control Center), a compute program and `metal_test`,
  recorded in macOS. All give the same bytes under Debian, in about a minute. They are jobs of the old driver, so the new one can't replay them as
  they are. From step 4 on its own jobs are recorded and compared with these pictures, and a difference has to be explained.
- **Shapes** (`gpu/shader-test/shapes.c`): 1,920 grids. Each new feature gets odd and tiny sizes like that from the start.

### Results of step 2

On the Astro under Debian, 2026-12-31, each with linear and with tiled textures:

- **The window server's shaders** (`native_windows`): the 14 cases of the device test are within 1 of 255. The 15th, 65,536 triangles, is right as 1, 1,024, 16,384, 32,768 and
  65,536 draws in one pass. A job has 16 bits for its number, so those after 65,535 get 0. The hardware takes that, and nobody can wait for them.
- **States** (`native_states`): 216 checks of every sample. Blending (19 equations, five kinds of target), alpha to coverage and alpha to one with every way to blend, depth, stencil, 4 samples with every way to load, store and resolve,
  attributes, interpolation, clipping, culling, counting, a pass without draws, and a target that is only read.
- **Each fragment function** of SkyLight and QuartzCore (172, three sets of constants, 507 cases) against the same AIR run by a processor: all 669 results are right.
  One function takes the bits of a half as an index into a table. The last bit of its division is left open by fast-math, so the test gives it a smooth table, as a gamma table is. With random
  numbers in the table, an index that is one off looked like a wrong result.
  This found a fault: a target that the hardware can't blend can't be written in part either, and now the shader does it.
- **Each vertex function** of the two libraries (47, three sets of constants, 153 cases), compared in the same way: all 621 results are right, with a limit of 0.002. Each vertex is a point on
  a pixel of its own, and a fragment function of ours writes down what it gets. So the way from one function to the other is tested too, and not where the function itself puts the vertex on the
  screen: its position is compared as a number. The tables in which the stroke functions search are made by hand, since random ones send them outside of their buffers.
- **CPU time**, on the same A76 core. Each draw of the native driver writes all of its state anew; it does not look for what is unchanged yet.

| CPU time of a draw | µs |
|---|---|
| Native | 0.72 to 1.06 |
| Gallium (Debian's Mesa 26.1.6, OpenGL ES), a uniform changes | 1.97 |
| Gallium, only the first vertex changes | 1.17 |
| Gallium, all draws in one call, nothing changes | 0.95 |

Left open:

- Constants moved into registers before the shader starts, weak early kill with depth writes, and reordering of opaque triangles are neither in nor measured. They belong to step 4.

### Results of step 3

On the Astro in macOS, 2026-12-31, with `astro_gpu=2` and without a desktop:

- **Pictures and shaders:** the programs of step 2 give the same verdicts as under Debian: 568 checks in each of five settings (addresses below 4 GB, above 4 GB, above
  2^40 and at the end, cached, all writable), and 1,290 results of shaders with linear and with tiled textures. None wrong.
- **Soft stops:** 10,075 in the middle of compute jobs, 10,035 of fragment jobs and 1,276 of vertex jobs, and about 11,000 of each kind between the jobs of a chain. Each
  thread adds to its place, so that one that ran twice would show. None did, and none was lost.
- **Endless shaders** end after 5 s with an error for their program only. Endless vertices need a restart of the GPU, which works.
- **Faults:** 700 of seven kinds, each with the right error, and the next job right. 400 programs killed in the middle, 10,000 connections: nothing is left.
- **Many programs:** 12 for 60 s without an error; 5 minutes with pictures, kills, endless shaders and power off when idle at the same time. 199 times power off and on.

Found out, and open:

- A chain that leads to itself is not endless: the G57 refuses a job whose header says that it is done (status 0x58).
- **A large vertex job stops slowly.** With 200,000 vertices in one job a short job of a higher priority waited up to 0.1 s; compute and fragment jobs give way in 1 to 5 ms.
  To be looked at before the window server uses the driver (step 5).
- **Priorities are not inherited.** Normal work that waits for the background's goes at the background's pace: 32 turns took 8 to 16 s with the GPU full, and 22 ms with both normal.
- An endless shader that doesn't answer a soft stop holds up everybody for up to 5 s, and the window server for 2 s.
- Not tried: the highest priority from a program (it needs the window server's right), and the sleep of the whole system.

### Results of step 4

The Metal plug-in, on the Astro in macOS, 2027-01-01, without a desktop:

- **Metal:** `gpu/metal-test` has 384 checks right and none wrong, three times with the bundle loaded by the test itself, and again as the device that macOS gives to every program (boot
  argument `astro_metal=1`), for arm64 and for arm64e. Root, a user, a program with another name and two in a sandbox get the same device with the same answers.
- **Shaders:** 1,290 results of 660 functions like a processor's, with linear and with tiled textures. All sizes of a thread group from one compilation (1,026 sizes).
- **Load:** 12 programs for 60 s, 100 programs killed at work, then 5 minutes of everything at once (`gpu/metal-test/stress.sh`): 17,559 checks right on the final version, none wrong, no restart of the GPU, and
  the kernel driver holds nothing afterwards. 1,000 programs killed that shared an event with another one, which went on rightly.
- **A program gets its device** in about 80 ms, with everything that loading the plug-in costs.

Found out:

- **The GPU runs vertices that no draw has.** It takes them in groups of four by their number. Without indices a program compares the number with the draw's. With indices, functions that write
  get a table of the draw's vertices, made by two small jobs before it. Functions that only read may read up to a page behind a buffer: the kernel driver has a page of zeros there, which can't be written.
- **Nothing waits for another queue's work unless that is certain to end.** Else two queues could wait for each other for ever.
- 32-bit numbers below the normal ones are zero, as Metal's compiler asks.

Not there, and the device says so: PVRTC, wide colour formats (XR), sample positions of a program's own, 4 samples of 128 bits, ASTC in 3D textures, writing A8 from a kernel, visible function
tables, BC formats. Without the first three the device can't claim the families Apple1 and Common1.

Not tried: a desktop and real programs (step 5). Order between jobs is proven only over the stand-in for the kernel, since the GPU runs one chain at a time. An event that is set back before
anybody has looked can lose a waiter.

### Questions for step 1, answered

On the Astro under Debian, 2026-12-31, with [gpu/native](../gpu/native/README.md).

| Question | Answer |
|---|---|
| Does a handle work from a constant, from FAU, and from a nested argument buffer, up to index 2^20? | Yes, all four ways at 32, 1,023, 4,095, 65,535 and 1,048,574 |
| Does the loop give each thread its texture? Would the hardware without it? | Yes. Not without: 256 of 1,024 threads were right |
| Does the null handle read as 0, and one past the table's end? | Yes, also far past it and in a table that does not exist. Writes there vanish, and the size is 0 x 0 |
| Does the address with bit 63 read as 0 and swallow writes? | Yes, also with offsets up to 4 GB |
| Is a changed table entry seen by the next job? | Yes, 500 of 500 times, and changed texels too |
| Is a plain load as fast as one through a descriptor? | Nearly for four numbers (29.9 ms against 29.0 for 64 million), the same for one |
| Does a dependency within a chain make one core's writes visible to the others? | Yes, 200 chains of 16 jobs. Without dependencies all 200 went wrong |
| Can a compute job fill in a draw that waits for it? | Yes, a draw's counts, and a dispatch's type and size. The job that fills in must have the bit *Suppress Prefetch*: without it the GPU had read the next job's header already and refused it |
| May the stacks have holes for the cores that do not exist? | Only the areas of the four cores that exist are written |

Also there: of the 521 kernels of `gpu/shader-test`, 504 run without a fault, 15 have nothing to do and 2 need a number type that is not done (`bfloat`, step 4). Of the 515 that
today's driver has results for, 504 give the same bytes, 6 differ by less than 0.012, and 5 depend on which thread comes first (4 change from run to run, in one two threads
write the same number). Ten scenes of rectangles, linear and in
tiles, are right in every pixel.

Not seen yet: addresses above 4 GB, since all memory is below that under Debian. Step 3 has tried them in macOS.

## Found in today's driver on the way

| Fault | State |
|---|---|
| A dispatch with a depth of 1 runs on one core of four. Three blur kernels with 64 x 64 groups take a quarter of the time when it is split, 60 to 90 ms against 15 to 23 (*measured* under Debian, 564 MHz) | `gpu/shader-check/mesa-tasks.patch`, in the plug-in: a compute job of 1,048,576 checked values takes 36 ms instead of 141 on the desktop. A `task_increment` of 0 hangs the job until the time limit (*measured*: the patch's first version made one for some shapes). Checked since with 1,920 shapes of the grid |
| A kernel is told the full size of its group in the last one of a row, too: 8 x 8 and not 5 x 3 in a grid of 37 x 19 | Fixed in `mali.patch`, and kept for the new driver. `edges.c`: 286 grids right on the CPU, 121 wrong without it, and all right on the Astro. In the replay only the job of this grid changed |
| FP32 subnormals are not flushed. In PanVK that gave black blocks in one program; not seen on macOS | Flushed in the new driver |
| One of LLVM's passes takes up to 1.9 s for some small functions of QuartzCore with some constants. Another order takes 0.3 s for all 240. Whether macOS uses such constants is not known | Open |
| Weak early kill is missing | Open; a gain in speed and not a fault |

## Risks

- **Metal is wide.** The old plug-in has about 20,000 lines. Much of it is for the Pi or draws on the CPU, but a lot is hard-won knowledge of what macOS asks.
  It is read as documentation, function by function.
- **The new pointers in `air2nir` are the largest single piece of step 1**, and `combine_threads.c` and `meet_at_barriers.c` have not been checked against them.
- **Errors that nobody has made before.** PanVK has seen many programs and our command building none. The same scene in PanVK under Debian is the
  comparison when a picture is wrong.
- **A crash in the compiler ends the program**, since it runs inside it. The checker, built with all of Mesa's checks, has to see every kind of shader first.
- **Undocumented parts.** Metal's plug-in interface is private, and so it stays with macOS build `26B131`, as everything here. Apple's own kernel classes for GPUs
  (`IOGPUFamily`) are not used. Today's plug-in works without them, but whether some program wants them has not been searched.
- **Memory.** Every program with a device has a compiler, a heap and tables. Step 5 compares that with today's.

## Decisions still open

None of them holds up step 1.

1. **BC4 to BC7**, and with them Mac2 and WebGL: the driver could unpack them with a compute job into textures up to four times as large. Proposed: not at first, then look again
   after step 5.
2. **The turn onto the panel** (see above). Proposed: after step 5, with measurements.
