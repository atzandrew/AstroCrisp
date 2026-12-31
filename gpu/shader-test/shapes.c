/* One kernel over many shapes of the grid: Malum's copy (pectin_copy_bytes), each copy compared with its source.
 * Hangs of the GPU depend on the shape and not on the kernel's words, and a program shows only the shapes that it uses. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "mfcs.h"
#include "mfcs_copy_bytes_air.h"
#include "panfrost_bo.h"

enum { ROWS = 80, PITCH = 4 * 64 * 64, SIZE = PITCH * ROWS, SLOW = 200 /* ms */ };
static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

int main(void) {
    static const uint32_t W[] = {1, 2, 3, 4, 5, 7, 8, 16, 33, 64}, H[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 12, 16, 17, 31, 32, 64, 70}, D[] = {1, 2, 5, 16}, GROUP[] = {64, 16, 8};
    setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
    char err[512] = "";
    void *source, *target;
    if (!mfcs_init(0)) { puts("no GPU"); return 1; }
    const uint32_t from = bo_new(SIZE, &source), to = bo_new(SIZE, &target);
    uint8_t *src = malloc(SIZE); /* the GPU's memory is slow to read here */
    if (!from || !to || !src) { puts("no memory"); return 1; }
    for (uint32_t i = 0; i < SIZE; i++) src[i] = (uint8_t)(i * 2654435761u >> 23);
    memcpy(source, src, SIZE);
    struct mfcs_pipeline *p = mfcs_pipeline_create(kMfcsCopyAir, sizeof(kMfcsCopyAir), MFCS_COPY_KERNEL, NULL, err, sizeof(err));
    if (!p) { puts(err); return 1; }
    unsigned bad = 0, count = 0;
    const double start = now();
    for (unsigned d = 0; d < 4; d++) for (unsigned g = 0; g < 3; g++) for (unsigned x = 0; x < 10; x++) for (unsigned y = 0; y < 16; y++) {
        static struct mfcs_bindings b;
        const uint32_t w = W[x], h = H[y], words = w * GROUP[g] - 1, bytes = words * 4 - 6, params[8] = {0, 0, bytes, h, PITCH, PITCH, words, 0};
        memset(&b, 0, sizeof(b));
        b.buffers[0] = (struct mfcs_buffer){.handle = to, .size = SIZE}, b.buffers[1] = (struct mfcs_buffer){.handle = from, .size = SIZE};
        b.buffers[2].bytes = params, b.buffers[2].bytes_len = sizeof(params);
        memset(target, 0, (size_t)PITCH * h);
        const double t = now();
        const int ok = mfcs_dispatch(p, &b, (uint32_t[3]){w, h, D[d]}, (uint32_t[3]){GROUP[g], 1, 1}, (uint32_t[3]){words, h, D[d]}, err, sizeof(err));
        const double ms = now() - t;
        unsigned wrong = 0;
        for (uint32_t row = 0; row < h; row++) wrong += memcmp((uint8_t *)target + row * PITCH, src + row * PITCH, bytes) != 0;
        count++;
        if (ok && !wrong && ms < SLOW) continue;
        if (++bad <= 20) printf("WRONG %u x %u x %u groups of %u: %s, %u rows wrong, %.0f ms %s\n", w, h, D[d], GROUP[g], ok ? "ran" : "failed", wrong, ms, ok ? "" : err);
        if (now() - start > 45000) { puts("stopped after 45 s"); goto end; }
    }
end:
    printf("%u shapes, %u wrong, %.1f s\n", count, bad, (now() - start) / 1e3);
    return bad != 0;
}
