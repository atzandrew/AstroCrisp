# Own storage (UFS): the plan for writing

Written 2026-12-31. The aim: macOS starts from the Astro's own storage and writes to it, and nothing outside of macOS's own partitions can change.

**Steps 1 to 3 are done on the Astro; nothing of its data has been changed.** Until the user agrees to a step below that writes, the driver on the board stays at `astro_ufs=1`,
which can only read.

## Where it stands

| | Compiles | Test on the computer | QEMU's UFS controller | Astro |
|---|---|---|---|---|
| Reading (`astro_ufs=1`) | yes | yes | yes | yes |
| Writing, only in macOS's partitions (`astro_ufs=2`) | yes | yes | yes | no |
| Starting the controller from nothing (`astro_ufs_start=1`) | yes | yes, against a model | yes | yes: 67 ms after Linux had switched it off |
| Going on after a fault | yes | yes, against a model | yes | no |
| MediaTek's part: clocks, reset pin, reference clock, link at gear 3 with two lanes | yes | partly: the order in the model | no, QEMU has none of it | yes |
| macOS starting from UFS (`--from-ufs`) | yes | | yes, up to its services; the desktop was not tried | no |
| Saving at shutdown (`save_ufs()`) | yes | no | no | no |

What was run in QEMU:

- APFS: made, 45 files copied to it, unmounted, checked with `fsck_apfs`, mounted and read again.
- The installed macOS started with its root on UFS. QEMU was then stopped hard, as in a power cut. `fsck_apfs` found both containers clean.
- A lost command, with everything saved: the controller was started again in 17 ms and work went on.
- A lost command, with 8 writes not saved: reading went on, every later write failed with an I/O error.
- After each of these, everything outside of macOS's partitions had the same checksum as before.

A copy of a program that is in use differs from its original. The differences are arm64e instructions (`retab` became `ret`), which the translation at EL2
rewrites in memory, and `cp` reads that memory. It is no fault of the storage, but **such a copy no longer fits its signature**. So macOS goes onto the UFS
as an image from the computer, not by copying files in the running system.

What was run on the Astro, from the RAM disk's shell (2026-12-31):

- Read-only, handed over by Debian, and then started from nothing: both times the partition tables, `boot_a`, the start of `super` and `flashinfo` had
  Debian's checksums. From nothing it reads 400 MiB at 722 MB/s with blocks of 1 MiB. Debian started afterwards and was the same.
- The first try from nothing hung the board, until the watchdog brought Debian back: Linux also stops the clocks above the gates (`msdcpll` and two switches in
  topckgen), and without them an access to the controller stops the bus. `kext/ufs_clocks.hpp` starts all of them now, and reads each back.
- The partition table's second copy is whole and the same as the first. Its entries are 8 blocks before the end, not 5. The driver takes both now.

**Repartitioned on the Astro (2026-12-31)** with `storage/repartition.sh`, from the rescue system started by kexec, after a rehearsal in QEMU: `userdata` 61 GiB, then
`macos` 48 GiB (58), `macos-system` 2 GiB (59) and `astroboot` 1 GiB (60). It took 5.5 minutes. Both tables read back as planned, the board's own boot loader takes
them, and Debian starts. `boot_a`, the start of `super` and `flashinfo` are as before. 

**macOS starts from the Astro's own storage (2026-12-31)**, to the desktop, by kexec from Debian with `--from-ufs`. The installed system was copied into 58 and 59 through Debian and
read back. 2,982 files (512 MiB in one) written there had the same checksums after a restart, and `fsck_apfs` finds nothing. Outside macOS's partitions all is as in the backup,
but for the partition tables and `expdb`, where the boot loader keeps its log. The container was then grown to its partition (48 GiB) while macOS
ran. `diskutil apfs resizeContainer` cannot do that when the partition is already larger, as it adds the difference to the partition's size; `APFSContainerResize(name, bytes)`
in APFS.framework, which it uses itself, can. Not tried on the board: recovery from faults, power loss while writing.

## What keeps the rest of the storage safe

1. **One place builds every command** (`kext/ufs_command.hpp`). It lets through the reads from before, WRITE(10) inside the window, SYNCHRONIZE CACHE, and one
   flag that the storage needs after a reset. No format, no erase, no configuration, no firmware.
2. **The window** comes from the partition table: at most two partitions, named by their unique GUIDs when the boot image is made
   (`pack.py --ufs-write`). Never by number or name.
3. **Any doubt means read-only** (`kext/ufs_partitions.hpp`): a checksum is wrong, the two copies of the table differ, partitions overlap, a GUID is there twice,
   or a type is not one of Apple's two.
4. **The controller's list is checked again** just before a write starts: the pieces of memory must add up to the length of the command.
5. **Writes that may be lost are reported.** If the storage was reset with unsaved writes, macOS gets errors until the next start, and never a false "saved".
6. **The EL2 stub** lets only two calls to the firmware through: the storage's reset pin and its reference clock.

`kext/ufs_test.cpp` tries 54.7 million changing commands against rules 1 and 2: 4.75 million got through, all inside the window.

## The steps on the Astro

Each needs the one before. "Writes" says whether the storage changes.

| | Step | Writes | Done when |
|---|---|---|---|
| 1 | The new driver with `astro_ufs=1`, handed over from Debian as before. Also look at the second copy of the partition table | no | **Done:** checksums equal Debian's |
| 2 | `astro_ufs=1 astro_ufs_start=1` with the controller switched off by Linux: first start of the clocks, reset pin and link | no data, but it resets the storage and sets its start flag | **Done:** gear 3, two lanes, the same checksums; Debian starts afterwards |
| 3 | Backup of all units to the computer, without `userdata`: the user can do without this Debian. Compared with the storage | no | **Done:** equal checksums |
| 4 | From the rescue system in `boot_a`: check and shrink Debian's ext4, then shorten `userdata` and add two partitions behind it | **yes** | Debian starts and its files are whole; the boot loader accepts the table |
| 5 | `astro_ufs=2`: patterns into the empty partitions, compared from Debian | **yes** | Equal, and every other partition as in step 3 |
| 6 | macOS's image into both partitions, the container grown to its size, then a start with `--from-ufs` | **yes** | The desktop, a restart, `fsck_apfs` clean |

Step 4 has the highest risk. A bad partition table stops the boot loader, and then only MediaTek's download mode helps. `userdata` ends right before
`flashinfo`, so the new entries lie between the two. How the boot loader takes two more entries is not known.

Room: `userdata` is 112 GiB. macOS needs its container (25.8 GiB in today's image) and 2 GiB for the system container, and the boot menu 1 GiB for
its files. Debian uses 58 GiB now, 43 of them in `/var/tmp`, and cannot shrink below about 61. So 48 GiB for macOS only fits well after some of that is gone.

## Open

- After a restart by the watchdog, the storage may hold unsaved writes. Whether this one keeps its promise at SYNCHRONIZE CACHE shows only on the board.
- At shutdown the driver saves, but does not yet send START STOP UNIT to put the storage to rest as Linux does.
- No UNMAP: macOS never tells the storage which blocks are free, so writing may get slower over time.
- Debian and macOS must never have the storage at the same time. With kexec Debian's root has to be mounted read-only and saved first. The boot menu in
  [boot-plan.md](boot-plan.md) ends this, as it starts before anything is mounted.

## Trying it without the Astro

```sh
python3 kext/build.py
python3 boot/pack.py --machine qemu --ufs-write GUID,GUID --extra-args astro_ufs_start=1
python3 boot/run_qemu.py --storage DISK --storage-off                  # the driver starts the controller itself
python3 boot/run_qemu.py --storage DISK --storage-fault TEXT           # once TEXT is in the log, the controller loses its commands
```

`astro_ufs_wait=3` makes the driver give up on a command after 3 seconds and not 30. With `--installed IMAGE --from-ufs`, macOS starts from that disk.
