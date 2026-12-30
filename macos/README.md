# Small macOS programs

`picture.c` draws on the panel from a program in macOS, with IOSurfaces and swaps of Apple's IOMobileFramebuffer library. It
shows wrong colours, corners and directions at once, and prints how many pictures it got through.

`build.py` builds it on Linux with clang and lld, without Apple's headers. The program travels as a second partition of the RAM
disk, and its hash in a trust cache:

```sh
python3 macos/build.py
python3 boot/pack.py --machine astro --program build/macos/picture --script 'mount_tmpfs /mnt1' \
    --script 'dd if=/dev/disk0s2 of=/mnt1/picture bs=64k; chmod +x /mnt1/picture' --script '/mnt1/picture 20'
```

The same with `--machine qemu`, and `run_qemu.py` leaves the picture in `build/boot/qemu.macos.png`.
