/* The EL2 stub's own page tables. Addresses stay physical ones, and all memory stays what it is with the MMU off: Device memory, where each
 * access waits for the one before it. The lock and what the stub shares with macOS count on that order. Only the console's picture
 * is Normal memory without a cache, where writes are put together: without that, each eight bytes took 0.4 us, and a screen of text 2 to 3 s. */
#ifndef ASTRO_TABLES_H
#define ASTRO_TABLES_H
#include "font.h"

#define MB2 0x200000ull
#define PICTURE_ROOM (5u * MB2)
enum { AS_DEVICE = 0, AS_PICTURE = 1, AS_CODE = 2 }; /* the places in MAIR_EL2 */
#define ENTRY_(kind) (1ull << 10 | 1ull << 6 | 2ull << 8 | (uint64_t)(kind) << 2 | ((kind) == AS_CODE ? 0 : 1ull << 54) | 1u) /* used, EL2 may write, shared, no code */

static uint64_t t_all[512] __attribute__((aligned(4096))), t_gigabyte[512] __attribute__((aligned(4096))), t_stub[512] __attribute__((aligned(4096)));
extern const char _start[];

/* Once, on the first core */
static void tables_make(void) {
    _Static_assert(!(FB_PA & (MB2 - 1u)) && PICTURE_ROOM >= 1080u * 2340u * 4u && FB_PA + PICTURE_ROOM <= PICTURES_PA, "the console's picture has blocks of its own");
    _Static_assert(sizeof(font) >= 4096u, "so the page where the font starts has no variables");
    const uint64_t stub = (uint64_t)(uintptr_t)_start, block = stub & ~(MB2 - 1u), gigabyte = stub >> 30, code_end = ((uint64_t)(uintptr_t)font | 4095u) + 1u; /* the font is behind the code */
    for (uint64_t i = 0; i < 512u; i++) {
        t_all[i] = i << 30 | ENTRY_(AS_DEVICE);
        const uint64_t at = gigabyte << 30 | i << 21, page = block | i << 12;
        t_gigabyte[i] = at | (at >= FB_PA && at < FB_PA + PICTURE_ROOM ? ENTRY_(AS_PICTURE) : ENTRY_(AS_DEVICE));
        t_stub[i] = page | 2u | (page >= stub && page < code_end ? ENTRY_(AS_CODE) : ENTRY_(AS_DEVICE));
    }
    t_gigabyte[block >> 21 & 511u] = (uint64_t)(uintptr_t)t_stub | 3u;
    t_all[gigabyte] = (uint64_t)(uintptr_t)t_gigabyte | 3u;
    __asm__ volatile("dsb sy");
}

/* On each core. The data cache stays off, so code is the only thing in a cache, as before */
static void tables_use(void) {
    const uint64_t size = READ(id_aa64mmfr0_el1) & 15u;
    WRITE(mair_el2, 0x00ull << 8 * AS_DEVICE | 0x44ull << 8 * AS_PICTURE | 0xFFull << 8 * AS_CODE);
    WRITE(tcr_el2, 1u << 31 | 1u << 23 | (size > 5u ? 5u : size) << 16 | (64u - 39u)); /* 39 bits, pages of 4 KiB, the tables are not in a cache */
    WRITE(ttbr0_el2, (uint64_t)(uintptr_t)t_all);
    __asm__ volatile("isb\n\ttlbi alle2\n\tdsb nsh\n\tisb");
    WRITE(sctlr_el2, READ(sctlr_el2) | 1u);
    __asm__ volatile("isb");
}
#endif
