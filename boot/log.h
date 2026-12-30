/* The console before and under macOS: a log in RAM and the watchdog.
 *
 * The log is the console zone of Linux's pstore (fs/pstore/ram_core.c): a signature, where the next byte goes, how many
 * bytes are valid, then a ring. Debian shows it after the reset. Its state is in the zone itself, so the loader and the
 * EL2 stub continue one log. Both run with the MMU off, so every write goes to memory and not into a cache. */
#ifndef ASTRO_LOG_H
#define ASTRO_LOG_H
#include <stdint.h>

#define LOG_SIGNATURE 0x43474244u /* "DBGC" */
#define LOG_ROOM (LOG_BYTES - 12u)
#define LOG_WORD(n) (((volatile uint32_t *)(uintptr_t)LOG_PA)[n])

/* TOPRGU, as in Linux's mtk_wdt.c. A new timeout counts from the next reload. */
#define WDT(offset) (*(volatile uint32_t *)(uintptr_t)(WDT_BASE + (offset)))
#define WDT_SECONDS 31u /* the most it can */

static inline void watchdog_feed(void) {
    WDT(0x08) = 0x1971u;
}

/* By a timeout of a second, not by a reset at once (0x14 = 0x1209): after a timeout LK saves the log to the expdb partition.
 * After any other reset it puts the last saved log into the RAM instead, and Debian shows an old one. */
static inline void watchdog_reset(void) {
    WDT(0x04) = (1u << 6) << 5 | 0x8u;
    watchdog_feed();
}

static inline void watchdog_start(void) {
    WDT(0x04) = (WDT_SECONDS << 6) << 5 | 0x8u;
    watchdog_feed();
    /* on, resets the board, no interrupt first (that is bit 3, and bit 6 for two stages) */
    WDT(0x00) = (WDT(0x00) & ~(1u << 3 | 1u << 6)) | 1u << 2 | 1u << 0 | 0x22000000u;
}

static inline void log_start(void) {
    LOG_WORD(0) = LOG_SIGNATURE;
    LOG_WORD(1) = 0;
    LOG_WORD(2) = 0;
}

static void log_putc(char c) {
    uint32_t at = LOG_WORD(1), size = LOG_WORD(2);
    if (at >= LOG_ROOM) at = 0;
    ((volatile char *)(uintptr_t)(LOG_PA + 12u))[at] = c;
    LOG_WORD(1) = at + 1u;
    if (size < LOG_ROOM) LOG_WORD(2) = size + 1u;
#ifdef LOG_COPY
    LOG_COPY(c); /* the EL2 stub's other consoles */
#endif
}

static void log_puts(const char *s) {
    while (*s) log_putc(*s++);
}

static void log_hex(uint64_t v) {
    log_puts("0x");
    for (int shift = 60; shift >= 0; shift -= 4) log_putc("0123456789abcdef"[(v >> shift) & 15u]);
}

static void log_value(const char *name, uint64_t v) {
    log_putc(' ');
    log_puts(name);
    log_putc('=');
    log_hex(v);
}
#endif
