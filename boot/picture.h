/* Pictures from macOS's display driver (kext/astro_display.cpp) for the panel, which the EL2 stub drives (screen.h).
 *
 * hvc #0xA5 with x0 = the physical address of a picture shows it: 1080 by 2340 pixels of the panel, PICTURE_PITCH bytes a
 * line, blue first. Or x0 is one of SCREEN_*. The answer in x0 is a set of PICTURE_* flags. */
#ifndef ASTRO_PICTURE_H
#define ASTRO_PICTURE_H

#define SCREEN_CALL 0xA5
#define KEYS_CALL 0xA6 /* the keys that are down: kb_state() in keyboard.h. None while the panel shows the text */
#define KEYS_TAKE 1    /* x0 of KEYS_CALL, else 0: macOS's driver takes the keyboard and its bus over (kext/astro_keyboard.cpp), until a panic. 1: they are its own */
#define SCREEN_CONSOLE 0 /* the text again */
#define SCREEN_ASK 1
#define SCREEN_SLEEP 2
#define SCREEN_WAKE 3
#define SCREEN_TAKE 4     /* macOS's driver takes the panel over, until SCREEN_CONSOLE. PICTURE_WAITS: ask again */
#define SCREEN_SETTINGS 5 /* what the keys have set: the brightness, and in bits 16 and up the row of tones.h */

#define PICTURE_WAITS 1u /* the last one is not on its way yet, so the one before it may still be in use */
#define PICTURE_NONE 2u  /* there is no panel */
#define PICTURE_HARDWARE 4u /* the real one: not in QEMU */

/* PICTURES_PA has room for this many. Nobody else uses that memory. */
#define PICTURES 3u /* one on the panel, one that waits for its turn, one to draw into */
#define PICTURE_BYTES 0xA00000u
/* After them, macOS's pointer, as it lies on the panel. A new image never goes over one that the panel's DMA may be reading. */
#define POINTERS 3u
#define POINTER_SIDE 256u
#define POINTER_BYTES (POINTER_SIDE * POINTER_SIDE * 4u)
#define PICTURES_ALL (PICTURES * PICTURE_BYTES + POINTERS * POINTER_BYTES)
/* The panel, and the same as macOS sees it. macOS draws pictures of other sizes, too, if somebody picks one in System Settings: showing
 * a picture turns it and fits it to the panel. */
#define PANEL_SHORT 1080u
#define PANEL_LONG 2340u
#define DESKTOP_W PANEL_LONG
#define DESKTOP_H PANEL_SHORT
#define PICTURE_PITCH 4352u /* the GPU only draws into lines that start at a multiple of 64 */
#endif
