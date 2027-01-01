# Record and replay

Writes down the GPU jobs of programs in macOS, with the shaders, states and all memory they can reach before and after, and does them again
under Debian. There a job takes milliseconds to try again, with another version of the driver or with the job check, and a hang costs nothing.

- `record.h` is included before the plug-in's own code and gives the calls that make the GPU work another name. `record.c` has these: it copies
  the memory, lets the driver work and copies again. Neither the plug-in nor the driver knows of it. Of jobs that are alike (same shaders,
  sizes, formats, states) it records the first.
- `replay.c` does each job of a recording in a process of its own, and compares every byte. `-v` tells about each, `-u N` does one,
  `-p 0/4` every fourth.
- `old_to_native.c` gives the same recordings to the new driver's native layer (`../native`): its compiler, draws and passes, with textures in the GPU's own
  layout. `../native/test/build.sh` builds it. Without a GPU (`NO_GPU=1 fake/old_to_native FILE...`) it says whether the shaders compile and the jobs are in
  order; on the phone under Debian (`run/run.sh old_to_native -v FILE...`) it compares the pictures with the first driver's, which are a clue and not the truth.
- `format.h`: the file.

In macOS: build the plug-in with `RECORD=1 ../metal/compile.sh`, then

```sh
mkdir -m 1777 /private/var/tmp/astro-record                 # before the programs start: their shaders are kept from then on
echo 250 > /private/var/tmp/astro-record/on                 # records, at most 250 MB for each program; rm to stop
```

Under Debian: `PROGRAM=replay ./run.sh -v FILE...` (built by `../device-test/build.sh`; `*_rec` are the tests there with the recorder, which
writes to `/tmp/astro-record`).

Programs in a sandbox that doesn't let them write there (Safari, System Settings) record nothing; what the window server draws of them is
in its recording. A job whose result depends on which thread comes first differs each time.

**Recordings hold Apple's shaders and what was on the screen. They stay in `build/`.**
