/* hvc #PANIC_CALL: macOS has begun to panic. The stub takes back what macOS's drivers have of the board, so that the text gets out: the USB
 * port, the panel, the keyboard and the watchdog. The call comes from the kernel's own list for this (kext/astro_panic.cpp) and only the
 * kernel can make it. What a program writes to the console never counts, whatever it says. */
#ifndef ASTRO_PANIC_H
#define ASTRO_PANIC_H
#define PANIC_CALL 0xA9
#endif
