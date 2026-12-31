/* The Astro's keyboard as input for the console: a matrix of 8 rows and 7 columns on an AW9523B at 0x5b of i2c8.
 *
 * The chip pulls its interrupt line (GPIO2) low when a key goes down. That line is all there is to look at while nobody
 * types. As long as a key is down, the matrix is read every 10 ms, which takes about 1.5 ms: one column is an output and
 * low, and the rows that are low, too, have a key down there.
 *
 * What the keys give is what is printed on them (Planet's US layout). Fn+Tab is Escape, which has no key of its own.
 * Fn+B makes the panel darker and Fn+N brighter, for the console and for macOS's desktop, and Fn+G changes its greys
 * (kext/keys.hpp leaves them out).
 *
 * i2c8 has several channels. The one for the processor is at base + 0x100. Its FIFO is enough here, without DMA. Its
 * clock is behind two others, and Linux switches all three off between transfers. They have to come on from the outside
 * in: any access to the inner ones without the outer ones blocks the processor core and needs a reset. */
#ifndef KEYBOARD_H
#define KEYBOARD_H
#include <stdint.h>

#define KB_ROWS 8u
#define KB_COLUMNS 7u

static struct {
    uint8_t down[KB_COLUMNS]; /* a bit for each row */
    char ring[64];
    uint32_t put, get;
    uint32_t on, active, errors, failed, keys, ghosts, id, tries, result;
    uint32_t repeat_row, repeat_column, repeating;
    int32_t brighter; /* presses of Fn+N, less those of Fn+B, that screen.h has not seen */
    uint32_t tones; /* presses of Fn+G, the same way */
    uint32_t macos; /* its desktop has the keyboard, not the console */
    uint32_t given; /* macOS's own driver has it (kb_give()) */
    uint64_t next, repeat_at;
} kb;

#ifndef KB_TEST
#define KB_REG32(pa) (*(volatile uint32_t *)(uintptr_t)(pa))
#define KB_I2C(offset) (*(volatile uint16_t *)(uintptr_t)(0x11d01100u + (offset)))
#define KB_FIFO (*(volatile uint8_t *)(uintptr_t)0x11d01100u)
#define KB_NOW() ticks()

static void kb_wait(uint32_t us) {
    for (const uint64_t end = KB_NOW() + us * 13u; KB_NOW() < end;) {}
}

static void kb_reset_chip(void) { /* GPIO5, low for 5 ms */
    KB_REG32(0x10005108u) = 1u << 5;
    kb_wait(5000);
    KB_REG32(0x10005104u) = 1u << 5;
    kb_wait(5000);
}

static void kb_clocks_on(void) {
    KB_REG32(0x100000b8u) = 1u << 15; /* i2c_sel; 124.8 MHz from the PLL that USB uses, too */
    KB_REG32(0x10000008u) = 1u << 10;
    __asm__ volatile("dsb sy");
    (void)KB_REG32(0x100000b0u);
    KB_REG32(0x10001084u) = 1u << 11; /* infra_i2c0 */
    __asm__ volatile("dsb sy");
    (void)KB_REG32(0x10001090u);
    KB_REG32(0x11d03e04u) = 1u << 1; /* i2c8 */
    __asm__ volatile("dsb sy");
    (void)KB_REG32(0x11d03e00u);
    /* The controller from a known state, then 400 kHz, open drain: as Linux has it */
    KB_I2C(0x24) = 0;
    KB_I2C(0x50) = 0x21;
    kb_wait(10);
    KB_I2C(0x50) = 0;
    KB_I2C(0x34) = 3;
    KB_I2C(0x48) = 0;
    KB_I2C(0x20) = 0x419;
    KB_I2C(0x2c) = 0x123;
    KB_I2C(0x28) = 0x5801;
    KB_I2C(0x3c) = 0x100a;
}

static uint32_t kb_line_low(void) { return !(KB_REG32(0x10005200u) >> 2 & 1u); }

/* One write of `out` bytes, then a read of `in` (0 or 1). Returns the byte, or 0 for a write, or -1. */
static int32_t kb_transfer(uint32_t a, uint32_t b, uint32_t out, uint32_t in, uint64_t hz) {
    KB_I2C(0x10) = (uint16_t)(0x28u | (in ? 0x12u : 0u)); /* CONTROL: no DMA; with a read, a restart and a change of direction */
    KB_I2C(0x04) = 0x5b << 1;
    KB_I2C(0x0c) = 0x1f; /* old results */
    KB_I2C(0x08) = 0;    /* no interrupt */
    KB_I2C(0x38) = 1;    /* the FIFO is empty */
    KB_I2C(0x14) = (uint16_t)out;
    if (in) KB_I2C(0x44) = (uint16_t)in;
    KB_I2C(0x18) = in ? 2 : 1;
    KB_FIFO = (uint8_t)a;
    if (out > 1u) KB_FIFO = (uint8_t)b;
    KB_I2C(0x24) = 1;
    uint32_t result;
    for (const uint64_t end = KB_NOW() + hz / 500u; !((result = KB_I2C(0x0c)) & 0xfu);)
        if (KB_NOW() >= end) {
            kb.result = 0x10000u;
            KB_I2C(0x50) = 1; /* reset the controller's state, not its settings */
            KB_I2C(0x50) = 0;
            return -1;
        }
    KB_I2C(0x0c) = (uint16_t)result;
    kb.result = result;
    if ((result & 0xfu) != 1u) return -1;
    return in ? KB_FIFO : 0;
}
#endif


enum { KB_ALT = 1, KB_FN, KB_SHIFT, KB_CTRL, KB_LEFT, KB_DOWN, KB_UP, KB_RIGHT };
static const char kb_plain[KB_ROWS][KB_COLUMNS + 1] = {
    "1234567", "uwyteqr", "sd\tfgah", "zcnxvb\3", {',', KB_ALT, 'm', KB_FN, ' ', '.', KB_CTRL},
    {'\\', KB_LEFT, KB_DOWN, KB_SHIFT, KB_UP, KB_RIGHT, 'l'}, {'8', '9', 0x7f, 'p', 'o', '\r', '0'}, {'j', 'k', 'i'},
};

static void kb_put(const char *s) {
    for (; *s && kb.put - kb.get < sizeof kb.ring; s++) kb.ring[kb.put++ % sizeof kb.ring] = *s;
}

static uint32_t kb_held(char modifier) {
    for (uint32_t r = 0; r < KB_ROWS; r++)
        for (uint32_t c = 0; c < KB_COLUMNS; c++)
            if (kb_plain[r][c] == modifier && kb.down[c] >> r & 1u) return 1;
    return 0;
}

static char kb_pick(char c, const char *from, const char *to) {
    for (uint32_t i = 0; from[i]; i++)
        if (from[i] == c) return to[i];
    return 0;
}

static uint32_t kb_is_modifier(char c) { return c >= KB_ALT && c <= KB_CTRL; }

static void kb_type(char c) {
    const uint32_t shift = kb_held(KB_SHIFT), fn = kb_held(KB_FN);
    char s[3] = {0, 0, 0};
    if (c >= KB_LEFT && c <= KB_RIGHT) {
        static const char *const plain[] = {"\033[D", "\033[B", "\033[A", "\033[C"};
        static const char *const with_fn[] = {"\033[H", "\033[6~", "\033[5~", "\033[F"};
        kb_put((fn ? with_fn : plain)[c - KB_LEFT]);
        return;
    }
    if (shift && c == 0x7f) {
        kb_put("\033[3~");
        return;
    }
    if (fn && (c == '3' || c == '4')) {
        kb_put(c == '3' ? "\xc2\xa3" : "\xe2\x82\xac"); /* pound, euro */
        return;
    }
    if (fn) {
        const char other = kb_pick(c, "12567890iopjkl\\m\t", "~`<>[]{}+-=_;\":'\033");
        if (other) c = other;
    } else if (shift) {
        const char other = kb_pick(c, "1234567890\\,.", "!@#$%^&*()|/?");
        if (other) c = other;
        else if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    }
    if (kb_held(KB_CTRL)) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '[' && c <= '_')) c = (char)(c & 31);
        else if (c == ' ') return; /* a NUL ends nothing here */
    }
    if (kb_held(KB_ALT)) s[0] = '\033', s[1] = c;
    else s[0] = c;
    kb_put(s);
}

/* The keys have no diodes, so three keys at the corners of a rectangle look like four. Then the state from before stays
 * until it is clear again. Ctrl and the left Shift share a column, so Ctrl+Shift with a
 * key of their rows is lost. */
static uint32_t kb_unclear(const uint8_t *now) {
    for (uint32_t a = 0; a < KB_COLUMNS; a++)
        for (uint32_t b = a + 1u; b < KB_COLUMNS; b++) {
            const uint32_t both = now[a] & now[b];
            if (both & (both - 1u)) return 1;
        }
    return 0;
}

static void kb_idle(uint64_t hz) {
    /* All columns low, so that any key pulls the line; reading both ports lets go of it */
    kb.errors += kb_transfer(5, 0, 2, 0, hz) < 0;
    kb.errors += kb_transfer(6, 0, 2, 0, hz) < 0;
    kb.errors += kb_transfer(1, 0, 1, 1, hz) < 0;
    kb.errors += kb_transfer(0, 0, 1, 1, hz) < 0;
    kb.active = 0;
}

static void kb_scan(uint64_t now, uint64_t hz) {
    uint8_t state[KB_COLUMNS];
    uint32_t any = 0;
    kb.next = now + hz / 100u;
    if (!kb.active) kb.errors += kb_transfer(6, 0xff, 2, 0, hz) < 0; /* the line stays quiet while the columns change */
    kb.active = 1;
    for (uint32_t c = 0; c < KB_COLUMNS; c++) {
        if (kb_transfer(5, 0x7fu & ~(1u << c), 2, 0, hz) < 0) goto error;
        const int32_t rows = kb_transfer(0, 0, 1, 1, hz);
        if (rows < 0) goto error;
        any |= state[c] = (uint8_t)~rows;
    }
    kb.failed = 0;
    if (kb_unclear(state)) {
        kb.ghosts++;
        return;
    }
    uint8_t before[KB_COLUMNS];
    for (uint32_t c = 0; c < KB_COLUMNS; c++) before[c] = kb.down[c], kb.down[c] = state[c];
    if (!(kb.down[kb.repeat_column] >> kb.repeat_row & 1u)) kb.repeating = 0;
    for (uint32_t c = 0; c < KB_COLUMNS; c++)
        for (uint32_t r = 0; r < KB_ROWS; r++) {
            const char key = kb_plain[r][c];
            if (!((state[c] & ~before[c]) >> r & 1u) || !key || kb_is_modifier(key)) continue;
            kb.keys++;
            if ((key == 'b' || key == 'n' || key == 'g') && kb_held(KB_FN) && !kb_held(KB_ALT)) {
                if (key == 'g') kb.tones++;
                else kb.brighter += key == 'n' ? 1 : -1;
                continue;
            }
            if (kb.macos) continue;
            kb_type(key);
            kb.repeating = 1, kb.repeat_row = r, kb.repeat_column = c, kb.repeat_at = now + hz / 2u;
        }
    if (kb.macos) kb.repeating = 0;
    if (kb.repeating && now >= kb.repeat_at) {
        kb_type(kb_plain[kb.repeat_row][kb.repeat_column]);
        kb.repeat_at = now + hz / 30u;
    }
    if (!any) kb_idle(hz);
    return;
error:
    /* A chip that does not answer 20 times in a row is left alone, so that it does not slow macOS down for ever */
    kb.errors++;
    if (++kb.failed > 20u) kb.on = 0;
    kb.next = now + hz / 10u;
}

static void kb_start(uint64_t hz) {
    kb_clocks_on();
    kb_reset_chip();
    for (uint32_t i = 0; i < 5u && kb.id != 0x23u; i++) kb.tries++, kb.id = (uint32_t)kb_transfer(0x10, 0, 1, 1, hz);
    if (kb.id != 0x23u) return;
    static const uint8_t setup[][2] = {{0x7f, 0}, {4, 0xff}, {3, 0}, {7, 0xff}}; /* reset; rows in, columns low, no interrupt from columns */
    for (uint32_t i = 0; i < 4u; i++) kb.errors += kb_transfer(setup[i][0], setup[i][1], 2, 0, hz) < 0;
    kb_idle(hz);
    kb.on = 1;
}

static void kb_poll(uint64_t now, uint64_t hz) {
    if (!kb.on || now < kb.next || (!kb.active && !kb_line_low())) return;
    kb_scan(now, hz);
}

/* The keys that are down, for macOS's desktop: a byte for each column, a bit for each row. While it is asked, nothing goes to the console */
static uint64_t kb_state(uint32_t desktop) {
    uint64_t all = 0;
    kb.macos = desktop;
    for (uint32_t c = 0; desktop && c < KB_COLUMNS; c++) all |= (uint64_t)kb.down[c] << 8u * c;
    return all;
}

/* macOS's driver takes the chip and its bus over. No transfer is under way here: each one is waited for. 0: there is no keyboard to give */
static uint32_t kb_give(void) {
    if (kb.id != 0x23u) return 0;
    kb.on = 0, kb.given = 1, kb.repeating = 0, kb.get = kb.put;
    for (uint32_t c = 0; c < KB_COLUMNS; c++) kb.down[c] = 0;
    return 1;
}

/* After a panic, whatever state it is in: the bus, the controller and the chip start again */
static void kb_take_back(uint64_t hz) {
    if (!kb.given) return;
    kb.given = kb.id = kb.macos = kb.active = kb.failed = 0;
    kb.next = 0;
    kb_start(hz);
}

static uint32_t kb_has_input(void) { return kb.put != kb.get; }
static char kb_getc(void) { return kb.ring[kb.get++ % sizeof kb.ring]; }
#endif
