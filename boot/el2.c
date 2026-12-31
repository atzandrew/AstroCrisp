/* What stays at EL2 under macOS on the Astro. After Malum's rk3588_el2.c (MIT, LICENSE.malum), whose
 * rk3588_el2.S has the way in and the vectors.
 *
 * As there: the timer, the interrupt controller and the counters belong to EL1, PSCI goes to the firmware, and the calls
 * of Apple's kernel and of Malum's EL1 shim get answers. New here:
 * - The kernel's five serial port functions are calls to here (pack.py). Output goes to the log in RAM. Input comes from
 *   a script, one line for each prompt of the shell.
 * - Each such call feeds the watchdog, for FEED_SECONDS. The kernel asks for input all the time, so this stops when the
 *   kernel hangs, and a good run ends by itself, too. A key typed on the Astro or over USB gives it TYPED_SECONDS more,
 *   and a break on that serial port resets the board at once.
 * - The console is on the panel, too (screen.h), and the Astro's own keyboard types into it (keyboard.h).
 * - The console is a serial port on the USB cable, too, and macOS's en0 is an Ethernet adapter there (usb.h, net.h).
 *
 * All memory but the console's picture is Device memory here (tables.h): no unaligned access and no atomics. The cores take turns with a lock that
 * needs neither (take()). The first core starts the others when macOS asks for them (cpu_on()). */
static void also(char c);
#define LOG_COPY(c) also(c)
#include "log.h"

#define TAG "[EL2] "
#define STR_(x) #x
#define STR(x) STR_(x)
#define READ(name) ({ uint64_t v_; __asm__ volatile("mrs %0, " STR(name) : "=r"(v_)); v_; })
#define WRITE(name, value) __asm__ volatile("msr " STR(name) ", %0" ::"r"((uint64_t)(value)))

#define ICC_SRE_EL2 S3_4_C12_C9_5
#define ICC_IGRPEN1_EL1 S3_0_C12_C12_7
#define ICC_CTLR_EL1 S3_0_C12_C12_4
#define ICC_AP1R0_EL1 S3_0_C12_C9_0
#define ICH_HCR_EL2 S3_4_C12_C11_0
#define HCR_TSC (1ULL << 19)     /* SMC from EL1 comes here */
#define HCR_TIDCP (1ULL << 20)   /* and so do registers that are not Arm's: Apple's own */
#define HCR_RW (1ULL << 31)      /* EL1 is 64-bit */
#define ICH_HCR_TALL0 (1u << 11) /* the GIC's registers for Group 0, which is Secure here */

#define PSCI_VERSION 0x84000000u
#define PSCI_SYSTEM_OFF 0x84000008u
#define PSCI_SYSTEM_RESET 0x84000009u
#define PSCI_FEATURES 0x8400000au
#define PSCI_CPU_ON 0xc4000003u
#define INVALID_PARAMETERS (~1ULL)
#define WHICH_HYPERVISOR 0x8300ff01u
#define NOT_SUPPORTED (~0ULL)
#define SHIM_UNHANDLED 0x77770001u
#define SHIM_REWROTE 0x77770002u
#define SHIM_NOTE 0x77770003u
#define SHIM_RELAYS 0x77770007u
#define SHIM_RELAY_SET 0x77770008u

/* The immediate of the HVC instructions that pack.py puts into the serial port functions */
enum { CONSOLE_SEND = 0xA1, CONSOLE_HAS_INPUT = 0xA2, CONSOLE_RECEIVE = 0xA3 };

struct regs {
    uint64_t x[31];
};
struct start {
    uint64_t entry, x0; /* of the kernel */
};
void el2_main(void);
struct start el2_core_main(uint64_t n);
void core_start(void); /* cores.S */
void el2_from_el1(struct regs *r);
void el2_not_expected(const struct regs *r) __attribute__((noreturn));

static const char g_script[] = SCRIPT; /* lines end in \r, as from a keyboard */
static const char g_prompt[] = "# ";
static uint32_t g_at, g_matched, g_line_open, g_done;
static uint64_t g_feed_until, g_started, g_fed_at, g_longest;
static uint32_t g_hungry, g_macos_feeds; /* the second: watchdog.h */

static uint64_t ticks(void) {
    __asm__ volatile("isb");
    return READ(cntpct_el0);
}

/* Lamport's bakery: each core draws a number, and the lowest goes first. Only plain loads and stores, which are uncached here. */
static volatile uint32_t g_drawing[CORES_MAX], g_number[CORES_MAX];
#define BARRIER() __asm__ volatile("dmb sy" : : : "memory")
static uint32_t core(void) { return (uint32_t)(READ(mpidr_el1) >> CORE_SHIFT) & 0xffu; }
static void take(void) {
    const uint32_t me = core();
    uint32_t last = 0;
    g_drawing[me] = 1;
    BARRIER();
    for (uint32_t i = 0; i < CORES_MAX; ++i) {
        const uint32_t number = g_number[i];
        if (number > last) last = number;
    }
    const uint32_t mine = last + 1u;
    g_number[me] = mine;
    BARRIER();
    g_drawing[me] = 0;
    BARRIER();
    for (uint32_t i = 0; i < CORES_MAX; ++i) {
        if (i == me) continue;
        while (g_drawing[i]) __asm__ volatile("yield");
        BARRIER();
        for (uint32_t other; (other = g_number[i]) && (other < mine || (other == mine && i < me));) __asm__ volatile("yield");
    }
    BARRIER();
}
static void give(void) {
    BARRIER();
    g_number[core()] = 0;
}

#include "net.h"
#include "watchdog.h"
#include "panic.h"
#define NET_AREA ((struct net_area *)(uintptr_t)NET_PA)
#ifdef USB_PA
#define USB_NOW() ticks()
#define USB_NET NET_AREA
#define USB_NET_AT NET_PA
#include "usb.h"
#include "usb_owner.h"
#else
#include "net_test.h"
#endif

#define TYPED_SECONDS 900u
#ifdef KEYBOARD
#include "keyboard.h"
#endif
#include "screen.h"
#include "tables.h"

/* A key also lights the panel again */
static void poll_keyboard(void) {
#ifdef KEYBOARD
    static uint32_t keys;
    kb_poll(ticks(), READ(cntfrq_el0));
    if (kb.keys != keys) keys = kb.keys, screen.changed = ticks();
    if (kb.brighter) screen_brighter(kb.brighter), kb.brighter = 0;
    if (kb.tones) screen.tone = (screen.tone + kb.tones) % (TONES + 1u), kb.tones = 0, screen.retone = 1;
#endif
}

_Static_assert(USB_CALL != NET_POLL && USB_CALL != SCREEN_CALL && USB_CALL != KEYS_CALL && USB_CALL != WATCHDOG_CALL && PANIC_CALL != USB_CALL, "each call has its own number");

static void also(char c) {
    screen_putc((uint8_t)c, ticks());
#ifdef USB_PA
    uint32_t tell = 0;
    if (c == '\n') tell = usb_putc('\r');
    if (tell | usb_putc(c)) tell_usb_driver();
#endif
}

static uint32_t g_polls;

/* What somebody types, on the Astro or on the computer */
static uint32_t typed(void) {
#ifdef KEYBOARD
    if (kb_has_input()) return 1;
#endif
#ifdef USB_PA
    if (usb_has_input()) return 1;
#endif
    return 0;
}

static uint64_t typed_char(void) {
    const uint64_t until = ticks() + READ(cntfrq_el0) * TYPED_SECONDS;
    if (!g_hungry && until > g_feed_until) g_feed_until = until;
#ifdef KEYBOARD
    if (kb_has_input()) return (uint8_t)kb_getc();
#endif
#ifdef USB_PA
    uint32_t tell;
    const uint8_t c = usb_getc(&tell);
    if (tell) tell_usb_driver();
    return c;
#else
    return 0;
#endif
}

static void log_since_start(const char *what) {
    const uint64_t hz = READ(cntfrq_el0);
    log_puts(TAG);
    log_puts(what);
    log_value("ms", (ticks() - g_started) * 1000u / hz);
    log_value("longest_ms_without_food", g_longest * 1000u / hz);
    log_value("calls_for_input", g_polls);
    log_value("pictures", screen.frames);
    log_value("pictures_late", screen.late);
    log_value("pictures_done", screen.done);
#ifdef DISPLAY
    if (screen.on) log_value("dsi", DISP(DSI_STATUS));
#endif
#ifdef KEYBOARD
    log_value("kb_on", kb.on);
    log_value("kb_keys", kb.keys);
    log_value("kb_errors", kb.errors);
    log_value("kb_ghosts", kb.ghosts);
#endif
#ifdef USB_PA
    log_value("usb_setups", usb.setups);
    log_value("usb_resets", usb.resets);
    log_value("usb_ends", usb.ends);
    log_value("usb_ends_in_transfer", usb.ends_in_transfer);
    log_value("usb_overtaken", usb.overtaken);
    log_value("usb_configured", usb.configured);
    log_value("frames_to_computer", usb.frames_out);
    log_value("frames_to_macos", usb.frames_in);
    log_value("net_on", usb.net_on);
    log_value("out_put", NET_AREA->to_host.put);
    log_value("out_get", NET_AREA->to_host.get);
    log_value("in_put", NET_AREA->from_host.put);
    log_value("in_get", NET_AREA->from_host.get);
    log_value("in_dropped", NET_AREA->from_host.dropped);
#else
    log_value("arp_asked", far.asked);
    log_value("pings", far.sent);
    log_value("answers", far.answered);
    log_value("pings_from_macos", far.pinged);
    log_value("tcp_refused", far.refused);
#endif
    log_puts("\n");
}

/* The seconds register of the clock that pack.py describes. The kernel reads it once in a while, never right after a
 * long time without a call to here. */
static void tick(void) {
    static uint64_t next;
    const uint64_t t = ticks(), second = READ(cntfrq_el0);
    if (!next) next = g_started + second;
    for (; t >= next; next += second) ++*(volatile uint32_t *)(uintptr_t)CLOCK_PA;
}

static void feed(void) {
    tick();
    if (g_hungry || g_macos_feeds) return;
    const uint64_t t = ticks();
    if (t - g_fed_at > g_longest) g_longest = t - g_fed_at;
    g_fed_at = t;
    if (t < g_feed_until) {
        watchdog_feed();
        return;
    }
    g_hungry = 1;
#ifdef USB_PA
    usb_back("the time is up");
#endif
    log_since_start("\n" TAG "time is up, the watchdog gets no more food;");
}

#ifdef QUIET
/* Once the script is done: without the lines that Recovery's services print by the hundred, which kept macOS's one core busy and the
 * console minutes behind. Everything else is printed, when its line is complete. */
static int has(const char *text, const char *part) {
    for (; *text; ++text) {
        uint32_t i = 0;
        while (part[i] && text[i] == part[i]) ++i;
        if (!part[i]) return 1;
    }
    return 0;
}
static void quiet_putc(char c) {
    static const char *const known[] = {"<Notice>: internal event", "<Notice>: service state", "<Notice>: launching", "<Notice>: xpcproxy", "error = 37:", "Unknown key for plist",
                                        "Could not import service", "Did not import service", "failed lookup: name", "opendirectoryd[", "ACM: ", "ACMTRM", "pending spawn"};
    static char text[256];
    static uint32_t length, rest; /* rest: of a line that is longer, 1 to print it, 2 to drop it */
    if (rest) {
        if (rest == 1u) log_putc(c);
        if (c == '\n') rest = 0;
        return;
    }
    text[length++] = c;
    if (c != '\n' && length < sizeof(text) - 1u) return;
    text[length] = 0;
    uint32_t drop = 0;
    for (uint32_t i = 0; i < sizeof(known) / sizeof(*known); ++i) drop |= (uint32_t)has(text, known[i]);
    if (!drop) log_puts(text);
    if (c != '\n') rest = drop ? 2u : 1u;
    length = 0;
}
#endif

static uint64_t console(uint32_t function, uint64_t value) {
    feed();
    screen_poll(ticks(), READ(cntfrq_el0));
    poll_keyboard();
#ifdef USB_PA
    poll_usb();
    if (usb.broken) {
        log_since_start("\n" TAG "a break on USB: reset;");
        g_hungry = 1;
        __asm__ volatile("dsb sy");
        watchdog_reset();
        for (;;) __asm__ volatile("wfe");
    }
#endif
    switch (function) {
    case CONSOLE_SEND: {
        const char c = (char)value;
#ifdef QUIET
        if (!g_script[g_at]) quiet_putc(c);
        else
#endif
            log_putc(c);
        g_matched = c == g_prompt[g_matched] ? g_matched + 1u : c == g_prompt[0];
        if (g_prompt[g_matched]) return value;
        g_matched = 0;
        if (g_script[g_at]) g_line_open = 1;
        else if (!g_done) {
            g_done = 1;
            log_since_start("\n" TAG "the script is done;");
        }
        return value;
    }
    case CONSOLE_HAS_INPUT:
        ++g_polls;
        return g_line_open || typed();
    default: {
        if (!g_line_open) return typed() ? typed_char() : 0;
        const char c = g_script[g_at++];
        if (c == '\r' || !g_script[g_at]) g_line_open = 0;
        return (uint8_t)c;
    }
    }
}

/* A line for each of the first few times, so that a loop does not fill the log */
enum { LINES_UNHANDLED, LINES_REWROTE, LINES_REGISTER, LINES_CALL };
static uint32_t g_lines[4];
static int again(uint32_t which, uint32_t most) {
    if (g_lines[which] >= most) return 0;
    ++g_lines[which];
    return 1;
}

static void line(const char *what, const char *a_name, uint64_t a, const char *b_name, uint64_t b, const char *c_name, uint64_t c) {
    log_puts(TAG);
    log_puts(what);
    if (a_name) log_value(a_name, a);
    if (b_name) log_value(b_name, b);
    if (c_name) log_value(c_name, c);
    log_puts("\n");
}

static uint64_t firmware(uint64_t function) {
    register uint64_t x0 __asm__("x0") = function;
    __asm__ volatile("smc #0" : "+r"(x0) : : "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13",
                     "x14", "x15", "x16", "x17", "memory");
    return x0;
}

#ifdef STORAGE_CALL
static uint64_t firmware3(uint64_t function, uint64_t a, uint64_t b, uint64_t c) {
    register uint64_t x0 __asm__("x0") = function;
    register uint64_t x1 __asm__("x1") = a;
    register uint64_t x2 __asm__("x2") = b;
    register uint64_t x3 __asm__("x3") = c;
    register uint64_t x4 __asm__("x4") = 0, x5 __asm__("x5") = 0, x6 __asm__("x6") = 0, x7 __asm__("x7") = 0;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7) : : "x8", "x9", "x10", "x11",
                     "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    return x0;
}
#endif

uint64_t g_vectors; /* for cores.S */
static struct start g_start[CORES_MAX];

/* A core starts with its caches off, so what it reads until it switches them on has to be in RAM and not only in macOS's caches.
 * After el2_flush_xnu_smp_handoff() in Malum's malum_el2.c. The places are those of 26B131: ResetHandlerData, the boot arguments,
 * the first page tables, and where the kernel's tables are. */
static void clean(uint64_t at, uint64_t bytes) {
    for (uint64_t p = at & ~63ull; p < at + bytes; p += 64u) __asm__ volatile("dc civac, %0" : : "r"(p) : "memory");
    __asm__ volatile("dsb sy" : : : "memory");
}
static uint64_t read_ram(uint64_t at) {
    return *(volatile uint64_t *)(uintptr_t)at;
}
static void clean_for_start(void) {
    const uint64_t reset_data = KC_PA + 0x88c000u;
    clean(reset_data, 0x100u);
    clean(KC_PA + 0x8a0c40u, 0x1000u);
    clean(KC_PA + 0x8a4000u, 0x20000u);
    clean(KC_PA + 0x92c000u, 0x100u);
    const uint64_t entries = read_ram(reset_data + 8u);
    if (entries < KC_PA || entries >= MEM_END) return;
    clean(entries, 0x200u);
    for (uint32_t i = 0; i < 32u; ++i) {
        const uint64_t data = read_ram(entries + i * 16u);
        if (data >= KC_PA && data < MEM_END) clean(data, 0x1000u);
    }
}

static uint64_t cpu_on(uint64_t target, uint64_t entry, uint64_t x0_there) {
    const uint64_t n = target >> CORE_SHIFT & 0xffu;
    if (!n || n >= CORES_MAX || target != n << CORE_SHIFT) return INVALID_PARAMETERS;
    g_start[n] = (struct start){entry, x0_there};
    clean_for_start();
    register uint64_t x0 __asm__("x0") = PSCI_CPU_ON;
    register uint64_t x1 __asm__("x1") = target;
    register uint64_t x2 __asm__("x2") = (uint64_t)(uintptr_t)core_start;
    register uint64_t x3 __asm__("x3") = n;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) : : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13",
                     "x14", "x15", "x16", "x17", "memory");
    line("macOS starts a core;", "n", n, "entry", entry, "result", x0);
    return x0;
}

static uint64_t answer(const uint64_t *x, uint64_t pc) {
    const uint64_t function = x[0];
    switch (function) {
    case SHIM_UNHANDLED:
        /* 0xdead0000 | kind of fault: Malum's code could not read the instruction that trapped, and runs it again, so that the fetch
         * faults and macOS repairs the page. But this core can still have the page in its TLB. Then the fetch works and traps here
         * again, without end: seen with a page whose access flag macOS had cleared (0b). So the TLB has to forget the page. */
        if ((x[2] & 0xffffffc0u) == 0xdead0000u) {
            static uint64_t times;
            __asm__ volatile("dsb ish\n tlbi vaae1is, %0\n dsb ish\n isb" : : "r"(x[1] >> 12 & 0xfffffffffffull));
            if (!(times & (times + 1u))) line("a page that left while its code ran", "pc", x[1], "kind", x[2] & 0x3fu, "times", times + 1u);
            ++times;
            return 0;
        }
        if (again(LINES_UNHANDLED, 24u)) line("unknown instruction", "pc", x[1], "insn", x[2], "pa", x[3]);
        return 0;
    case SHIM_REWROTE:
        if (again(LINES_REWROTE, 12u)) line("rewrote a page", "pc", x[1], "insn", x[2], "words", x[3]);
        return 0;
    case SHIM_NOTE:
        line("note", "id", x[1], "a", x[2], "b", x[3]);
        return 0;
    case SHIM_RELAYS:
    case SHIM_RELAY_SET:
        return 0;
    case PSCI_VERSION:
        return 0x00010001u;
    case PSCI_FEATURES:
        return x[1] == PSCI_CPU_ON || x[1] == PSCI_SYSTEM_OFF || x[1] == PSCI_SYSTEM_RESET ? 0ULL : NOT_SUPPORTED;
    case PSCI_CPU_ON:
        return cpu_on(x[1], x[2], x[3]);
    case PSCI_SYSTEM_OFF: /* the Astro's firmware does not switch off properly */
    case PSCI_SYSTEM_RESET:
        log_since_start(function == PSCI_SYSTEM_OFF ? "off: a reset instead;" : "restart;");
        screen_finish(2);
        g_hungry = 1; /* if the firmware comes back, the watchdog does it */
        return firmware(PSCI_SYSTEM_RESET);
    case WHICH_HYPERVISOR:
        return NOT_SUPPORTED;
#ifdef STORAGE_CALL
    case STORAGE_CALL: /* kext/astro_ufs.cpp: the storage's reset pin (2: 0 or 1), and its reference clock on (8: 1, before or after). Nothing else */
        if (!(x[1] == 2u && x[2] <= 1u) && !(x[1] == 8u && x[2] == 1u && x[3] <= 1u)) return NOT_SUPPORTED;
        line("the storage's", x[1] == 2u ? "reset pin" : "clock", x[2], "x3", x[3], 0, 0);
        return firmware3(STORAGE_CALL, x[1], x[2], x[3]);
#endif
    default:
        /* Apple's calls about pointer authentication keys. The kernel stops if the answer is not 0. */
        if ((function & 0xffff0000ULL) == 0xc1000000ULL) return 0;
        if (again(LINES_CALL, 8u)) line("unknown call", "function", function, "pc", pc, 0, 0);
        return NOT_SUPPORTED;
    }
}

/* panic.h */
static void macos_panics(void) {
    screen_text_again(ticks());
    if (g_macos_feeds) g_macos_feeds = 0, g_fed_at = ticks(), g_feed_until = g_fed_at + READ(cntfrq_el0) * PANIC_SECONDS;
#ifdef USB_PA
    usb_back("a panic");
#endif
#ifdef KEYBOARD
    kb_take_back(READ(cntfrq_el0));
#endif
    line("macOS panics", "pc", READ(elr_el2), 0, 0, 0, 0);
}

static void from_el1(struct regs *r) {
    const uint64_t esr = READ(esr_el2), pc = READ(elr_el2);
    const uint32_t why = (uint32_t)(esr >> 26) & 0x3fu, iss = (uint32_t)esr & 0x1ffffffu;
    switch (why) {
    case 0x16: /* HVC: ELR is after it already */
        if ((iss & 0xffffu) == NET_POLL) {
#ifdef USB_PA
            poll_usb();
#else
            far_poll(ticks(), READ(cntfrq_el0));
#endif
            poll_keyboard();
            screen_poll(ticks(), READ(cntfrq_el0));
            return;
        }
        if ((iss & 0xffffu) == USB_CALL) {
#ifdef USB_PA
            r->x[0] = usb_call(r->x[0]);
#else
            r->x[0] = 0;
#endif
            return;
        }
        if ((iss & 0xffffu) == SCREEN_CALL) {
            r->x[0] = screen_call(r->x[0], ticks(), READ(cntfrq_el0));
            return;
        }
        if ((iss & 0xffffu) == WATCHDOG_CALL) {
            if (!g_hungry && r->x[0] == 1u) g_macos_feeds = 1, watchdog_feed();
            r->x[0] = g_macos_feeds ? WDT_SECONDS : 0;
            r->x[1] = WDT_BASE;
            return;
        }
        if ((iss & 0xffffu) == PANIC_CALL) {
            macos_panics();
            return;
        }
        if ((iss & 0xffffu) == KEYS_CALL) {
#ifdef KEYBOARD
            if (r->x[0] == KEYS_TAKE) r->x[0] = kb_give();
            else {
                poll_keyboard();
                r->x[0] = kb_state(screen.picture != 0);
            }
#else
            r->x[0] = 0;
#endif
            return;
        }
        if ((iss & 0xffffu) >= CONSOLE_SEND && (iss & 0xffffu) <= CONSOLE_RECEIVE) r->x[0] = console(iss & 0xffffu, r->x[0]);
        else r->x[0] = answer(r->x, pc);
        return;
    case 0x17: /* SMC: ELR is at it */
        r->x[0] = answer(r->x, pc);
        break;
    case 0x18: { /* a register that this CPU does not have, or one for Group 0: reads 0, ignores writes */
        const uint32_t to = (iss >> 5) & 31u;
        if (again(LINES_REGISTER, 24u)) line(iss & 1u ? "register read" : "register write", "iss", iss, "pc", pc, 0, 0);
        if ((iss & 1u) && to != 31u) r->x[to] = 0;
        break;
    }
    default:
        el2_not_expected(r);
    }
    WRITE(elr_el2, pc + 4u);
}

void el2_from_el1(struct regs *r) {
    take();
    from_el1(r);
    give();
}

void el2_not_expected(const struct regs *r) {
    line("stopped by an exception", "esr", READ(esr_el2), "elr", READ(elr_el2), "far", READ(far_el2));
    line("registers", "spsr", READ(spsr_el2), "x0", r->x[0], "x30", r->x[30]);
    screen_finish(20);
    for (;;) __asm__ volatile("wfe");
}

/* The GIC as after a reset, not as Linux leaves it. What belongs to the Secure side ignores these writes. */
static void reset_bank(uint64_t at) {
    *(volatile uint32_t *)(uintptr_t)(at + 0x180u) = ~0u; /* disabled */
    *(volatile uint32_t *)(uintptr_t)(at + 0x380u) = ~0u; /* not active */
}
static void reset_gic(void) {
    const uint32_t banks = (*(volatile uint32_t *)(uintptr_t)(GICD_PA + 4u) & 31u) + 1u;
    for (uint32_t i = 1; i < banks; i++) reset_bank(GICD_PA + 4u * i);
}

/* Without this, each instruction here comes from RAM. This code never changes after the loader has put it
 * into RAM. */
static void instructions_from_cache(void) {
    __asm__ volatile("ic iallu\n\tdsb nsh\n\tisb");
    WRITE(sctlr_el2, READ(sctlr_el2) | 1u << 12);
    __asm__ volatile("isb");
}

/* What EL1 may do, and what it finds. For each core on itself. */
static void core_setup(uint64_t n) {
    WRITE(hcr_el2, HCR_RW | HCR_TIDCP | HCR_TSC);
    WRITE(vttbr_el2, 0);
    WRITE(cnthctl_el2, 3); /* EL1 may use the physical counter and timer */
    WRITE(cntvoff_el2, 0);
    WRITE(cptr_el2, 0x33ff);                       /* no trap for FP and SIMD: the bits that have to be 1 */
    WRITE(mdcr_el2, (READ(pmcr_el0) >> 11) & 31u); /* every counter belongs to EL1; no debug traps */
    WRITE(vpidr_el2, READ(midr_el1));
    WRITE(vmpidr_el2, 0x80000000u | n << CORE_SHIFT); /* as "reg" in the device tree, and as the GIC knows it */
    WRITE(ICC_SRE_EL2, 0xf);                          /* EL1 has the GIC's CPU interface as registers */
    __asm__ volatile("isb");
    /* Linux at EL2 sets EOImode: the end of an interrupt then does not deactivate it. Apple's kernel does not change that bit, so it
     * would get each interrupt once: one tick of its timer, and it stops at the first thing that has to wait. */
    WRITE(ICC_IGRPEN1_EL1, 0); /* no interrupt before the kernel's driver is there */
    WRITE(ICC_CTLR_EL1, 0);
    WRITE(ICC_AP1R0_EL1, 0);
    reset_bank(GICR_PA + n * 0x20000u + 0x10000u); /* its own interrupts */
    __asm__ volatile("dsb sy\n\tisb");
    WRITE(ICH_HCR_EL2, ICH_HCR_TALL0);
    WRITE(sctlr_el1, 0x30d00800); /* MMU and caches off: the bits that have to be 1 */
    WRITE(cpacr_el1, 3u << 20);   /* FP and SIMD on */
    __asm__ volatile("isb");
}

struct start el2_core_main(uint64_t n) {
    instructions_from_cache();
    tables_use();
    core_setup(n);
    take();
    line("another core;", "n", n, "midr", READ(midr_el1), "cntfrq", READ(cntfrq_el0));
    give();
    return g_start[n];
}

void el2_main(void) {
    instructions_from_cache();
    tables_make();
    tables_use();
    g_started = g_fed_at = ticks();
    g_feed_until = g_started + READ(cntfrq_el0) * FEED_SECONDS;
    watchdog_feed();
    line("the first core;", "midr", READ(midr_el1), "mpidr", READ(mpidr_el1), "cntfrq", READ(cntfrq_el0));
    line("features;", "mmfr0", READ(id_aa64mmfr0_el1), "mmfr1", READ(id_aa64mmfr1_el1), "isar0", READ(id_aa64isar0_el1));

    NET_AREA->magic = NET_MAGIC; /* the rest is zeros from the image */
    NET_AREA->link = 1;
#ifdef USB_PA
    NET_AREA->link = 0; /* until the computer switches it on */
    log_puts(TAG "USB as Linux left it;");
    log_value("clocks", USB_READ(PW_STS1));
    log_value("u2_ctrl", USB_READ(U2_CTRL));
    log_value("power", USB_READ(POWER));
    log_value("device_control", USB_READ(DEVICE_CONTROL));
    log_value("opstate", USB_READ(OPSTATE));
    log_puts("\n");
    usb_start(ticks(), READ(cntfrq_el0));
#endif

    screen_start(ticks());
#ifdef KEYBOARD
    kb_start(READ(cntfrq_el0));
    line("keyboard;", "id", kb.id, "tries", kb.tries, "result", kb.result);
    line("its bus;", "clock", KB_REG32(0x100000b0u), "gate", KB_REG32(0x10001090u), "inner_gate", KB_REG32(0x11d03e00u));
    line("its pins;", "mode", KB_REG32(0x100053f0u), "in", KB_REG32(0x10005200u), "debug", KB_I2C(0xe4));
#endif

    g_vectors = READ(vbar_el2);
    line("Linux left;", "icc_ctlr", READ(ICC_CTLR_EL1), 0, 0, 0, 0);
    reset_gic();
    core_setup(0);
    line("to the kernel;", "entry", KERNEL_ENTRY_PA, "boot_args", BOOT_ARGS_PA, 0, 0);
}
