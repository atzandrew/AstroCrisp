# Shader test

Runs Apple's shader functions, one at a time, with made-up inputs, and compares each output value with that of a second,
independent implementation.

- `gen.py` reads a function's AIR and makes cases: buffers, textures and constants of the types the function asks for,
  argument buffers included. `make_cases.sh OUT < LIST` runs it for a list of libraries and functions.
  A vertex function gets a wrapper that puts each vertex on a pixel of its own, and a fragment function that writes what
  arrives there to the targets. Only `../native` runs these.
- `reference.cpp` runs the same AIR as ARM code, with each AIR call (sampling, SIMD groups, atomics...) written out in
  C++ from Metal's documentation. It shares no code with the translator. Its answers are the `.want` files.
- `run_cases.c` runs the cases through Malum's translator and Mesa: on the GPU (built by `../device-test/build.sh`), or on
  this computer's CPU with Mesa's llvmpipe (`on_cpu.c`, `build_on_cpu.sh`).
- `shapes.c` tries a kernel with 1,920 shapes of grids and groups, in 2 s: how the threads are divided among the cores.
- `edges.c` asks 286 grids what each thread is told about the size of its group, which is smaller at the edge of a grid that isn't a multiple
  of it (`kernels/size.ll`). It runs on the GPU and on this computer.
- `compare.py WANT GOT` compares the two, with a tolerance that depends on the format.
  Kernels run twice in the reference, the second time with the threads in reverse order and other values in memory that
  nobody has written: what differs then has no right answer, is left out, and is counted.
  So are bytes that several threads write without an atomic or a barrier between them (`.shared`). Three more runs, two with
  every sampling position moved by 1/512 of a texel to either side and one without optimization (`.near*`), show where
  the border of two texels or fast-math decides. A value within their range counts as right, and is counted separately.
  An undefined value (NaN) is not compared.
- `gen.py` gives a kernel that never asks which thread it is a single thread: with more, all of them do the same work on
  the same memory at once.

`kernels/` has functions of our own, for what Apple's cases don't show by themselves: threads that end before a barrier
(`leave.ll`, also with a grid that doesn't fill its last group), a vertex function with a result of 32 members,
and a kernel that spills registers more than 32 KB into its memory (`far_spills.py` writes it).

llvmpipe has SIMD groups of 4, the Mali of 16. A kernel whose result depends on the size can only be judged on the GPU.
The cases hold Apple's shader code and stay in `build/`.
