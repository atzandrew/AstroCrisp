# What still has to be brought up

Written 2026-12-31. "Linux" means that Debian on the Astro still sets it up before macOS starts, or that a layer below macOS drives it. The aim is that
macOS's own drivers do it all.

| Part | Now | Still to do |
|---|---|---|
| Processor cores | All 8 work (`CORES=0,4,5,6,7,1,2,3`) | Idle states. When quiet, the cores are idle 87 to 99 % of the time |
| Core clock and voltage | Own driver lowers the clocks when it gets hot (`kext/astro_thermal.cpp`) | Lower clocks when idle; the voltages are still those of Linux |
| Temperature | All 17 sensors, also in macOS; cores, bus and GPU slow down from 85 °C, macOS switches off at 100 °C, and the sensors reset the board at 117 °C by themselves. Each proven with lowered limits. macOS's programs read them through a subclass of its own `AppleSMC` (`kext/astro_smc.cpp`), which also ends PerfPowerServices' use of a whole core | Nothing |
| Memory | 6 of 8 GB (ran 4.5 minutes on the board so far), in pieces with holes that nothing maps (`boot/pieces.S`): `0xc0000000`-`0xfd86ffff`, and from `0x100000000` on without the DRAM controller's page at `0x13ffff000`. Before macOS starts, `linux/stop_dma.c` stops what Linux leaves writing (USB, Bluetooth's port) | About 1 GB more below `0xc0000000`, in six pieces between the firmware's areas |
| Interrupts, timer | Work | |
| Watchdog | Own driver (`kext/astro_watchdog.cpp`) with the `IOWatchdog` service, and a service for the PMIC (`kext/astro_pmu.cpp`): `watchdogd` checks in, and macOS runs with `vmm-present` = 0, as on a real board (`pack.py --vm` for the old way). A panic, and all cores stopped for good, both end in a restart by themselves, also with the desktop up | Nothing |
| Screen | Own driver (`kext/astro_panel.cpp`) and own display service (`kext/astro_framebuffer.cpp`), built-in with its real size, Retina by default; with macOS's display sleep the panel goes off; it loses its power and starts from nothing afterwards (`boot/panel.h`); macOS sets its brightness as that of any built-in display (`kext/astro_backlight.cpp`) | Colours are right (seen by the user); its brightness; the start of the display's path without Linux: written and tried in the dark, not in yet; the panel's first lighting without Linux |
| GPU | Works; 358 MHz when idle; the tiler's memory grows as a program needs it (`kext/astro_heap.cpp`), as in Linux, and so do its page tables (`kext/gpu_tables.hpp`), so programs get the GPU also when memory is short; every program, also WindowServer, keeps its compiled shaders; the picture is turned onto the panel pixel for pixel; with `astro_gpurest=1` it has no power after 50 ms without work (`kext/astro_gpu_power.cpp`) | More speed; its supply is still as Linux leaves it |
| Pointer | Has a layer of its own | A look at the lit panel |
| Video decoder | Nothing; under Linux it decodes H.264 and VP9 at 1080p on this board | A VideoToolbox plug-in with an H.264 parser, a driver for SCP and VDEC, and the GPU to undo MediaTek's tiles. Needs a TEE that lets the SCP at the decoder |
| Touchscreen | A mouse, or macOS 27's own touch support with all fingers (`astro_touch=2`), which WindowServer accepts; by interrupt | Nothing known: taps, the Dock, Safari tried by the user. The chip has no known sign for a palm |
| Keyboard | Own driver by interrupt (`astro_keys=1`, `kext/astro_keyboard.cpp`), media keys; the EL2 stub has it before macOS and after a panic | Real typing; the light, for which macOS wants a keyboard served in its kernel |
| Side keys, slide sensor | Volume keys, and the slide sensor as a property (`kext/astro_side.cpp`) | A real press; the power key, which needs two bits written in the PMIC |
| Battery and charger | Level, charging and macOS's battery state work (`kext/astro_battery.cpp`) | The level is off by several percent at first; the driver may take 1.0 A from the port as a USB device, and 1.5 A otherwise, where 1.5 A or more are offered (`kext/charger_input.hpp`). The 1.0 A is tried on the board, the 1.5 A is not |
| Clock (RTC) | Read from the PMIC | Setting it, which writes to the PMIC |
| Switching off, sleep | The PMIC lets go of the power as the last step (`switch_off()` in `kext/astro_pwrap.cpp`). First try on the board: it did not start again within minutes | A look that it is really off; sleep |
| Wi-Fi | Works with the own driver (`astro_wifi=3`): it starts the chip, macOS joins a WPA2 network by itself, also after Wi-Fi was off, and websites load; 802.11ac at 80 MHz with two streams, 20 MB/s and more. A stuck firmware is started again in 1.2 s without a restart of macOS. The supplies are as Debian leaves them | WPA3, protected management frames, a renewed group key and 2.4 GHz on the air: so far only against a played access point (`tests/station_test.cpp`) |
| Bluetooth | Nothing. macOS takes a standard serial (H4) controller only by an environment variable of `bluetoothd`, which System Integrity Protection guards; its other ways are for Apple's, Broadcom's and listed USB chips | A way in that needs no change of macOS; then the chip side, which shares its port and start with Wi-Fi |
| Network and disk over USB | Works with the own driver for the port (`kext/astro_usb.cpp`), by interrupt and without lost frames; after a panic the EL2 stub takes the port back for the console | Nothing for this port |
| USB devices, second port | Nothing | Host mode on the left port: a subclass of `AppleUSBXHCI`, the FUSB301A and four GPIOs, no writes to a power chip. Both ports share one controller, so not while the startup disk comes over the right one |
| Own storage (UFS) | macOS reads it with its own driver, which can only read (`astro_ufs=1` and the file `KEEP_UFS`, `kext/astro_ufs.cpp`): the same checksums as in Debian; 808 MB/s with eight readers of 4 MiB, where Debian gets 576 | Writing and starting macOS from it need a written plan; starting the controller without Linux |
| microSD | Nothing | Its supplies are off and need writes to the MT6360, which also feeds the memory; card detect is GPIO23; then MSDC1 |
| Sound | macOS plays into the chip's audio block and records from it; looped back inside the chip, every sample is right (`astro_sound=2`) | Apple's audio libraries take the clock for one of 24 MHz (about 77 places, no switch), here it can only run at 13, so playing has gaps. Only these libraries have that mistake. The codec: speaker, headphones, microphones. It writes to the PMIC |
| Vibration, LEDs | Nothing | |
| Light and motion sensors | Nothing | They hang on the SCP, whose firmware MediaTek's sensor drivers talk to |
| Cameras, GPS, NFC, fingerprint, modem | Nothing | Later |
| Starting without Linux | kexec from Debian | Panel, clocks and power in our drivers first, then a loader in `boot_a`, which means flashing |
