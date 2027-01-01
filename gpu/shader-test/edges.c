/* edges size.air: does each thread learn the right size of its group, also in the last group of a row, a column or a layer that the grid
 * does not fill? kernels/size.ll writes it down. Groups with more threads than the GPU has room for go through combine_threads.c. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mfcs.h"
#include "panfrost_bo.h"

enum { THREADS = 1 << 16 };
static uint32_t packed(const uint32_t v[3]) { return v[0] | v[1] << 11 | v[2] << 22; }

int main(int argc, char **argv) {
    static const uint32_t GRID[][3] = {{37, 19, 1}, {1, 1, 1}, {8, 8, 1}, {9, 8, 1}, {8, 9, 1}, {64, 64, 1}, {65, 63, 1}, {33, 1, 1}, {5, 7, 3}, {31, 33, 5}, {100, 3, 2}, {7, 100, 1}, {3, 5, 17}},
                          GROUP[][3] = {{8, 8, 1}, {1, 1, 1}, {64, 1, 1}, {16, 4, 1}, {4, 4, 4}, {3, 5, 2}, {7, 1, 1}, {1, 9, 1}, {16, 16, 1}, {32, 32, 1}, {31, 17, 1}};
    static uint8_t air[1 << 16];
    char err[512] = "";
    setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
    FILE *f = argc > 1 ? fopen(argv[1], "rb") : NULL;
    if (!f) { puts("edges size.air"); return 2; }
    const size_t size = fread(air, 1, sizeof(air), f);
    fclose(f);
    void *at;
    if (!mfcs_init(0)) { puts("no GPU"); return 1; }
    const uint32_t out = bo_new(8 * THREADS, &at);
    struct mfcs_pipeline *p = mfcs_pipeline_create(air, size, "size", NULL, err, sizeof(err));
    if (!out || !p) { printf("no pipeline: %s\n", err); return 1; }
    unsigned count = 0, bad = 0;
    for (unsigned i = 0; i < sizeof(GRID) / sizeof(*GRID); i++) for (unsigned k = 0; k < sizeof(GROUP) / sizeof(*GROUP); k++) for (int whole = 0; whole < 2; whole++) {
        static struct mfcs_bindings b;
        const uint32_t *g = GRID[i], *t = GROUP[k];
        uint32_t groups[3], grid[3], wrong = 0, first = 0;
        for (int a = 0; a < 3; a++) groups[a] = (g[a] + t[a] - 1) / t[a], grid[a] = whole ? groups[a] * t[a] : g[a]; /* whole: dispatchThreadgroups: */
        const uint32_t threads = grid[0] * grid[1] * grid[2];
        if (threads > THREADS) continue;
        memset(&b, 0, sizeof(b)), memset(at, 0, 8 * THREADS);
        b.buffers[0] = (struct mfcs_buffer){.handle = out, .size = 8 * THREADS};
        const int ok = mfcs_dispatch(p, &b, groups, t, whole ? NULL : grid, err, sizeof(err));
        const uint32_t *got = at;
        for (uint32_t n = 0; ok && n < threads; n++) {
            const uint32_t place[3] = {n % grid[0], n / grid[0] % grid[1], n / grid[0] / grid[1]};
            uint32_t want[3];
            for (int a = 0; a < 3; a++) { const uint32_t left = grid[a] - place[a] / t[a] * t[a]; want[a] = left < t[a] ? left : t[a]; }
            if ((got[2 * n] != packed(want) || got[2 * n + 1] != packed(t)) && !wrong++) first = n;
        }
        for (uint32_t n = threads; ok && n < THREADS; n++) wrong += (got[2 * n] | got[2 * n + 1]) != 0; /* nobody else wrote */
        count++;
        if (ok && !wrong) continue;
        if (++bad <= 20) printf("WRONG %s %ux%ux%u in groups of %ux%ux%u: %u threads, first %u says %#x and %#x %s\n", whole ? "whole" : "grid", grid[0], grid[1], grid[2], t[0], t[1], t[2], wrong, first,
                                got[2 * first], got[2 * first + 1], ok ? "" : err);
    }
    printf("%u grids, %u wrong\n", count, bad);
    return bad != 0;
}
