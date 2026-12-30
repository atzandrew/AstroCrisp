# AGENTS.md: AstroCrisp

1. **The target is macOS.** iOS and iPadOS ports are useful for MediaTek details only.
2. **No Apple files in git**, and nothing built from them: no kernelcache, device tree, RAM disk, trust cache or
   packed image. The repo is public.
3. **No device-unique data in git**: IMEI, NVRAM, seccfg, serial numbers, partition backups, network addresses.
4. **Read-only storage** until a written plan says otherwise. The Astro's UFS holds the working Debian system and
   calibration data that cannot be recreated.
5. **Leave the PMIC alone.** The power-key reset is in MT6359P `STRUP_CON12` (0xa12). It and the TOPRGU watchdog are
   how a hung board gets rebooted.
6. **Prefer kexec to flashing.** The device rules in astro-linux618's `AGENTS.md` apply here, including who runs
   `mtk` commands and the check needed before a flash.
7. **Say what was run where.** Keep "compiles", "works in QEMU" and "works on the Astro" apart, and keep the log.
8. **Pin versions.** Malum's patches use fixed addresses and only fit macOS build `26B131`.
