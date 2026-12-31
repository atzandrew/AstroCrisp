/* screen.h on the computer: every picture that is sent has to be the text of one moment, also while text pours in.
 * cc -Wall -Wextra -fsanitize=address,undefined screen_test.c && ./a.out */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define HZ 13000000u
static uint32_t memory[2340u * 1080u] __attribute__((aligned(16)));
#define FB_PA ((uintptr_t)memory)
#define READ(what) ((uint64_t)HZ)
#define PICTURES_PA 0x80000000u
static uint64_t now = 1;
static uint64_t ticks(void) { return now += HZ / 200000u; } /* each look at the clock, and so each letter, takes 5 us */
#include "screen.h"
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static void line(uint32_t n) {
    char text[80];
    snprintf(text, sizeof(text), "%08u a line of the kernel's log %08u\r\n", n, n * 7u);
    for (const char *c = text; *c; c++) screen_putc((uint8_t)*c, now);
}
static uint32_t number(uint32_t row) { return (uint32_t)strtoul((char[9]){(char)screen.shown[row][0], (char)screen.shown[row][1], (char)screen.shown[row][2], (char)screen.shown[row][3],
    (char)screen.shown[row][4], (char)screen.shown[row][5], (char)screen.shown[row][6], (char)screen.shown[row][7], 0}, NULL, 10); }
static void poll(void) { now += HZ / 1000u, screen_poll(now, HZ); }

int main(void) {
    screen_start(now);
    uint32_t n = 1, pictures = 0, last = 0;
    for (uint32_t i = 0; i < 5000; i++) { /* five seconds, two lines in each millisecond */
        const uint32_t before = screen.frames;
        line(n++), line(n++), poll();
        if (screen.frames == before || n < 200u) continue;
        pictures++;
        for (uint32_t row = 1; row + 1u < ROWS; row++) CHECK(number(row) == number(0) + row);
        CHECK(number(0) > last);
        last = number(0);
    }
    printf("%u pictures in 5 s\n", pictures);
    CHECK(pictures >= 25u);
    for (uint32_t i = 0; i < 1000; i++) poll();
    for (uint32_t row = 0; row < ROWS; row++) CHECK(!memcmp(screen.shown[row], screen.text[(screen.top + row) % ROWS], COLUMNS));
    CHECK(!screen.fresh && !screen.drawing && !screen.send);
    /* One letter is there soon */
    const uint32_t before = screen.frames;
    screen_putc('#', now);
    for (uint32_t i = 0; i < 60; i++) poll();
    CHECK(screen.frames == before + 1u && screen.shown[screen.y][0] == '#');
    /* The pixels are those of the letters */
    static uint32_t copy[2340u * 1080u];
    memcpy(copy, memory, sizeof(copy));
    for (uint32_t row = 0; row < ROWS; row++) for (uint32_t c = 0; c < COLUMNS; c++) screen_cell(row, c, screen.text[(screen.top + row) % ROWS][c]);
    CHECK(!memcmp(copy, memory, sizeof(copy)));
    /* And dark after a minute */
    for (uint32_t i = 0; i < 61000; i++) poll();
    CHECK(screen.dark);
    puts("ok");
    return 0;
}
