/* Draws on the Astro's panel from a program in macOS, the way WindowServer does without a GPU: IOSurfaces and swaps of
 * IOMobileFramebuffer. `picture 10` moves a square for ten seconds. Built on Linux by build.py, without Apple's headers. */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include "../boot/font.h"

typedef const void *Ref;
typedef struct { double x, y, width, height; } Rect;
extern Ref CFDictionaryCreateMutable(Ref, long, const void *, const void *), CFNumberCreate(Ref, long, const void *);
extern void CFDictionarySetValue(Ref, Ref, Ref);
extern const char kCFTypeDictionaryKeyCallBacks[], kCFTypeDictionaryValueCallBacks[];
extern const Ref kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat;
extern Ref IOSurfaceCreate(Ref), IOServiceMatching(const char *);
extern int IOSurfaceLock(Ref, uint32_t, uint32_t *), IOSurfaceUnlock(Ref, uint32_t, uint32_t *);
extern void *IOSurfaceGetBaseAddress(Ref);
extern size_t IOSurfaceGetBytesPerRow(Ref);
extern uint32_t IOServiceGetMatchingService(uint32_t, Ref), mach_task_self_;
extern int IOMobileFramebufferGetMainDisplay(Ref *), IOMobileFramebufferOpen(uint32_t, uint32_t, uint32_t, Ref *);
extern int IOMobileFramebufferGetDisplaySize(Ref, double *), IOMobileFramebufferSwapBegin(Ref, int *), IOMobileFramebufferSwapEnd(Ref);
extern int IOMobileFramebufferSwapSetLayer(Ref, int, Ref, Rect, Rect, int);
extern int printf(const char *, ...), atoi(const char *);
extern uint64_t clock_gettime_nsec_np(int);
extern unsigned sleep(unsigned);

static uint32_t width, height, line;

static void fill(uint32_t *to, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
    for (uint32_t v = y; v < y + h && v < height; v++)
        for (uint32_t u = x; u < x + w && u < width; u++) to[v * line + u] = color;
}

static void text(uint32_t *to, uint32_t x, uint32_t y, uint32_t scale, uint32_t color, const char *s) {
    for (; *s; s++, x += 16u * scale)
        for (uint32_t v = 0; v < 32u; v++)
            for (uint32_t u = 0; u < 16u; u++)
                if (font[*s - 32][v] & 0x8000u >> u) fill(to, x + u * scale, y + v * scale, scale, scale, color);
}

/* Things that show at once if colours, corners or directions are wrong */
static void draw(uint32_t *to) {
    static const uint32_t bars[] = {0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu};
    static const char *const names[] = {"RED", "GREEN", "BLUE", "WHITE"};
    for (uint32_t y = 0; y < height; y++)
        for (uint32_t x = 0; x < width; x++) to[y * line + x] = 0xFF000000u | (x * 60u / width) << 16 | (y * 60u / height) << 8 | 40u;
    fill(to, 0, 0, width, 2, 0xFFFFFFFFu), fill(to, 0, height - 2u, width, 2, 0xFFFFFFFFu);
    fill(to, 0, 0, 2, height, 0xFFFFFFFFu), fill(to, width - 2u, 0, 2, height, 0xFFFFFFFFu);
    text(to, 120, 130, 5, 0xFFFFFFFFu, "Hello from macOS");
    text(to, 124, 310, 2, 0xFFB0C0FFu, "Drawn by a macOS program, through IOMobileFramebuffer");
    for (uint32_t i = 0; i < 4u; i++) {
        fill(to, 120u + i * 420u, 460, 380, 160, bars[i]);
        text(to, 140u + i * 420u, 640, 2, 0xFFFFFFFFu, names[i]);
    }
}

int main(int argc, char **argv) {
    const uint32_t seconds = argc > 1 ? (uint32_t)atoi(argv[1]) : 10u;
    Ref display = 0;
    int error = IOMobileFramebufferGetMainDisplay(&display);
    printf("main display: %x\n", error);
    if (error || !display) {
        const uint32_t service = IOServiceGetMatchingService(0, IOServiceMatching("AstroMobileFramebuffer"));
        error = service ? IOMobileFramebufferOpen(service, mach_task_self_, 0, &display) : -1;
        printf("service %x, opened: %x\n", service, error);
        if (error || !display) return 1;
    }
    double size[2] = {0, 0};
    error = IOMobileFramebufferGetDisplaySize(display, size);
    width = (uint32_t)size[0], height = (uint32_t)size[1];
    printf("size: %x, %u x %u\n", error, width, height);
    if (error || !width || !height || width > 4096u || height > 4096u) return 1;

    const int32_t numbers[] = {(int32_t)width, (int32_t)height, 4, 0x42475241}; /* BGRA */
    const Ref keys[] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat};
    const Ref wanted = CFDictionaryCreateMutable(0, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
    for (int i = 0; i < 4; i++) CFDictionarySetValue(wanted, keys[i], CFNumberCreate(0, 3, &numbers[i]));
    Ref surface[2];
    uint32_t *pixels[2], behind[2] = {100, 100};
    for (int i = 0; i < 2; i++) {
        surface[i] = IOSurfaceCreate(wanted);
        if (!surface[i] || IOSurfaceLock(surface[i], 0, 0)) return printf("no surface\n"), 1;
        pixels[i] = IOSurfaceGetBaseAddress(surface[i]);
        line = (uint32_t)IOSurfaceGetBytesPerRow(surface[i]) / 4u;
        draw(pixels[i]);
        IOSurfaceUnlock(surface[i], 0, 0);
    }

    const uint64_t start = clock_gettime_nsec_np(4), end = start + seconds * 1000000000ull;
    const uint32_t side = 120, top = height - side - 100u;
    const Rect all = {0, 0, width, height};
    uint32_t frames = 0;
    for (uint64_t now = start; now < end || !frames; now = clock_gettime_nsec_np(4), frames++) {
        const uint32_t i = frames & 1u, x = 100u + (uint32_t)((now - start) / 2000000u) % (width - side - 200u);
        IOSurfaceLock(surface[i], 0, 0);
        fill(pixels[i], behind[i], top, side, side, 0xFF202028u);
        fill(pixels[i], behind[i] = x, top, side, side, 0xFFFFC040u);
        IOSurfaceUnlock(surface[i], 0, 0);
        int ticket = 0;
        if ((error = IOMobileFramebufferSwapBegin(display, &ticket))) break;
        if ((error = IOMobileFramebufferSwapSetLayer(display, 0, surface[i], all, all, 0))) break;
        if ((error = IOMobileFramebufferSwapEnd(display))) break;
    }
    const uint32_t ms = (uint32_t)((clock_gettime_nsec_np(4) - start) / 1000000u);
    printf("%u pictures in %u ms, last error %x\n", frames, ms, error);
    return error != 0;
}
