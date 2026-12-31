/* Who feeds the watchdog: a call from macOS's driver to the EL2 stub. x0 = 1: the driver does from now on. The stub does it again
 * after a panic, while macOS writes its text. The answer: x0 is how many seconds the watchdog waits, or 0 if the stub has stopped feeding it
 * already, and x1 is where its registers are. */
#ifndef ASTRO_WATCHDOG_H
#define ASTRO_WATCHDOG_H
#define WATCHDOG_CALL 0xA7
#define PANIC_SECONDS 120u /* for macOS's text and its restart; then the watchdog gets nothing more */
#endif
