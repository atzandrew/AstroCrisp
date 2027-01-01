# Metal test

A program for macOS that uses Metal as an application does, with shaders that macOS compiles at run time, and checks every result: numbers, groups of threads, argument buffers, formats, textures, samplers,
copies, drawing, passes, blending, depth and stencil, samples, heaps, residency, events (also between two programs), order, errors, lifetimes, surfaces, and files that are read by the GPU's own queue.

    gpu/metal-test/build.py [OUT]                       builds it on Linux, after ../macos/setup.sh. Here: build/metal-test
    gpu/metal-test/run.sh SSH [-d OUT] [OPTIONS] [TEST ...]     copies it to a Mac and runs it. SSH is a command that runs its argument there
    metal_test --bundle /tmp/AstroG57Metal.bundle       takes the driver's bundle itself, before the system knows it
    metal_test                                          takes the device that every program gets
    metal_test --any                                    is content with the first device that there is, and says so
    metal_test --times 20 threads errors                only these, 20 times. --names lists them

Every test, and every part of one, is a process of its own with 60 seconds: one that Metal ends, or that hangs, doesn't hide the others. A line begins with `ok`, `OFF` (wrong), or `not` (wrong, but the device doesn't
claim it either). The last line counts what passed and failed, and the program ends with 0 only if nothing failed.

**What the device claims.** `claims.def` is written by hand: what has to be YES, what has to be NO, and what may be YES. For the last kind a check with that name (`CLAIM(...)` in the tests) has to pass in the same round,
so a YES that nobody has seen working is a failure. `claims.py -l` prints which test covers which claim, and compares the list with the driver's.
What the device says NO to is tried, too: it has to be refused, with a reason where Metal has a place for one (`refusals`).

**Under load.** `stress.sh FOLDER BUNDLE [SECONDS] [KILLS] [LONG]`, on the Astro as root: 12 of these programs at once, programs that are killed at work, and everything together with `../native`'s tests.
In the end nothing may be wrong, and the kernel driver has to hold what it held before. `metal_test_arm64` is the same program without pointer authentication, for the plug-in's other half.

**Without a Mac.** `OUT=build/NAME gpu/metal-test/check.sh` runs every line of the tests once on an object that does nothing, reads the shaders with clang and a small `metal_stdlib` of our own, and runs what needs neither
a GPU nor Apple's compiler over the plug-in and the stand-ins of `../plugin/test`. What a shader does, and whether Apple's compiler takes it, only a Mac can say.

The program links CoreGraphics: without that MTLCreateSystemDefaultDevice gives no device, as Apple's documentation says.

`gpu_open.c` goes one level lower, for the first driver: it opens the GPU's driver as its plug-in does and prints what each step returns. 0xe00002bd from the open means that the kernel had no memory for the connection.

`surface_probe.m` makes a surface with Apple's lossless compression, as WebKit does for its layers if CoreVideo says that there is any, and
prints its layout and what a texture on it does. `surface_probe calls` also prints the functions that CoreVideo calls for its answer.
