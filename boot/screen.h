/* macOS's console as text on the Astro's panel, drawn by the EL2 stub: from the kernel's first line to a panic.
 *
 * Linux leaves the display on (linux/keep_display.c). The panel has a memory of its own and shows a new picture only when
 * it is sent one: OVL0 reads FB_PA, and the picture goes over RDMA0 and DSI0. The registers and their values are those of
 * the astro-linux618 kernel at work (mtk_disp_ovl.c, mtk_dsi_ddp_trigger()).
 *
 * The text is in landscape: its top is the panel's right edge. After DARK_SECONDS without anything new the picture is
 * black, as this is an OLED. Drawing takes a millisecond at a time, as macOS stands still meanwhile. A picture is of one moment and
 * is sent when all of it is drawn: text that comes faster than that jumps by some lines.
 *
 * Once macOS's display driver has a picture (picture.h), that is on the panel and the text only in memory. */
#ifndef ASTRO_SCREEN_H
#define ASTRO_SCREEN_H
#include "font.h"
#include "picture.h"
#include "tones.h"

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
    uint8_t next[ROWS][COLUMNS]; /* what is being drawn: the text of one moment */
    uint32_t fresh, drawing, row, column; /* text that is not in next[] yet; next[] is not all drawn; how far that is */
    uint32_t top, x, y, escape; /* escape: 1 after ESC, 2 in a sequence that starts with ESC [ */
    uint32_t on, dark, send;
    uint32_t frames, late, done; /* pictures sent; the panel link was still busy; the one before had arrived */
    uint64_t changed, drawn, sent;
    uint64_t spent; /* on drawing the pictures so far */
    uint64_t picture; /* from macOS, or 0 for the text */
    uint32_t waits, asleep;
    uint32_t owned; /* macOS's driver has the panel and everything on the way to it (kext/astro_panel.cpp). Only the text in memory is ours */
    uint32_t off;   /* after that: 4 the panel may be off, 3 it starts from nothing, 2 it only has to be switched on, 1 it is on its way */
    uint32_t step, at, pause; /* of that start */
    uint32_t level, dim; /* the place in levels[], and whether the panel still has to hear of it */
    uint32_t tone, retone; /* none, or a row of tones[] and one, and whether GAMMA0 still has to get it */
} screen;

/* The panel's brightness, up to its 1023. stage2.sh starts with the middle one */
static const uint16_t levels[] = {40, 80, 114, 180, 256, 360, 512, 720, 1023};
#define FIRST_LEVEL 6u

#ifdef DISPLAY
#define DISP(at) (*(volatile uint32_t *)(uintptr_t)(at))
enum { SPM_STATUS = 0x1000616C, SPM_STATUS_2 = 0x10006170, SPM_DISPLAY = 1 << 20, MUTEX_EN = 0x14001020, LARB0_MMU = 0x14003380,
       LARB1_MMU = 0x14004380, OVL0 = 0x14005000, OVL0_2L = 0x14006000, GAMMA0 = 0x1400C000, DSI_START = 0x14010000, DSI_STATUS = 0x1401000C,
       DSI_MODE = 0x14010014, DSI_CMDQ_SIZE = 0x14010060, DSI_CMDQ = 0x14010200 };
#define DSI_BUSY (1u << 31)
#define PINS 0x10005000u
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
        for (uint32_t i = 0; i < 512u; i++) DISP(GAMMA0 + 0x700u + 4u * i) = tone_entry(tone, i);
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

static uint32_t display_command(uint32_t dcs) {
    if (DISP(DSI_STATUS) & DSI_BUSY) return 0;
    DISP(DSI_CMDQ) = dcs << 16 | 0x0500u;
    DISP(DSI_CMDQ_SIZE) = (DISP(DSI_CMDQ_SIZE) & ~0xFFu) | 1u;
    DISP(DSI_STATUS) = ~DSI_CMD_DONE;
    DISP(DSI_START) = 0;
    DISP(DSI_START) = 1;
    return 1;
}

static uint32_t display_busy(void) { return (DISP(DSI_STATUS) & DSI_BUSY) != 0; }

static uint32_t panel_get(uint32_t at) { return DISP(0x14010000u + at); }
static void panel_put(uint32_t at, uint32_t value) { DISP(0x14010000u + at) = value; }
static void panel_pin(uint32_t pin, uint32_t high) { DISP(PINS + 0x100u + pin / 32u * 16u + (high ? 4u : 8u)) = 1u << pin % 32u; }
#include "panel.h"

/* macOS may have taken the panel's power. A little at a time; `off` is 0 when it is lit again */
static void display_wake(uint64_t now, uint64_t hz) {
    if (DISP(DSI_STATUS) & DSI_BUSY || now - screen.sent < hz / 1000000u * screen.pause) return;
    screen.pause = 0;
    screen.sent = now;
    if (screen.off == 4u) {
        const uint32_t powered = DISP(PINS + 0x100u + PANEL_SUPPLY_2 / 32u * 16u) >> PANEL_SUPPLY_2 % 32u & 1u;
        screen.step = screen.at = 0;
        screen.off = powered ? 2u : 3u;
    }
    if (screen.off == 3u) {
        struct panel_steps steps = {screen.step, screen.at};
        const uint32_t us = panel_on(&steps);
        screen.step = steps.step, screen.at = steps.at;
        if (us == PANEL_READY) screen.off = 1, log_puts("[EL2] the panel had no power and has started again\n");
        else screen.pause = us;
    } else if (screen.off == 2u && display_command(0x11u)) screen.off = 1, screen.pause = 200000u;
    else if (screen.off == 1u && display_command(0x29u)) screen.off = 0;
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
static uint32_t display_busy(void) { return 0; }
static uint32_t display_brightness(uint32_t level) { (void)level; return 1; }
static uint32_t display_tone(uint32_t tone) { (void)tone, (void)tones; return 1; }
static void display_wake(uint64_t now, uint64_t hz) { (void)now, (void)hz, screen.off = 0; }
static uint32_t display_send(uint64_t now, uint64_t hz) { (void)now, (void)hz; return 1; }
#endif

/* The font lies in memory without a cache, where a read takes as long as many pixels: so each letter is read once, in eight pieces */
static void screen_cell(uint32_t row, uint32_t column, uint8_t c) {
    const uint64_t *const glyph = (const uint64_t *)(const void *)font[c - 32u];
    const uint64_t a = glyph[7], b = glyph[6], d = glyph[5], e = glyph[4], f = glyph[3], g = glyph[2], h = glyph[1], k = glyph[0];
    uintptr_t line = FB_PA + (uintptr_t)(LEFT + column * 16u) * PITCH + (PANEL_W - TOP - (row + 1u) * 32u) * 4u;
    for (uint32_t bit = 16; bit--; line += PITCH) {
        volatile uint64_t *to = (volatile uint64_t *)line;
#define TWO_(rows, high) (((rows) >> ((high) * 16u + bit) & 1u ? INK : PAPER) | (uint64_t)((rows) >> ((high) * 16u - 16u + bit) & 1u ? INK : PAPER) << 32)
#define FOUR_(rows) to[0] = TWO_(rows, 3u), to[1] = TWO_(rows, 1u), to += 2
        FOUR_(a), FOUR_(b), FOUR_(d), FOUR_(e), FOUR_(f), FOUR_(g), FOUR_(h), FOUR_(k);
#undef FOUR_
#undef TWO_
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
            screen.fresh = 1;
            screen_new_text(now);
            return;
        }
        screen.x = 0;
    }
    if (screen.y + 1u < ROWS) screen.y++;
    else {
        for (uint32_t i = 0; i < COLUMNS; i++) screen.text[screen.top][i] = ' ';
        screen.top = (screen.top + 1u) % ROWS;
        screen.fresh = 1;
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

static void screen_draw(uint64_t now, uint64_t hz) {
    if (!screen.drawing) {
        if (!screen.fresh || (!screen.owned && !screen.picture && (screen.send || (display_busy() && now - screen.sent < hz / 4u)))) return; /* the last one is still to be sent, or on its way */
        for (uint32_t row = 0; row < ROWS; row++)
            for (uint32_t i = 0; i < COLUMNS; i++) screen.next[row][i] = screen.text[(screen.top + row) % ROWS][i];
        screen.fresh = screen.row = screen.column = 0;
        screen.drawing = 1;
    }
    for (; screen.row < ROWS; screen.row++, screen.column = 0)
        for (; screen.column < COLUMNS; screen.column++) {
            const uint8_t c = screen.next[screen.row][screen.column];
            if (c == screen.shown[screen.row][screen.column]) continue;
            if (ticks() - now > hz / 1000u) goto enough;
            screen_cell(screen.row, screen.column, c);
            screen.shown[screen.row][screen.column] = c;
            if (!screen.picture) screen.send = 1;
        }
    screen.drawing = 0;
enough:
    screen.drawn = ticks();
    screen.spent += screen.drawn - now;
}

/* To be called often. Draws what is new, for a millisecond in five at most, and sends 20 pictures per second at most */
static void screen_poll(uint64_t now, uint64_t hz) {
    if (!screen.on) return;
    if (!screen.owned && screen.off) return display_wake(now, hz);
    if (!screen.owned && screen.dim && display_brightness(levels[screen.level])) {
        screen.dim = 0;
        return; /* the link is busy with it */
    }
    if (!screen.owned && screen.retone && display_tone(screen.tone)) screen.retone = 0, screen.send = 1;
    if (now - screen.drawn >= hz / 200u) screen_draw(now, hz);
    if (screen.owned) return;
    const uint32_t dark = screen.asleep || (now - screen.changed > hz * DARK_SECONDS && now > screen.changed);
    if (dark != screen.dark) screen.dark = dark, screen.send = 1;
    if (!screen.send || (screen.drawing && !screen.picture) || (!screen.picture && now - screen.sent < hz / 20u)) return;
    __asm__ volatile("dsb sy");
    if (!display_send(now, hz)) return;
    screen.send = screen.waits = 0;
    screen.frames++;
    screen.sent = now;
}

static void screen_text_again(uint64_t now) {
    if (!screen.picture) return;
    screen.picture = 0;
    if (screen.owned) screen.off = 4, screen.pause = 0;
    screen.waits = screen.asleep = screen.owned = 0;
    screen.send = screen.dim = screen.retone = 1;
    screen.changed = now;
}

/* hvc #SCREEN_CALL */
static uint64_t screen_call(uint64_t what, uint64_t now, uint64_t hz) {
    if (!screen.on) return PICTURE_NONE;
    if (what == SCREEN_CONSOLE) screen_text_again(now);
    else if (what == SCREEN_SETTINGS) return levels[screen.level] | (uint64_t)screen.tone << 16;
    else if (what == SCREEN_TAKE) {
#ifdef DISPLAY
        if (DISP(DSI_STATUS) & DSI_BUSY || screen.off || screen.dim || screen.retone) return screen_poll(now, hz), PICTURE_WAITS;
        screen.owned = 1;
        screen.picture = PICTURES_PA;
        log_puts("[EL2] macOS takes the panel; the console so far:");
        log_value("pictures", screen.frames);
        log_value("drawing_us", screen.spent / (hz / 1000000u));
        log_value("since_start_us", now / (hz / 1000000u));
        log_puts("\n");
        return PICTURE_HARDWARE;
#else
        screen.picture = PICTURES_PA;
        return 0;
#endif
    } else if (what == SCREEN_SLEEP) screen.asleep = 1;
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
    while (ticks() < end) {
        screen_poll(ticks(), hz);
#ifdef USB_PA
        usb_poll(ticks(), hz); /* the last lines for the computer on the cable */
#endif
    }
}
#endif
