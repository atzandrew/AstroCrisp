/* The desktop's way to the panel (gpu/metal/present.c, all of it as it is) with a picture in which every pixel says where it is
 * from. Is each on the panel, once, and at its place? The Astro's panel stands on its side: macOS's top is its right edge. */
#include <stdio.h>
#include PRESENT

#include "mfcs.h"
#include "panfrost_bo.h"

enum { WIDE = PANEL_H, TALL = PANEL_W };

int IOConnectCallScalarMethod(uint32_t c, uint32_t s, const uint64_t *in, uint32_t n, uint64_t *out, uint32_t *count) { return -1; }
int malum_drm_call_scalar(uint32_t c, uint32_t s, const uint64_t *in, uint32_t n, uint64_t *out, uint32_t *count) { return -1; }

static uint16_t half(float f) { /* 0 to 1 */
    if (f <= 0) return 0;
    int e;
    const float m = frexpf(f, &e);
    return (uint16_t)((e + 14) << 10) + (uint16_t)lrintf((m * 2 - 1) * 1024);
}

int main(void) {
    setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
    if (!mfcs_init(0)) { puts("FAIL no GPU"); return 1; }
    int bad = 0;
    for (int n = 0; n < 3; n++) {
        const int wide = n == 1;
        const uint32_t texel = wide ? 8 : 4, pitch = (WIDE * texel + 63) & ~63u;
        void *from, *to;
        const uint32_t source = bo_new((uint64_t)pitch * TALL, &from), target = bo_new((uint64_t)PICTURE_PITCH * PANEL_H, &to);
        for (int y = 0; y < TALL; y++)
            for (int x = 0; x < WIDE; x++) {
                const uint8_t c[4] = {(uint8_t)x, (uint8_t)y, (uint8_t)(x >> 8 | y >> 8 << 4), 255}; /* blue, green, red */
                uint8_t *p = (uint8_t *)from + y * pitch + x * texel;
                if (wide) for (int i = 0; i < 4; i++) ((uint16_t *)p)[i] = half(c[i == 3 ? 3 : 2 - i] / 255.f);
                else memcpy(p, c, 4);
            }
        memset(to, 0xEE, (size_t)PICTURE_PITCH * PANEL_H);
        const struct mali_picture picture = {.handle = source, .width = WIDE, .height = TALL, .pitch = pitch, .pixel_format = (const uint32_t[]){80, 115, 81}[n]};
        struct mali_ctx *const ctx = mali_ctx_get();
        const struct mfcs_texture panel_memory = {.handle = target, .width = PANEL_W, .height = PANEL_H, .pitch = PICTURE_PITCH, .pixel_format = 80, .kind = MFCS_TEX_2D, .layers = 1, .levels = 1};
        bool in_place = false;
        mali_ctx_lock(ctx);
        panel.plane[n] = mali_wrap_texture_2d(ctx, &panel_memory, &in_place);
        mali_ctx_unlock(ctx);
        if (!panel.plane[n] || !in_place || !draw(0, &picture, n)) { puts("FAIL not drawn"); return 1; }

        static uint32_t seen[TALL][WIDE];
        memset(seen, 0, sizeof(seen));
        uint32_t wrong = 0, strange = 0, off[3][3] = {{0}}, missing = 0, twice = 0;
        for (int y = 0; y < PANEL_H; y++)
            for (int x = 0; x < PANEL_W; x++) {
                const uint8_t *p = (const uint8_t *)to + y * PICTURE_PITCH + x * 4;
                const int column = p[0] | (p[2] & 15) << 8, row = p[1] | p[2] >> 4 << 8, dc = column - y, dr = row - (PANEL_W - 1 - x);
                if (column >= WIDE || row >= TALL) { strange++, wrong++; continue; }
                seen[row][column]++, wrong += dc || dr;
                if (abs(dc) < 2 && abs(dr) < 2) off[dr + 1][dc + 1]++; else strange++;
            }
        uint32_t columns_missing = 0, columns_twice = 0, rows_missing = 0, rows_twice = 0;
        for (int y = 0; y < TALL; y++) for (int x = 0; x < WIDE; x++) missing += !seen[y][x], twice += seen[y][x] > 1;
        for (int x = 0; x < WIDE; x++) { uint32_t none = 0, more = 0; for (int y = 0; y < TALL; y++) none += !seen[y][x], more += seen[y][x] > 1; columns_missing += none > TALL / 2, columns_twice += more > TALL / 2; }
        for (int y = 0; y < TALL; y++) { uint32_t none = 0, more = 0; for (int x = 0; x < WIDE; x++) none += !seen[y][x], more += seen[y][x] > 1; rows_missing += none > WIDE / 2, rows_twice += more > WIDE / 2; }
        printf("%s %s: %u of %u pixels wrong; of the picture's pixels %u are missing and %u there more than once; columns missing %u, doubled %u; rows missing %u, doubled %u\n",
               wrong ? "FAIL" : "ok  ", (const char *[]){"BGRA8", "RGBA16F", "BGRA8 sRGB view"}[n], wrong, PANEL_W * PANEL_H, missing, twice, columns_missing, columns_twice, rows_missing, rows_twice);
        for (int r = 0; wrong && r < 3; r++) for (int c = 0; c < 3; c++) if (off[r][c]) printf("       %u from %+d columns, %+d rows\n", off[r][c], c - 1, r - 1);
        if (strange) printf("       %u from somewhere else\n", strange);
        bad += wrong != 0;
    }
    return bad != 0;
}
