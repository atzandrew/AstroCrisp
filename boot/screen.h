/* macOS's console as text on the Astro's panel, drawn by the EL2 stub: from the kernel's first line to a panic.
 *
 * Linux leaves the display on (linux/keep_display.c). The panel has a memory of its own and shows a new picture only when
 * it is sent one: OVL0 reads FB_PA, and the picture goes over RDMA0 and DSI0. The registers and their values are those of
 * the astro-linux618 kernel at work (mtk_disp_ovl.c, mtk_dsi_ddp_trigger()).
 *
 * The text is in landscape: its top is the panel's right edge. After DARK_SECONDS without anything new the picture is
 * black, as this is an OLED. Drawing takes a millisecond at a time, as macOS stands still meanwhile.
 *
 * Once macOS's display driver has a picture (picture.h), that is on the panel and the text only in memory. */
#ifndef ASTRO_SCREEN_H
#define ASTRO_SCREEN_H
#include "font.h"
#include "picture.h"

#define PANEL_W 1080u
#define PANEL_H 2340u
#define PITCH (PANEL_W * 4u)
#define COLUMNS (PANEL_H / 16u)
#define ROWS (PANEL_W / 32u)
#define TOP ((PANEL_W - ROWS * 32u) / 2u)
#define LEFT ((PANEL_H - COLUMNS * 16u) / 2u)
#define INK 0xFFB8C4B8u
#define PAPER 0xFF000000u
#define DARK_SECONDS 60u

static struct {
    uint8_t text[ROWS][COLUMNS], shown[ROWS][COLUMNS]; /* the screen's first line is text[top] */
    uint8_t dirty[ROWS];
    uint32_t top, x, y, escape; /* escape: 1 after ESC, 2 in a sequence that starts with ESC [ */
    uint32_t on, dark, send;
    uint32_t frames, late, done; /* pictures sent; the panel link was still busy; the one before had arrived */
    uint64_t changed, drawn, sent;
    uint64_t picture; /* from macOS, or 0 for the text */
    uint32_t waits, asleep;
    uint32_t level, dim; /* the place in levels[], and whether the panel still has to hear of it */
    uint32_t tone, retone; /* none, or a row of tones[] and one, and whether GAMMA0 still has to get it */
} screen;

/* The panel's brightness, up to its 1023. stage2.sh starts with the middle one */
static const uint16_t levels[] = {40, 80, 114, 180, 256, 360, 512, 720, 1023};
#define FIRST_LEVEL 6u

/* The panel shows medium greys darker than macOS means them: its exponent is about 2.8, not 2.2, by eye on
 * 2026-12-30: stripes of black and white looked like a grey of 200, and with the last of these curves like one of 188, as they should.
 * 1023 * (4 * k / 511) ** (2.2 / exponent), for k from 0 to 128. The last one is on from the start.
 * Fn+G goes on to none, and then through them all */
#define TONES 3u
static const uint16_t tones[TONES][129] = {
    {0, 12, 23, 33, 43, 52, 62, 71, 81, 90, 99, 108, 117, 126, 135, 144, 152, 161, 170, 178,
     187, 195, 204, 212, 221, 229, 238, 246, 254, 263, 271, 279, 288, 296, 304, 312, 320, 329, 337, 345,
     353, 361, 369, 377, 385, 393, 401, 409, 417, 425, 433, 441, 449, 457, 465, 472, 480, 488, 496, 504,
     512, 520, 527, 535, 543, 551, 558, 566, 574, 582, 589, 597, 605, 612, 620, 628, 636, 643, 651, 658,
     666, 674, 681, 689, 697, 704, 712, 719, 727, 734, 742, 750, 757, 765, 772, 780, 787, 795, 802, 810,
     817, 825, 832, 840, 847, 855, 862, 870, 877, 884, 892, 899, 907, 914, 922, 929, 936, 944, 951, 959,
     966, 973, 981, 988, 995, 1003, 1010, 1017, 1023,}, /* 2.4 */
    {0, 17, 30, 43, 55, 66, 77, 88, 98, 108, 119, 128, 138, 148, 158, 167, 176, 186, 195, 204,
     213, 222, 231, 240, 249, 257, 266, 275, 283, 292, 300, 309, 317, 325, 334, 342, 350, 359, 367, 375,
     383, 391, 399, 407, 415, 423, 431, 439, 447, 455, 463, 470, 478, 486, 494, 501, 509, 517, 524, 532,
     540, 547, 555, 562, 570, 578, 585, 593, 600, 607, 615, 622, 630, 637, 645, 652, 659, 667, 674, 681,
     688, 696, 703, 710, 717, 725, 732, 739, 746, 753, 761, 768, 775, 782, 789, 796, 803, 810, 817, 824,
     832, 839, 846, 853, 860, 867, 874, 881, 887, 894, 901, 908, 915, 922, 929, 936, 943, 950, 957, 963,
     970, 977, 984, 991, 998, 1004, 1011, 1018, 1023,}, /* 2.6 */
    {0, 23, 39, 54, 67, 80, 93, 104, 116, 127, 138, 149, 160, 170, 180, 190, 200, 210, 219, 229,
     238, 248, 257, 266, 275, 284, 293, 302, 310, 319, 328, 336, 345, 353, 362, 370, 378, 386, 395, 403,
     411, 419, 427, 435, 443, 451, 458, 466, 474, 482, 490, 497, 505, 512, 520, 528, 535, 543, 550, 558,
     565, 572, 580, 587, 594, 602, 609, 616, 623, 631, 638, 645, 652, 659, 666, 673, 680, 687, 694, 701,
     708, 715, 722, 729, 736, 743, 750, 756, 763, 770, 777, 784, 790, 797, 804, 811, 817, 824, 831, 837,
     844, 851, 857, 864, 870, 877, 883, 890, 897, 903, 910, 916, 923, 929, 935, 942, 948, 955, 961, 968,
     974, 980, 987, 993, 999, 1006, 1012, 1018, 1023,}, /* 2.8 */
};

#ifdef DISPLAY
#define DISP(at) (*(volatile uint32_t *)(uintptr_t)(at))
enum { SPM_STATUS = 0x1000616C, SPM_STATUS_2 = 0x10006170, SPM_DISPLAY = 1 << 20, MUTEX_EN = 0x14001020, LARB0_MMU = 0x14003380,
       LARB1_MMU = 0x14004380, OVL0 = 0x14005000, OVL0_2L = 0x14006000, GAMMA0 = 0x1400C000, DSI_START = 0x14010000, DSI_STATUS = 0x1401000C,
       DSI_MODE = 0x14010014, DSI_CMDQ_SIZE = 0x14010060, DSI_CMDQ = 0x14010200 };
#define DSI_BUSY (1u << 31)
#define DSI_CMD_DONE 2u

static uint32_t display_start(void) {
    const uint32_t power = DISP(SPM_STATUS) & DISP(SPM_STATUS_2);
    log_puts("[EL2] display;");
    log_value("power", power);
    if (!(power & SPM_DISPLAY)) { /* a read from a part without power could hang the bus */
        log_puts(" off\n");
        return 0;
    }
    log_value("ovl0", DISP(OVL0 + 0x2C));
    log_value("path", DISP(OVL0 + 0x24));
    log_value("mutex", DISP(0x14001030));
    log_value("gamma", DISP(GAMMA0 + 0x20u));
    log_value("dsi_mode", DISP(DSI_MODE));
    log_value("dsi_status", DISP(DSI_STATUS));
    log_value("dsi_control", DISP(0x14010018));
    log_puts("\n");
    for (uint32_t i = 0; i < 8u; i++) { /* addresses are physical ones from now on: Linux's tables are gone */
        DISP(LARB0_MMU + 4u * i) &= ~1u;
        DISP(LARB1_MMU + 4u * i) &= ~1u;
    }
    DISP(OVL0_2L + 0x2C) = 0;
    DISP(OVL0 + 0x24) &= ~0xF0u;              /* not compressed */
    DISP(OVL0 + 0x28) = 0xFF000000u;          /* black where there is no layer */
    DISP(OVL0 + 0x30) = 0x21FF;               /* layer 0: 8 bits each of blue, green, red and alpha in memory */
    DISP(OVL0 + 0x38) = PANEL_H << 16 | PANEL_W;
    DISP(OVL0 + 0x3C) = 0;
    DISP(OVL0 + 0x44) = PITCH;
    DISP(OVL0 + 0xF40) = (uint32_t)FB_PA;
    DISP(OVL0 + 0xC0) = 1;
    return 1;
}

/* The tone curve on the way to the panel (Linux: mtk_disp_gamma.c, as on MT8183). 512 entries of 10 bits for each colour; every
 * second one is the difference from the one before it. Not while a picture goes through. */
static uint32_t display_tone(uint32_t tone) {
    if (DISP(DSI_STATUS) & DSI_BUSY) return 0;
    if (tone) {
        const uint16_t *const curve = tones[tone - 1u];
        uint32_t before = 0;
        for (uint32_t i = 0; i < 512u; i++) {
            const uint32_t k = i >> 2, v = (curve[k] * (4u - (i & 3u)) + curve[k + 1u] * (i & 3u) + 2u) / 4u;
            DISP(GAMMA0 + 0x700u + 4u * i) = (i & 1u ? v - before : v) * 0x100401u;
            before = v;
        }
        DISP(GAMMA0 + 0x20u) = (DISP(GAMMA0 + 0x20u) & ~5u) | 2u; /* the curve, which rises */
    } else DISP(GAMMA0 + 0x20u) = (DISP(GAMMA0 + 0x20u) & ~2u) | 1u; /* pixels as they are */
    return 1;
}

/* As Linux's panel driver does it: DCS 51h with the low and the high byte, a long packet */
static uint32_t display_brightness(uint32_t level) {
    if (DISP(DSI_STATUS) & DSI_BUSY) return 0;
    DISP(DSI_CMDQ + 4u) = 0x51u | (level & 0x3FFu) << 8;
    DISP(DSI_CMDQ) = 3u << 16 | 0x3902u;
    DISP(DSI_CMDQ_SIZE) = (DISP(DSI_CMDQ_SIZE) & ~0xFFu) | 2u;
    DISP(DSI_STATUS) = ~DSI_CMD_DONE;
    DISP(DSI_START) = 0;
    DISP(DSI_START) = 1;
    return 1;
}

/* One picture. It takes about 16 ms and nobody waits for it. */
static uint32_t display_send(uint64_t now, uint64_t hz) {
    if (DISP(DSI_STATUS) & DSI_BUSY) {
        if (now - screen.sent < hz / 4u) return 0;
        screen.late++;
    }
    screen.done += (DISP(DSI_STATUS) & DSI_CMD_DONE) != 0;
    DISP(OVL0 + 0xF40) = (uint32_t)(screen.picture ? screen.picture : FB_PA);
    DISP(OVL0 + 0x44) = screen.picture ? PICTURE_PITCH : PITCH;
    DISP(OVL0 + 0x2C) = !screen.dark;
    DISP(MUTEX_EN) = 0;
    DISP(MUTEX_EN) = 1;
    DISP(DSI_CMDQ) = 0x002C3909u; /* DCS write_memory_start, with the picture */
    DISP(DSI_CMDQ_SIZE) = (DISP(DSI_CMDQ_SIZE) & ~0xFFu) | 1u;
    DISP(DSI_STATUS) = ~DSI_CMD_DONE;
    DISP(DSI_START) = 0;
    DISP(DSI_START) = 1;
    return 1;
}
#else
static uint32_t display_start(void) { return 1; }
static uint32_t display_brightness(uint32_t level) { (void)level; return 1; }
static uint32_t display_tone(uint32_t tone) { (void)tone, (void)tones; return 1; }
static uint32_t display_send(uint64_t now, uint64_t hz) { (void)now, (void)hz; return 1; }
#endif

static void screen_cell(uint32_t row, uint32_t column, uint8_t c) {
    const uint16_t *const glyph = font[c - 32u];
    uintptr_t line = FB_PA + (uintptr_t)(LEFT + column * 16u) * PITCH + (PANEL_W - TOP - (row + 1u) * 32u) * 4u;
    for (uint32_t bit = 0x8000u; bit; bit >>= 1, line += PITCH) {
        volatile uint64_t *to = (volatile uint64_t *)line;
        for (uint32_t y = 32; y; y -= 2u)
            *to++ = (glyph[y - 1u] & bit ? INK : PAPER) | (uint64_t)(glyph[y - 2u] & bit ? INK : PAPER) << 32;
    }
}

static void screen_start(uint64_t now) {
    for (uint32_t row = 0; row < ROWS; row++)
        for (uint32_t i = 0; i < COLUMNS; i++) screen.text[row][i] = screen.shown[row][i] = ' ';
    screen.level = FIRST_LEVEL;
    screen.tone = TONES, screen.retone = 1;
    screen.on = display_start();
    if (!screen.on) return;
    for (uintptr_t at = FB_PA; at < FB_PA + PANEL_H * PITCH; at += 8u) *(volatile uint64_t *)at = (uint64_t)PAPER << 32 | PAPER;
    screen.send = 1;
    screen.changed = now;
}

static void screen_new_text(uint64_t now) {
    if (!screen.picture) screen.changed = now;
}

static void screen_putc(uint8_t c, uint64_t now) {
    if (screen.escape) { /* colours and the like: left out */
        if (screen.escape == 1u) screen.escape = c == '[' ? 2u : 0;
        else if (c >= 0x40u && c < 0x7Fu) screen.escape = 0;
        return;
    }
    switch (c) {
    case 0x1B: screen.escape = 1; return;
    case '\r': screen.x = 0; return;
    case '\b': screen.x -= screen.x != 0; return;
    case '\t': screen.x = (screen.x + 8u) & ~7u; return;
    case '\n': break;
    default:
        if (c < 32u || c > 126u) return;
        if (screen.x < COLUMNS) {
            screen.text[(screen.top + screen.y) % ROWS][screen.x++] = c;
            screen.dirty[screen.y] = 1;
            screen_new_text(now);
            return;
        }
        screen.x = 0;
    }
    if (screen.y + 1u < ROWS) screen.y++;
    else {
        for (uint32_t i = 0; i < COLUMNS; i++) screen.text[screen.top][i] = ' ';
        screen.top = (screen.top + 1u) % ROWS;
        for (uint32_t i = 0; i < ROWS; i++) screen.dirty[i] = 1;
    }
    screen_new_text(now);
    if (c != '\n') screen_putc(c, now);
}

#ifdef KEYBOARD
static void screen_brighter(int32_t steps) {
    for (; steps > 0 && screen.level + 1u < sizeof levels / sizeof levels[0]; steps--) screen.level++, screen.dim = 1;
    for (; steps < 0 && screen.level; steps++) screen.level--, screen.dim = 1;
}
#endif

/* To be called often. Draws what is new, for a millisecond in five at most, and sends 20 pictures per second at most */
static void screen_poll(uint64_t now, uint64_t hz) {
    if (!screen.on) return;
    if (screen.dim && display_brightness(levels[screen.level])) {
        screen.dim = 0;
        return; /* the link is busy with it */
    }
    if (screen.retone && display_tone(screen.tone)) screen.retone = 0, screen.send = 1;
    if (now - screen.drawn >= hz / 200u) {
        for (uint32_t row = 0; row < ROWS; row++) {
            if (!screen.dirty[row]) continue;
            uint32_t column = 0;
            for (; column < COLUMNS; column++) {
                const uint8_t c = screen.text[(screen.top + row) % ROWS][column];
                if (c == screen.shown[row][column]) continue;
                screen_cell(row, column, c);
                screen.shown[row][column] = c;
                if (!screen.picture) screen.send = 1;
                if (ticks() - now > hz / 1000u) goto enough;
            }
            screen.dirty[row] = 0;
        }
    enough:
        screen.drawn = ticks();
    }
    const uint32_t dark = screen.asleep || (now - screen.changed > hz * DARK_SECONDS && now > screen.changed);
    if (dark != screen.dark) screen.dark = dark, screen.send = 1;
    if (!screen.send || (!screen.picture && now - screen.sent < hz / 20u)) return;
    __asm__ volatile("dsb sy");
    if (!display_send(now, hz)) return;
    screen.send = screen.waits = 0;
    screen.frames++;
    screen.sent = now;
}

static void screen_text_again(uint64_t now) {
    if (!screen.picture) return;
    screen.picture = 0;
    screen.waits = screen.asleep = 0;
    screen.send = 1;
    screen.changed = now;
}

/* hvc #SCREEN_CALL */
static uint64_t screen_call(uint64_t what, uint64_t now, uint64_t hz) {
    if (!screen.on) return PICTURE_NONE;
    if (what == SCREEN_CONSOLE) screen_text_again(now);
    else if (what == SCREEN_SLEEP) screen.asleep = 1;
    else if (what == SCREEN_WAKE) screen.asleep = 0, screen.changed = now;
    else if (what >= PICTURES_PA && what <= PICTURES_PA + (PICTURES - 1u) * PICTURE_BYTES && !(what & 0xFFFu)) {
        screen.picture = what;
        screen.waits = screen.send = 1;
        screen.changed = now;
    }
    screen_poll(now, hz);
    return screen.waits ? PICTURE_WAITS : 0;
}

/* Before a reset or after a stop: all of it, and time to look at it */
static void screen_finish(uint32_t seconds) {
    const uint64_t hz = READ(cntfrq_el0), end = ticks() + hz * seconds;
    if (!screen.on) return;
    screen_text_again(ticks());
    while (ticks() < end) screen_poll(ticks(), hz);
}
#endif
