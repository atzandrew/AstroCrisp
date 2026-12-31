/* Starts the watchdog and the log, copies what pack.py has put behind this code to where it belongs, and enters the EL2
 * stub. After Malum's rk3588_loader.c (MIT, LICENSE.malum).
 *
 * Runs with the MMU and caches off, so all memory is Device memory: no atomics and no unaligned access. No line of the
 * data cache may be left over a destination, or it could cover the data once the kernel turns the caches on. */
#include "log.h"

#define TAG "[LOADER] "
#define PLAN_MAGIC 0x31525453u /* "STR1" */
#define MAX_COPIES 8u
#define LINE 64u
#define CHUNK 0x100000u

struct copy {
    uint64_t from; /* offset in the image */
    uint64_t to;   /* physical address */
    uint64_t bytes;
};
/* Filled in by pack.py; the layout is there, too. */
struct plan {
    uint32_t magic, count;
    uint64_t image_bytes, entry;
    uint64_t clean_from, clean_to; /* what macOS gets, with holes that nobody touches */
    struct copy copies[MAX_COPIES];
};
struct plan loader_plan __attribute__((section(".data"), used));

/* The same without the holes, by pack.py. kexec_load.py finds it by its first bytes and compares it with Linux's map. */
static struct {
    uint64_t magic, count;
    struct { uint64_t from, to; } at[sizeof((uint64_t[][2]){PIECES}) / 16];
} pieces __attribute__((section(".data"), used)) = {0x454345495043414Dull /* "MACPIECE" */, sizeof((uint64_t[][2]){PIECES}) / 16, {PIECES}};

void loader_main(uint64_t image, uint64_t sctlr, uint64_t fdt, uint64_t hcr) __attribute__((noreturn));

/* The watchdog is on and gets no more food. */
static void __attribute__((noreturn)) fail(const char *why) {
    log_puts(TAG "FAIL ");
    log_puts(why);
    log_puts("\n");
    for (;;) __asm__ volatile("wfe");
}

static int overlap(uint64_t a, uint64_t a_bytes, uint64_t b, uint64_t b_bytes) {
    return a < b + b_bytes && b < a + a_bytes;
}

static void invalidate(uint64_t at, uint64_t bytes) {
    for (uint64_t a = at; a < at + bytes; a += LINE) __asm__ volatile("dc ivac, %0" ::"r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

/* Linux may leave changed lines in the caches, which would be written over macOS's memory at some later time. The device
 * tree that it gives us can be there, so this also writes them back. */
static void clean(uint64_t from, uint64_t to) {
    for (uint64_t a = from & ~(uint64_t)(LINE - 1u); a < to; a += LINE) {
        if (a % CHUNK == 0) watchdog_feed();
        __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static void copy(uint64_t from, uint64_t to, uint64_t bytes) {
    invalidate(to, bytes);
    for (uint64_t done = 0; done < bytes; done += LINE) {
        if (done % CHUNK == 0) watchdog_feed();
        uint64_t a = from + done, b = to + done;
        __asm__ volatile("ldp x9, x10, [%0]\n\tldp x11, x12, [%0, #16]\n\tldp x13, x14, [%0, #32]\n\tldp x15, x16, [%0, #48]\n\t"
                         "stp x9, x10, [%1]\n\tstp x11, x12, [%1, #16]\n\tstp x13, x14, [%1, #32]\n\tstp x15, x16, [%1, #48]"
                         ::"r"(a), "r"(b) : "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "memory");
    }
}

static uint64_t milliseconds(void) {
    uint64_t now, hz;
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0\n\tmrs %1, cntfrq_el0" : "=r"(now), "=r"(hz));
    return hz ? now * 1000u / hz : 0;
}

/* Linux's device tree, for our drivers later. Without a good one no magic is left there. */
static void keep_device_tree(uint64_t from, uint64_t image, uint64_t image_bytes) {
    const volatile uint32_t *header = (const volatile uint32_t *)from;
    uint64_t bytes = 0;
    if (from && !(from & 7u) && __builtin_bswap32(header[0]) == 0xd00dfeedu) bytes = __builtin_bswap32(header[1]);
    bytes = (bytes + LINE - 1u) & ~(uint64_t)(LINE - 1u);
    if (overlap(image, image_bytes, FDT_PA, FDT_BYTES)) fail("the image is where the device tree goes");
    if (!bytes || bytes > FDT_BYTES || overlap(from, bytes, FDT_PA, FDT_BYTES)) {
        invalidate(FDT_PA, LINE);
        *(volatile uint64_t *)FDT_PA = 0;
        log_puts(TAG "no usable device tree\n");
        return;
    }
    copy(from, FDT_PA, bytes);
    log_puts(TAG "device tree");
    log_value("from", from);
    log_value("bytes", bytes);
    log_puts("\n");
}

void loader_main(uint64_t image, uint64_t sctlr, uint64_t fdt, uint64_t hcr) {
    const struct plan *p = &loader_plan;
    watchdog_start();
    clean(LOG_PA, LOG_PA + LOG_BYTES);
    log_start();
    log_puts(TAG "AstroCrisp");
    log_value("at", image);
    log_value("hcr_el2", hcr);
    log_value("sctlr_el2", sctlr);
    log_puts("\n");
    if (sctlr & 5u) fail("the MMU or the data cache is on");
    if (p->magic != PLAN_MAGIC || p->count > MAX_COPIES || !p->entry) fail("bad plan");
    if (overlap(image, p->image_bytes, LOG_PA, LOG_BYTES)) fail("the image is where the log is");
    for (uint32_t i = 0; i < p->count; i++) {
        const struct copy *c = &p->copies[i];
        if (((c->from | c->to | c->bytes) & (LINE - 1u)) || c->from > p->image_bytes || c->bytes > p->image_bytes - c->from)
            fail("bad copy");
        if (overlap(image, p->image_bytes, c->to, c->bytes)) fail("the image is where one of its parts goes");
    }
    if (overlap(image, p->image_bytes, p->clean_from, p->clean_to - p->clean_from)) fail("the image is in macOS's memory");
    const uint64_t before = milliseconds();
    for (uint32_t i = 0; i < pieces.count; i++) clean(pieces.at[i].from, pieces.at[i].to);
    log_puts(TAG "cleaned the caches");
    log_value("ms", milliseconds() - before);
    log_puts("\n");
    keep_device_tree(fdt, image, p->image_bytes);
    for (uint32_t i = 0; i < p->count; i++) {
        const struct copy *c = &p->copies[i];
        const uint64_t start = milliseconds();
        copy(image + c->from, c->to, c->bytes);
        log_puts(TAG "copied");
        log_value("to", c->to);
        log_value("bytes", c->bytes);
        log_value("ms", milliseconds() - start);
        log_puts("\n");
    }
    __asm__ volatile("dsb sy\n\tic iallu\n\tdsb sy\n\tisb" ::: "memory");
    ((void (*)(void))(uintptr_t)p->entry)();
    fail("the EL2 stub returned");
}
