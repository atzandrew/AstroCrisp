/* keyboard.h on the computer, against a model of the AW9523B and of a matrix without diodes.
 * cc -Wall -Wextra -fsanitize=address,undefined keyboard_test.c && ./a.out */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#define KB_TEST
#define HZ 13000000u
static uint8_t chip[256], keys[8]; /* keys: for each row, the columns that are down */
static int dead, line_low;
static int32_t kb_transfer(uint32_t a, uint32_t b, uint32_t out, uint32_t in, uint64_t hz);
static uint32_t kb_line_low(void) { return (uint32_t)line_low; }
static void kb_clocks_on(void) {}
static void kb_reset_chip(void) {}
#include "keyboard.h"
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static uint8_t rows_now(void) {
    uint8_t columns = (uint8_t)~chip[5] & 0x7f & (uint8_t)~chip[3], rows = 0; /* outputs that are low */
    for (int again = 0; again < 8; again++) /* low goes through every key that is down, in both directions */
        for (int r = 0; r < 8; r++)
            if (keys[r] & columns) rows |= (uint8_t)(1 << r), columns |= keys[r];
    return (uint8_t)~rows;
}
static void line_update(void) { if ((uint8_t)~rows_now() & (uint8_t)~chip[6]) line_low = 1; }
static int32_t kb_transfer(uint32_t a, uint32_t b, uint32_t out, uint32_t in, uint64_t hz) {
    (void)hz;
    if (dead) return -1;
    if (!in) { CHECK(out == 2); chip[a] = (uint8_t)b; line_update(); return 0; }
    CHECK(out == 1 && in == 1);
    if (a == 0x10) return 0x23;
    if (a == 0) { const uint8_t v = rows_now(); line_low = 0; line_update(); return v; }
    return chip[a];
}
static uint64_t now = 1;
static void run(uint32_t ms) { for (uint32_t i = 0; i < ms; i++) now += HZ / 1000u, line_update(), kb_poll(now, HZ); }
static void press(char key, int down) {
    for (int r = 0; r < 8; r++) for (int c = 0; c < 7; c++) if (kb_plain[r][c] == key) {
        if (down) keys[r] |= (uint8_t)(1 << c); else keys[r] &= (uint8_t)~(1 << c);
        return;
    }
    CHECK(!"no such key");
}
static const char *got(void) {
    static char s[80]; int n = 0;
    while (kb_has_input()) s[n++] = kb_getc();
    s[n] = 0; return s;
}
static void expect(char modifier, char key, const char *what) {
    if (modifier) press(modifier, 1), run(30);
    press(key, 1), run(40), press(key, 0), run(40);
    if (modifier) press(modifier, 0), run(30);
    const char *s = got();
    if (strcmp(s, what)) { printf("FAIL: key %d with %d gave '%s', not '%s'\n", key, modifier, s, what); exit(1); }
    CHECK(!kb.active && !line_low);
}
int main(void) {
    kb_start(HZ); CHECK(kb.on); run(50); CHECK(!strcmp(got(), "") && !kb.active);
    for (const char *k = "1234567890qwertyuiopasdfghjklzxcvbnm,. \t\r\\\x7f"; *k; k++) expect(0, *k, (char[]){*k, 0});
    const char *from = "1234567890\\,.qwertyuiopasdfghjklzxcvbnm", *to = "!@#$%^&*()|/?QWERTYUIOPASDFGHJKLZXCVBNM";
    for (int i = 0; from[i]; i++) expect(KB_SHIFT, from[i], (char[]){to[i], 0});
    from = "12567890iopjkl\\m\t", to = "~`<>[]{}+-=_;\":'\033";
    for (int i = 0; from[i]; i++) expect(KB_FN, from[i], (char[]){to[i], 0});
    for (char c = 'a'; c <= 'z'; c++) expect(KB_CTRL, c, (char[]){(char)(c - 96), 0});
    expect(KB_ALT, 'f', "\033f"); expect(KB_FN, '3', "\xc2\xa3"); expect(KB_FN, '4', "\xe2\x82\xac");
    expect(KB_SHIFT, 0x7f, "\033[3~"); expect(0, KB_UP, "\033[A"); expect(0, KB_LEFT, "\033[D"); expect(KB_FN, KB_UP, "\033[5~");
    /* the panel's brightness is not typed, and Fn+Alt+B still is */
    expect(KB_FN, 'b', ""); CHECK(kb.brighter == -1); expect(KB_FN, 'n', ""), expect(KB_FN, 'n', ""); CHECK(kb.brighter == 1); expect(KB_FN, 'g', ""); CHECK(kb.tones == 1 && kb.brighter == 1);
    /* fast typing: the next key goes down before the last one is up */
    press('l', 1), run(20), press('s', 1), run(20), press('l', 0), run(20), press('s', 0), run(30); CHECK(!strcmp(got(), "ls"));
    /* a held key repeats after half a second, 30 times a second */
    press('x', 1), run(1500), press('x', 0), run(50); { const size_t n = strlen(got()); if (n < 24 || n > 32) { printf("FAIL: %zu repeats\n", n); return 1; } }
    run(1000); CHECK(!strcmp(got(), ""));
    /* three corners of a rectangle: no key that nobody pressed */
    press('1', 1), run(20), press('2', 1), run(20), press('u', 1), run(40), press('u', 0), press('1', 0), press('2', 0), run(40);
    CHECK(!strcmp(got(), "12") && kb.ghosts);
    /* macOS's desktop has the keyboard: it is told the keys, and the console gets none, and no repeats of one that was down before */
    CHECK(!kb_state(1)); press('q', 1), run(700); CHECK(kb_state(1) == 2ull << 40 && !strcmp(got(), ""));
    CHECK(!kb_state(0)); press('q', 0), run(40); CHECK(!strcmp(got(), "") && !kb_state(1) && !kb_state(0)); expect(0, 'q', "q");
    /* macOS's driver takes it, and a panic gives it back */
    CHECK(kb_give()); press('w', 1), run(100); CHECK(!strcmp(got(), "") && !kb.active && !kb_state(1)); press('w', 0), run(40);
    kb_take_back(HZ); CHECK(kb.on && !kb.given); run(50); CHECK(!strcmp(got(), "")); expect(0, 'w', "w"); kb_take_back(HZ); expect(0, 'q', "q");
    /* nobody reads: the ring fills up and does not run over */
    for (int i = 0; i < 100; i++) press('a', 1), run(30), press('a', 0), run(30);
    CHECK(strlen(got()) == 64);
    dead = 1, press('a', 1), line_low = 1, run(5000); CHECK(!kb.on);
    puts("ok: every key gives what is printed on it, and nothing else");
}
