// SPDX-License-Identifier: MIT
/* menu SECONDS [NOTE]: shows the boot menu on the console and writes the choice to /tmp/choice. Without a key, Debian after SECONDS.
 * Ctrl+Alt+Backspace writes "restart".
 *
 * Keys come from the event devices, so the volume and power keys work with the slider closed, too. Descriptor 3 is the watchdog: only a menu
 * whose loop still runs feeds it. Built with the kernel's nolibc, without a C library. */
#include <linux/input.h>

#define DEVICES 32
#define DARK 60 /* astro-console's: after so many seconds without a key the panel is dark, and the next key only lights it */

static const struct { const char *name, *title, *about; int letter; } entries[] = {
    {"debian", "Debian", "the system on the built-in storage", KEY_D},
    {"macos", "macOS", "AstroCrisp", KEY_M},
    {"test", "macOS test", "another kernel, its disk over USB from the computer", KEY_T},
    {"rescue", "Rescue shell", "a small Linux; shell over USB: telnet 10.15.21.1", KEY_R},
    {"poweroff", "Power off", "unplug the cable first: with it, the Astro starts again", KEY_P},
};
#define COUNT ((int)(sizeof(entries) / sizeof(entries[0])))

#define RESTART COUNT /* a choice that is not in the list */
#define CTRL 3
#define ALT 12

static int devices[DEVICES], screen, held; /* held: the Ctrl and Alt keys that are down */

static long now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec;
}

static void find_keys(void) {
    for (int i = 0; i < DEVICES; i++) {
        char path[32];
        if (devices[i] >= 0) continue;
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        devices[i] = open(path, O_RDONLY | O_NONBLOCK);
        if (devices[i] >= 0) ioctl(devices[i], EVIOCGRAB, 1); /* else the console would print the keys into the menu */
    }
}

static void draw(int at, long left, const char *note) {
    char text[4096];
    int n = snprintf(text, sizeof(text), "\033[?25l\033[H\033[J\n\n    \033[1mAstro Slide\033[0m\n\n");
    for (int i = 0; i < COUNT; i++)
        n += snprintf(text + n, sizeof(text) - n, "    %s %d  %s \033[0m  %s\n\n", i == at ? "\033[7m" : "", i + 1, entries[i].title, entries[i].about);
    n += snprintf(text + n, sizeof(text) - n, "\n    Up/down or the volume keys, then Enter or the power key. Ctrl+Alt+Backspace restarts.\n");
    if (left >= 0) n += snprintf(text + n, sizeof(text) - n, "    Debian starts in %ld s.\n", left);
    if (note && *note) n += snprintf(text + n, sizeof(text) - n, "\n    %s\n", note);
    write(screen, text, n);
}

static int modifier(int key) {
    switch (key) {
    case KEY_LEFTCTRL: return 1;
    case KEY_RIGHTCTRL: return 2;
    case KEY_LEFTALT: return 4;
    case KEY_RIGHTALT: return 8;
    }
    return 0;
}

/* -1: nothing to do with the menu, -2: up, -3: down, -4: take it, else the entry */
static int meaning(int key) {
    if (key == KEY_BACKSPACE && held & CTRL && held & ALT) return RESTART;
    switch (key) {
    case KEY_UP: case KEY_VOLUMEUP: return -2;
    case KEY_DOWN: case KEY_VOLUMEDOWN: return -3;
    case KEY_ENTER: case KEY_KPENTER: case KEY_POWER: return -4;
    }
    if (key >= KEY_1 && key < KEY_1 + COUNT) return key - KEY_1;
    for (int i = 0; i < COUNT; i++)
        if (key == entries[i].letter) return i;
    return -1;
}

int main(int argc, char **argv) {
    const char *note = argc > 2 ? argv[2] : 0;
    const long start = now(), wait = argc > 1 ? atoi(argv[1]) : 5;
    long last_key = start, fed = start - 5, shown = -2;
    int at = 0, counting = 1, chosen = -1;

    screen = open("/dev/tty0", O_WRONLY);
    for (int i = 0; i < DEVICES; i++) devices[i] = -1;
    while (chosen < 0) {
        const long t = now(), left = counting ? wait - (t - start) : -1;
        if (counting && left <= 0) {
            chosen = 0;
            break;
        }
        if (t - fed >= 5) {
            write(3, ".", 1);
            fed = t;
        }
        if (left != shown) draw(at, left, note);
        shown = left;
        find_keys(); /* the keyboard's driver may come after the menu */
        struct pollfd wait_for[DEVICES];
        int count = 0;
        for (int i = 0; i < DEVICES; i++)
            if (devices[i] >= 0) wait_for[count++] = (struct pollfd){.fd = devices[i], .events = POLLIN};
        poll(wait_for, count, 250);
        for (int i = 0; i < DEVICES && chosen < 0; i++) {
            struct input_event e;
            ssize_t got;
            while (devices[i] >= 0 && chosen < 0 && (got = read(devices[i], &e, sizeof(e))) == sizeof(e)) {
                if (e.type != EV_KEY) continue;
                if (e.value) held |= modifier(e.code);
                else held &= ~modifier(e.code);
                if (e.value != 1) continue;
                const int dark = t - last_key >= DARK, does = meaning(e.code);
                last_key = t;
                counting = 0;
                shown = -2;
                close(open("/tmp/console-wake", O_WRONLY | O_CREAT, 0600));
                if (dark && does < 0) continue; /* a letter or number says what it wants, even unseen */
                if (does == -2) at = (at + COUNT - 1) % COUNT;
                if (does == -3) at = (at + 1) % COUNT;
                if (does == -4) chosen = at;
                if (does >= 0) chosen = does;
            }
            if (devices[i] >= 0 && got < 0 && errno == ENODEV) { /* a keyboard that was unplugged */
                close(devices[i]);
                devices[i] = -1;
                held = 0; /* its keys do not come up any more */
            }
        }
    }
    const char *result = chosen == RESTART ? "restart" : entries[chosen].name;
    draw(chosen, -1, chosen == RESTART ? "The Astro restarts ..." : chosen == 1 || chosen == 2 ? "macOS is being prepared ..." : "");
    int file = open("/tmp/choice", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    write(file, result, strlen(result));
    close(file);
    return 0;
}
