# Job check

Looks at every GPU job before the kernel gets it, and refuses what can't work, with the reason. A wrong job otherwise shows itself as a GPU
that hangs for seconds, or as wrong pixels somewhere else.

- `job_check.c` follows the chain from its first job as the GPU would and compares each job, shader, resource table, texture, target and stack
  with the hardware's layout (Mesa's `genxml` for v9). It knows nothing of the driver that made them, so it serves the new one, too.
- `hook.c` puts it in front of `drmIoctl`, with the linker's `--wrap`. A refused job prints `JOB REFUSED: ...` and ends the program with 70.
  `JOB_CHECK=0` switches it off, `JOB_CHECK=2` prints at the end what it has seen.
- `test.c`, `test.sh`: 51 jobs, right ones and ones with a fault, on the computer and without a GPU.

`../device-test/build.sh` builds it into every test program. It isn't in the plug-in.
