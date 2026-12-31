/* The panel from no power to ready, and back: for macOS's driver (kext/astro_panel.cpp) and for the EL2 stub (screen.h), which has to show a panic
 * even when macOS has switched the panel off. In steps, so that each can wait in its own way.
 *
 * Order and times are those of the panel's driver in astro-linux618, which has them from the Astro's Android kernel. GPIO87 and GPIO88 switch the
 * panel's supplies and GPIO42 is its reset; the PMIC has no part in it.
 *
 * Whoever includes this has panel_get(at) and panel_put(at, value) for DSI0, and panel_pin(pin, high). */
#ifndef ASTRO_PANEL_H
#define ASTRO_PANEL_H
#include "panel_settings.h"

enum { PANEL_RESET = 42, PANEL_SUPPLY_1 = 87, PANEL_SUPPLY_2 = 88 };
enum { PANEL_LINK = 0x18, PANEL_LINK_RUNS = 0x1023C, PANEL_LINK_SETS_UP = 0x1007C }; /* four lanes; the second without end packets */

struct panel_steps {
    uint32_t step, at; /* at: in panel_settings */
};

static inline void panel_go(uint32_t words) {
    panel_put(0x60, (panel_get(0x60) & ~0xffu) | words);
    panel_put(0x0c, ~2u); /* done: a 0 clears it */
    panel_put(0x00, 0);
    panel_put(0x00, 1);
}

/* In low power mode, which the panel understands at any time */
static inline void panel_packet(const uint8_t *bytes, uint32_t count) {
    const uint32_t dcs = bytes[0] < 0xb0u;
    if (count <= 2u) {
        const uint32_t type = dcs ? (count == 1u ? 0x05u : 0x15u) : (count == 1u ? 0x13u : 0x23u);
        panel_put(0x200, type << 8 | (uint32_t)bytes[0] << 16 | (count == 2u ? (uint32_t)bytes[1] << 24 : 0));
        panel_go(1);
        return;
    }
    for (uint32_t i = 0; i < count; i += 4u) {
        uint32_t word = 0;
        for (uint32_t k = 0; k < 4u && i + k < count; k++) word |= (uint32_t)bytes[i + k] << (8u * k);
        panel_put(0x204u + i, word);
    }
    panel_put(0x200, count << 16 | (dcs ? 0x3900u : 0x2900u) | 2u);
    panel_go(1u + (count + 3u) / 4u);
}

/* One step. The link has to be idle. Returns the microseconds to wait, once it is idle again, before the next step, or PANEL_READY after the last.
 * The link is as for pictures then, and the panel is awake but not lit: that takes a picture and command 29h */
#define PANEL_READY 0xffffffffu
static inline uint32_t panel_on(struct panel_steps *s) {
    static const uint8_t tear[] = {0x35, 0x00}, wake[] = {0x11};
    switch (s->step) {
    case 0: /* the lanes from ground to rest, the clock lane too */
        panel_put(PANEL_LINK, PANEL_LINK_SETS_UP);
        panel_put(0x10, panel_get(0x10) | 4u);
        panel_put(0x10, panel_get(0x10) & ~4u);
        for (uint32_t at = 0x104; at <= 0x108u; at += 4u) {
            panel_put(at, panel_get(at) & ~3u);
            panel_put(at, panel_get(at) | 4u);
            panel_put(at, panel_get(at) & ~4u);
        }
        s->at = 0;
        s->step = 1;
        return 1000;
    case 1: panel_pin(PANEL_SUPPLY_1, 1); s->step = 2; return 2000;
    case 2: panel_pin(PANEL_SUPPLY_2, 1); panel_pin(PANEL_RESET, 0); s->step = 3; return 15000;
    case 3: panel_pin(PANEL_RESET, 1); s->step = 4; return 1000;
    case 4: panel_pin(PANEL_RESET, 0); s->step = 5; return 10000;
    case 5: panel_pin(PANEL_RESET, 1); s->step = 6; return 10000;
    case 6:
        if (panel_settings[s->at]) {
            panel_packet(panel_settings + s->at + 1u, panel_settings[s->at]);
            s->at += 1u + panel_settings[s->at];
            return 0;
        }
        panel_packet(tear, 2);
        s->step = 7;
        return 0;
    case 7: panel_packet(wake, 1); s->step = 8; return 200000;
    default:
        panel_put(PANEL_LINK, PANEL_LINK_RUNS);
        panel_put(0x104, panel_get(0x104) | 1u); /* the clock lane runs */
        return PANEL_READY;
    }
}

static inline uint32_t panel_off(struct panel_steps *s) {
    static const uint8_t dark[] = {0x28}, sleep[] = {0x10};
    switch (s->step) {
    case 0: panel_packet(dark, 1); s->step = 1; return 50000;
    case 1: panel_packet(sleep, 1); s->step = 2; return 150000;
    case 2: /* no lane may feed a panel without supplies */
        panel_put(0x104, panel_get(0x104) & ~1u);
        panel_put(PANEL_LINK, 0);
        panel_pin(PANEL_RESET, 0);
        panel_pin(PANEL_SUPPLY_2, 0);
        s->step = 3;
        return 1000;
    default: panel_pin(PANEL_SUPPLY_1, 0); return PANEL_READY;
    }
}
#endif
