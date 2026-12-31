/* Uses the Mali-G57 from a program in macOS, through the kernel driver of ../../kext.
 *   gpu jobs         single jobs without Mesa, also ones that must fail
 *   gpu draw         ../device-test: Apple's window server shaders, and every pixel checked
 *   gpu show [10]    a moving picture on the panel for ten seconds, drawn with the same shaders into IOSurfaces
 * build.sh puts Apple's shader functions into the program; neither they nor it belong in the repo. */
#include <errno.h>
#include <pthread.h>
#include "malum_drm_internal.h"
#include "drm-uapi/panfrost_drm.h"

struct embedded { const char *name; const uint8_t *start, *end; };
extern const struct embedded embedded_air[];
static void *air_function(const char *name, size_t *size);
#define EMBEDDED_AIR air_function
#define main device_test
#include "../device-test/device_test.c"
#undef main
#include "../../boot/font.h"

static void *air_function(const char *name, size_t *size) {
    for (const struct embedded *e = embedded_air; e->name; e++) {
        if (strcmp(e->name, name)) continue;
        void *copy = malloc(*size = (size_t)(e->end - e->start));
        return memcpy(copy, e->start, *size);
    }
    printf("no function %s\n", name);
    exit(2);
}

/* A buffer as the Metal plug-in will have one: the kernel's, on the connection that Mesa uses as well */
static int buffer_fd = -1;
uint32_t bo_new(uint64_t size, void **memory) {
    if (buffer_fd < 0) buffer_fd = malum_drm_open();
    const uint64_t in[2] = {size, MALUM_MALI_BO_UNMAPPED | MALUM_MALI_BO_WC};
    uint64_t out[3] = {0};
    uint32_t n = 3;
    mach_vm_address_t at = 0;
    mach_vm_size_t mapped = 0;
    if (buffer_fd < 0 || malum_drm_call_scalar(g_malum_drm_conn, MALUM_MALI_BO_ALLOC, in, 2, out, &n)) return 0;
    if (malum_bo_map(g_malum_drm_conn, (uint32_t)out[0], kIOMapAnywhere | 0x400u, &at, &mapped)) return 0;
    *memory = (void *)(uintptr_t)at;
    return (uint32_t)out[0];
}

/* ---- jobs ---- */

struct memory { uint32_t handle; uint64_t gpu; volatile uint32_t *cpu; };

static struct memory memory_new(int fd, uint32_t size) {
    struct memory m = {0};
    struct drm_panfrost_create_bo create = {.size = size, .flags = PANFROST_BO_NOEXEC};
    if (drmIoctl(fd, DRM_IOCTL_PANFROST_CREATE_BO, &create)) return m;
    struct drm_panfrost_mmap_bo map = {.handle = create.handle};
    if (drmIoctl(fd, DRM_IOCTL_PANFROST_MMAP_BO, &map)) return m;
    void *p = malum_drm_mmap(NULL, size, 3, 1, fd, (long long)map.offset);
    if (p != (void *)-1) m = (struct memory){create.handle, create.offset, p};
    return m;
}

/* A job that writes 64 bits; the words are those of a "Write Value Job" in Mesa's v9.xml */
static int write_job(int fd, struct memory m, uint64_t to, uint64_t value, uint32_t slot, uint32_t sync, uint64_t *us) {
    for (int i = 0; i < 32; i++) m.cpu[i] = 0;
    m.cpu[4] = 2u << 1 | 1u << 16, m.cpu[8] = (uint32_t)to, m.cpu[9] = (uint32_t)(to >> 32), m.cpu[10] = 7;
    m.cpu[12] = (uint32_t)value, m.cpu[13] = (uint32_t)(value >> 32);
    struct drm_panfrost_submit job = {.jc = m.gpu, .bo_handles = (uintptr_t)&m.handle, .bo_handle_count = 1, .requirements = slot ? 0 : PANFROST_JD_REQ_FS, .out_sync = sync};
    struct timespec a, z;
    clock_gettime(CLOCK_MONOTONIC, &a);
    if (drmIoctl(fd, DRM_IOCTL_PANFROST_SUBMIT, &job)) return -errno;
    struct drm_panfrost_wait_bo wait = {.handle = m.handle, .timeout_ns = INT64_MAX};
    if (drmIoctl(fd, DRM_IOCTL_PANFROST_WAIT_BO, &wait)) return -errno;
    clock_gettime(CLOCK_MONOTONIC, &z);
    *us = (uint64_t)((z.tv_sec - a.tv_sec) * 1000000 + (z.tv_nsec - a.tv_nsec) / 1000);
    return malum_drm_syncobj_lost(sync) ? 1 : 0;
}

static void result(int good, const char *what, uint64_t us) {
    printf("%s %s, %llu us\n", good ? "ok  " : "FAIL", what, (unsigned long long)us), failures += !good;
}

static int jobs(void) {
    const int fd = malum_drm_open();
    if (fd < 0) return perror("no GPU"), 1;
    struct drm_panfrost_get_param id = {.param = DRM_PANFROST_PARAM_GPU_PROD_ID}, cores = {.param = DRM_PANFROST_PARAM_SHADER_PRESENT};
    drmIoctl(fd, DRM_IOCTL_PANFROST_GET_PARAM, &id), drmIoctl(fd, DRM_IOCTL_PANFROST_GET_PARAM, &cores);
    printf("GPU %llx, cores %llx\n", (unsigned long long)id.value, (unsigned long long)cores.value);
    uint32_t sync = 0;
    const struct memory m = memory_new(fd, 4096);
    if (!m.cpu || drmSyncobjCreate(fd, 0, &sync)) return perror("no memory"), 1;
    volatile uint64_t *to = (volatile uint64_t *)(m.cpu + 64);
    uint64_t us = 0, total = 0, most = 0;
    int r = write_job(fd, m, m.gpu + 256, 0x4153544f43524950ull, 1, sync, &us);
    result(!r && *to == 0x4153544f43524950ull && m.cpu[0] == 1, "a job writes its value", us);
    int right = 0;
    for (unsigned i = 0; i < 1000; i++) {
        right += !write_job(fd, m, m.gpu + 256, i * 0x100000001ull, i & 1, sync, &us) && *to == i * 0x100000001ull;
        total += us, most = us > most ? us : most;
    }
    printf("%s 1000 jobs on both slots, %d right, %llu us each, %llu at most\n", right == 1000 ? "ok  " : "FAIL", right, (unsigned long long)total / 1000, (unsigned long long)most);
    failures += right != 1000;
    *to = 5;
    r = write_job(fd, m, 0x7f000000ull + 0x40000000ull, 1, 1, sync, &us);
    result(r == 1 && *to == 5, "a job that writes where there is no memory is reported as lost", us);
    result(write_job(fd, m, m.gpu + 256, 6, 1, sync, &us) == -ECANCELED, "the next one waits for a word from the program", us);
    result(malum_drm_submission_failed() && !malum_drm_clear_loss(), "which it gives", 0);
    r = write_job(fd, m, m.gpu + 256, 7, 1, sync, &us);
    result(!r && *to == 7, "then jobs run again", us);
    result(!drmCloseBufferHandle(fd, m.handle), "the memory goes back", 0);
    printf("%s\n", failures ? "there are failures" : "all right");
    return failures != 0;
}

/* ---- show ---- */

typedef const void *Ref;
typedef struct { double x, y, width, height; } Rect;
extern Ref CFDictionaryCreateMutable(Ref, long, const void *, const void *), CFNumberCreate(Ref, long, const void *);
extern void CFDictionarySetValue(Ref, Ref, Ref);
extern const char kCFTypeDictionaryKeyCallBacks[], kCFTypeDictionaryValueCallBacks[];
extern const Ref kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat, kIOSurfaceBytesPerRow;
extern Ref IOSurfaceCreate(Ref);
extern uint32_t IOSurfaceGetID(Ref);
extern size_t IOSurfaceGetBytesPerRow(Ref);
extern int IOMobileFramebufferGetMainDisplay(Ref *), IOMobileFramebufferGetDisplaySize(Ref, double *);
extern int IOMobileFramebufferSwapBegin(Ref, int *), IOMobileFramebufferSwapEnd(Ref), IOMobileFramebufferSwapSetLayer(Ref, int, Ref, Rect, Rect, int);

#define LW 1088 /* the picture of the text */
#define LH 160

static void write_text(uint8_t *to, int x, int y, int scale, uint32_t color, const char *s) {
    for (; *s; s++, x += 16 * scale)
        for (int v = 0; v < 32 * scale; v++)
            for (int u = 0; u < 16 * scale; u++)
                if (font[*s - 32][v / scale] & 0x8000u >> u / scale && y + v < LH && x + u < LW) memcpy(to + 4 * ((y + v) * LW + x + u), &color, 4);
}

struct item { struct mfrp_pipeline *p; uint32_t texture; int tw, th; float x, y, w, h, turn; };

static int add(struct mfrp_pass *pass, const struct item *it, int w, int h, char *err, size_t n) {
    float v[4][7] = {{0}};
    for (int i = 0; i < 4; i++) {
        const float s = i & 1, u = i >> 1, dx = (s - .5f) * it->w, dy = (u - .5f) * it->h;
        const float x = it->x + dx * cosf(it->turn) - dy * sinf(it->turn), y = it->y + dx * sinf(it->turn) + dy * cosf(it->turn);
        if (!it->texture) {
            const px c = {.05f + .25f * s, .1f + .1f * u, .35f - .2f * s + .2f * u, 1};
            v[i][0] = c.r, v[i][1] = c.g, v[i][2] = c.b, v[i][3] = 1, v[i][4] = x, v[i][5] = y;
        } else v[i][0] = x, v[i][1] = y, v[i][4] = s, v[i][5] = u, v[i][6] = 1;
    }
    const float matrix[16] = {2.f / w, 0, 0, 0, 0, -2.f / h, 0, 0, 0, 0, 1, 0, -1, 1, 0, 1};
    static const float args[8] = {0};
    struct mfrp_draw_state s = {.pipeline = it->p, .viewport = {0, 0, w, h, 0, 1}, .depth_compare = 7};
    s.vs.buffers[0].bytes = v, s.vs.buffers[0].bytes_len = sizeof(v);
    s.vs.buffers[1].bytes = matrix, s.vs.buffers[1].bytes_len = sizeof(matrix);
    s.fs.buffers[0].bytes = args, s.fs.buffers[0].bytes_len = sizeof(args);
    if (it->texture) s.fs.textures[0] = (struct mfcs_texture){.handle = it->texture, .width = it->tw, .height = it->th, .pitch = 4 * it->tw, .pixel_format = BGRA8, .layers = 1, .levels = 1};
    s.fs.samplers[0] = (struct mfcs_sampler){.valid = 1, .min_linear = 1, .mag_linear = 1, .normalized = 1};
    const struct mfrp_draw d = {.primitive = STRIP, .vertex_count = 4, .instance_count = 1};
    return mfrp_draw(pass, &s, &d, err, n);
}

static int show(int seconds) {
    setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
    void *a, *b;
    const uint32_t picture = bo_new(4 * TW * TH, &a), label = bo_new(4 * LW * LH, &b);
    if (!picture || !label) return perror("no GPU"), 1;
    for (int i = 0; i < TW * TH; i++) {
        const int x = i % TW, y = i / TW, light = ((x >> 3) + (y >> 3)) & 1;
        const uint8_t c[4] = {(uint8_t)(light ? 230 : 40), (uint8_t)(60 + 3 * y), (uint8_t)(60 + 3 * x), 255};
        memcpy((uint8_t *)a + 4 * i, c, 4);
    }
    for (int i = 0; i < LW * LH; i++) memcpy((uint8_t *)b + 4 * i, &(uint32_t){0xB0101820u}, 4);
    write_text(b, 32, 12, 2, 0xFFFFFFFFu, "Hello from the Mali GPU");
    write_text(b, 34, 100, 1, 0xFFB0C0FFu, "macOS, drawn with Apple's window server shaders");

    Ref display = NULL;
    double size[2] = {0};
    if (IOMobileFramebufferGetMainDisplay(&display) || !display || IOMobileFramebufferGetDisplaySize(display, size)) return puts("no display"), 1;
    const int w = (int)size[0], h = (int)size[1];
    const int32_t numbers[] = {w, h, 4, 0x42475241, (4 * w + 63) & ~63};
    const Ref keys[] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat, kIOSurfaceBytesPerRow};
    const Ref wanted = CFDictionaryCreateMutable(NULL, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
    for (int i = 0; i < 5; i++) CFDictionarySetValue(wanted, keys[i], CFNumberCreate(NULL, 3, &numbers[i]));
    if (!mfcs_init(0)) return puts("no GPU"), 1;
    Ref surface[2];
    uint32_t handle[2];
    for (int i = 0; i < 2; i++) {
        uint64_t out[3] = {0};
        uint32_t n = 3;
        if (!(surface[i] = IOSurfaceCreate(wanted))) return puts("no surface"), 1;
        const uint64_t in[2] = {IOSurfaceGetID(surface[i]), MALUM_MALI_BO_UNMAPPED};
        const int error = malum_drm_call_scalar(g_malum_drm_conn, MALUM_MALI_BO_IMPORT_IOSURFACE, in, 2, out, &n);
        if (error) return printf("the GPU does not take the surface: %x\n", error), 1;
        handle[i] = (uint32_t)out[0];
    }
    const uint32_t pitch = (uint32_t)IOSurfaceGetBytesPerRow(surface[0]);
    char err[1024] = "";
    const struct test color = {.vertex = "SimpleColorVertex", .fragment = "SimpleColorFragment"}, window = {.vertex = "UberCompositeVertex", .fragment = "UberCompositeFragment", .blend = 1, .w = 1};
    struct mfrp_pipeline *flat = pipeline(&color, err, sizeof(err)), *uber = pipeline(&window, err, sizeof(err));
    if (!flat || !uber) return printf("FAIL %s\n", err), 1;
    printf("panel %d x %d, %u bytes a line\n", w, h, pitch);
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    unsigned frames = 0;
    uint64_t gpu = 0;
    float at = 0;
    for (; at < seconds; frames++) {
        clock_gettime(CLOCK_MONOTONIC, &t);
        at = (float)(t.tv_sec - t0.tv_sec) + (float)(t.tv_nsec - t0.tv_nsec) / 1e9f;
        const int i = frames & 1;
        struct mfrp_pass_desc pd = {.width = w, .height = h, .samples = 1, .layers = 1};
        pd.color[0] = (struct mfrp_attachment){.pixel_format = BGRA8, .handle = handle[i], .width = w, .height = h, .pitch = pitch, .load = 2, .store = 1, .clear = {0, 0, 0, 1}};
        struct mfrp_pass *pass = mfrp_pass_begin(&pd, err, sizeof(err));
        int good = pass != NULL;
        const struct item back = {.p = flat, .x = w / 2.f, .y = h / 2.f, .w = w, .h = h};
        if (good) good = add(pass, &back, w, h, err, sizeof(err));
        for (int k = 0; k < 5 && good; k++) {
            const float phase = at * .8f + k * 1.2566f;
            const struct item it = {uber, picture, TW, TH, w / 2.f + 850 * cosf(phase), h / 2.f + 330 * sinf(phase), 260, 260, at * (k & 1 ? 1.f : -1.f)};
            good = add(pass, &it, w, h, err, sizeof(err));
        }
        const struct item text = {uber, label, LW, LH, w / 2.f, h / 2.f, LW, LH, 0};
        if (good) good = add(pass, &text, w, h, err, sizeof(err));
        uint64_t us = 0;
        if (!good && pass) mfrp_pass_abort(pass);
        if (!good || !mfrp_pass_end(pass, &us, err, sizeof(err))) return printf("FAIL %s\n", err), 1;
        gpu += us;
        int ticket = 0, error = IOMobileFramebufferSwapBegin(display, &ticket);
        const Rect all = {0, 0, w, h};
        if (!error) error = IOMobileFramebufferSwapSetLayer(display, 0, surface[i], all, all, 0);
        if (!error) error = IOMobileFramebufferSwapEnd(display);
        if (error) return printf("FAIL swap: %x\n", error), 1;
    }
    printf("ok   %u pictures in %.1f s, %.2f ms each for the GPU\n", frames, at, gpu / 1000. / frames);
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc > 1 && !strcmp(argv[1], "jobs")) return jobs();
    if (argc > 1 && !strcmp(argv[1], "draw")) return device_test(2, (char *[]){argv[0], (char *)"", NULL});
    if (argc > 1 && !strcmp(argv[1], "show")) return show(argc > 2 ? atoi(argv[2]) : 10);
    puts("gpu jobs | draw | show [seconds]");
    return 2;
}
