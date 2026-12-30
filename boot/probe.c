/* Stage 2: a program in macOS's place, for the first test on the device. It has nothing from Apple.
 *
 * Runs at EL1 with the MMU off, and uses what the kernel will use: the console calls to the EL2 stub, the memory, the
 * GICv3 through its registers, and the virtual timer's interrupt. The only devices it touches are GICD and the first
 * core's GICR. Then it says each second that it is alive, until the watchdog gets no more food and resets the board. */
#include <stdint.h>

#define READ(name) ({ uint64_t v_; __asm__ volatile("mrs %0, " name : "=r"(v_)); v_; })
#define WRITE(name, value) __asm__ volatile("msr " name ", %0\n\tisb" ::"r"((uint64_t)(value)))
#define R32(at) (*(volatile uint32_t *)(uintptr_t)(at))
#define R64(at) (*(volatile uint64_t *)(uintptr_t)(at))
#define CALL(number, value)                                                                     \
    ({                                                                                          \
        register uint64_t x0_ __asm__("x0") = (value);                                          \
        __asm__ volatile("hvc #" #number : "+r"(x0_) : : "memory");                             \
        x0_;                                                                                    \
    })

void probe_main(void);
void probe_exception(uint64_t esr, uint64_t elr, uint64_t far) __attribute__((noreturn));

static uint32_t g_bad;

static void put(const char *s) {
    for (; *s; s++) CALL(0xA1, (uint8_t)*s);
}

static void value(const char *name, uint64_t v) {
    put(" ");
    put(name);
    put("=0x");
    int shift = 60;
    while (shift && !(v >> shift)) shift -= 4;
    for (; shift >= 0; shift -= 4) CALL(0xA1, "0123456789abcdef"[(v >> shift) & 15u]);
}

static void result(const char *what, int good) {
    put(good ? "\n[PROBE] ok   " : "\n[PROBE] FAIL ");
    put(what);
    g_bad += !good;
}

void probe_exception(uint64_t esr, uint64_t elr, uint64_t far) {
    put("\n[PROBE] FAIL an exception;");
    value("esr", esr);
    value("elr", elr);
    value("far", far);
    put("\n");
    for (;;) __asm__ volatile("wfe");
}

static uint64_t ticks(void) {
    __asm__ volatile("isb");
    return READ("cntvct_el0");
}

static void memory(void) {
    uint64_t bad = 0;
    for (uint64_t i = 0; i < PATTERN_BYTES / 8u; i++) bad += R64(PATTERN_PA + 8u * i) != (i + 1u) * 0x9E3779B97F4A7C15ULL;
    result("the copied pattern is whole;", !bad);
    value("bytes", PATTERN_BYTES);
    value("wrong_words", bad);
    /* A word in every 16 MiB of what macOS gets, and its last one: first all written, then all read */
    const uint64_t first = (PATTERN_PA + PATTERN_BYTES + 0xFFFFFFu) & ~0xFFFFFFULL, step = 0x1000000u, last = MEM_END - 8u;
    for (uint64_t at = first; at < last; at += step) R64(at) = ~at;
    R64(last) = ~last;
    bad = R64(last) != ~last;
    for (uint64_t at = first; at < last; at += step) bad += R64(at) != ~at;
    result("macOS's memory keeps what is written;", !bad);
    value("to", MEM_END);
    value("wrong_words", bad);
}

static void timer_interrupt(void) {
    const uint64_t sgi = GICR_PA + 0x10000u, hz = READ("cntfrq_el0");
    put("\n[PROBE] GIC;");
    value("GICD_CTLR", R32(GICD_PA));
    value("GICD_TYPER", R32(GICD_PA + 4u));
    value("GICR_TYPER", R64(GICR_PA + 8u));
    value("GICR_WAKER", R32(GICR_PA + 0x14u));
    R32(GICD_PA) = R32(GICD_PA) | 0x12u; /* as seen from Non-secure: affinity routing, Group 1 */
    R32(GICR_PA + 0x14u) = R32(GICR_PA + 0x14u) & ~2u;
    for (uint64_t start = ticks(); (R32(GICR_PA + 0x14u) & 4u) && ticks() - start < hz;) {}
    R32(sgi + 0x180u) = ~0u; /* all of this core's off, then 27, the virtual timer */
    R32(sgi + 0x280u) = 1u << 27;
    WRITE("S3_0_C12_C12_5", READ("S3_0_C12_C12_5") | 1u); /* ICC_SRE_EL1 */
    WRITE("S3_0_C4_C6_0", 0xFFu);                         /* ICC_PMR_EL1 */
    WRITE("S3_0_C12_C12_7", 1u);                          /* ICC_IGRPEN1_EL1 */
    R32(sgi + 0x100u) = 1u << 27;
    /* More than one: with EOImode left on, only the first comes */
    uint32_t good = 0;
    uint64_t took = 0, which = 0;
    for (uint32_t i = 0; i < 5u && good == i; i++) {
        const uint64_t start = ticks(); /* before the timer, or the time comes out too short */
        WRITE("cntv_tval_el0", hz / 100u);
        WRITE("cntv_ctl_el0", 1u);
        while (!(READ("isr_el1") & 0x80u) && ticks() - start < hz) {}
        took = ticks() - start;
        which = READ("S3_0_C12_C12_0"); /* ICC_IAR1_EL1 */
        WRITE("cntv_ctl_el0", 0u);
        if (which < 1020u) WRITE("S3_0_C12_C12_1", which); /* ICC_EOIR1_EL1 */
        good += which == 27u && took >= hz / 100u && took < hz / 50u;
    }
    result("the timer interrupts, five times;", good == 5u);
    value("good", good);
    value("interrupt", which);
    value("after_us", took * 1000000u / hz);
    WRITE("S3_0_C12_C12_7", 0u);
    R32(sgi + 0x180u) = 1u << 27;
}

/* Apple's driver turns all the private interrupts on, and has a handler for few. One that stays asserted keeps the core
 * in the interrupt path for ever. */
static void private_interrupts(void) {
    const uint64_t sgi = GICR_PA + 0x10000u, hz = READ("cntfrq_el0");
    put("\n[PROBE] private interrupts;");
    value("group", R32(sgi + 0x80u));
    value("enabled", R32(sgi + 0x100u));
    value("pending", R32(sgi + 0x200u));
    value("active", R32(sgi + 0x300u));
    value("config", R32(sgi + 0xC04u));
    for (uint32_t i = 16; i < 32u; i += 4u) value("priorities", R32(sgi + 0x400u + i));
    WRITE("S3_0_C12_C12_7", 1u);
    R32(sgi + 0x100u) = 0xFFFF0000u;
    static uint32_t count[32];
    uint32_t stuck = 0, other = 0;
    for (uint64_t start = ticks(); ticks() - start < hz / 2u;) {
        if (!(READ("isr_el1") & 0x80u)) continue;
        const uint64_t which = READ("S3_0_C12_C12_0");
        if (which < 1020u) WRITE("S3_0_C12_C12_1", which);
        if (which >= 32u) {
            if (which < 1020u) other = (uint32_t)which;
        } else if (++count[which] == 100u) {
            stuck |= 1u << which;
            R32(sgi + 0x180u) = 1u << which;
        }
    }
    for (uint32_t i = 0; i < 32u; i++) {
        if (!count[i]) continue;
        value("interrupt", i);
        value("times", count[i]);
    }
    if (other) value("shared_interrupt", other);
    value("enabled", R32(sgi + 0x100u));
    value("pending", R32(sgi + 0x200u));
    value("always_asserted", stuck); /* pack.py keeps these off */
    WRITE("S3_0_C12_C12_7", 0u);
    R32(sgi + 0x180u) = ~0u;
}

static void input(void) {
    static const char want[] = SCRIPT;
    const uint64_t hz = READ("cntfrq_el0");
    put("\nroot# ");
    uint32_t at = 0;
    for (uint64_t start = ticks(); want[at] && ticks() - start < hz;) {
        if (!CALL(0xA2, 0)) continue;
        const char c = (char)CALL(0xA3, 0);
        if (c != want[at++]) break;
        if (c != '\r') CALL(0xA1, (uint8_t)c);
    }
    result("the script's line arrived", !want[at]);
}

void probe_main(void) {
    const uint64_t mmfr0 = READ("id_aa64mmfr0_el1"), hz = READ("cntfrq_el0");
    put("[PROBE] hello from EL1;");
    value("CurrentEL", READ("currentel"));
    value("midr", READ("midr_el1"));
    value("mpidr", READ("mpidr_el1"));
    value("ctr", READ("ctr_el0"));
    result("EL1", READ("currentel") == 4u);
    result("the timer has 13 MHz;", hz == 13000000u);
    value("cntfrq", hz);
    result("16 KiB pages;", (mmfr0 >> 20 & 15u) - 1u < 2u); /* TGran16: 1, or 2 with LPA2 */
    value("id_aa64mmfr0", mmfr0);
    result("40 bits of physical address;", (mmfr0 & 15u) >= 2u);
    value("clock", R32(CLOCK_PA));
    memory();
    timer_interrupt();
    private_interrupts();
    input();
    put(g_bad ? "\n[PROBE] SOME CHECKS FAILED;" : "\n[PROBE] ALL CHECKS PASSED;");
    value("failed", g_bad);
    put("\nroot# "); /* the EL2 stub now says that the script is done */
    for (uint64_t start = ticks(), n = 1;; n++) {
        while (ticks() - start < n * hz) /* echo what comes over USB */
            if (CALL(0xA2, 0)) CALL(0xA1, (uint8_t)CALL(0xA3, 0));
        put("\n[PROBE] alive;");
        value("seconds", n);
    }
}
