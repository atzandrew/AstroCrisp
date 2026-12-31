# Metal test

A program for macOS that uses the Metal interface as an application does, with shaders it compiles at run time, and checks
the results: what the device claims, compute, argument buffers, formats, textures, samplers, drawing, blending, points and
lines, depth and stencil, 4 samples per pixel. It links CoreGraphics: without that MTLCreateSystemDefaultDevice gives no
device, as Apple's documentation says. `build.py` builds it on Linux. `run.sh SSH [TEST...]` runs it on a Mac, where SSH is a command that runs its
argument there. Every test is a process of its own, so one that crashes does not end the others.

`gpu_open.c` goes one level lower: it opens the GPU's driver as the plug-in does and prints what each step returns. Use it when Metal finds
no device: 0xe00002bd from the open means that the kernel had no memory for the connection.

`surface_probe.m` makes a surface with Apple's lossless compression, as WebKit does for its layers if CoreVideo says that there is any, and
prints its layout and what a texture on it does. `surface_probe calls` also prints the functions that CoreVideo calls for its answer.
