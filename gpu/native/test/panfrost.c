/* SPDX-License-Identifier: MIT */
#include "kernel.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>

#include "drm-uapi/panfrost_drm.h"
#include "genxml/gen_macros.h"
#include "pan_samples.h"

static int fd = -1;
static struct memory all[4096];
static unsigned count;
static bool dry; /* no GPU: the jobs are only checked */
int panfrost_open_node(void); /* open_node.c, or fake_panfrost.c */

static uint64_t param(uint32_t what) {
    struct drm_panfrost_get_param p = {.param = what};
    return drmIoctl(fd, DRM_IOCTL_PANFROST_GET_PARAM, &p) ? 0 : p.value;
}
bool gpu_open(struct mali_gpu *gpu) {
    if (fd < 0 && (fd = panfrost_open_node()) < 0) return false;
    dry = getenv("NO_GPU") != NULL;
    const uint64_t cores = param(DRM_PANFROST_PARAM_SHADER_PRESENT), features = param(DRM_PANFROST_PARAM_THREAD_FEATURES);
    *gpu = (struct mali_gpu){.cores = (uint32_t)__builtin_popcountll(cores), .core_range = cores ? 64u - (uint32_t)__builtin_clzll(cores) : 0,
        .threads = (uint32_t)param(DRM_PANFROST_PARAM_MAX_THREADS), .group_threads = (uint32_t)param(DRM_PANFROST_PARAM_THREAD_MAX_WORKGROUP_SZ),
        .registers = features & 0xffff, .tasks = MAX2((uint32_t)features >> 24, 1), .stacks = (uint32_t)param(DRM_PANFROST_PARAM_THREAD_TLS_ALLOC)};
    /* a register that says 0 has nothing to say: Mesa's values for this generation */
    if (!gpu->threads) gpu->threads = 512;
    if (!gpu->group_threads) gpu->group_threads = gpu->threads;
    if (!gpu->registers) gpu->registers = 32 * gpu->threads;
    if (!gpu->stacks) gpu->stacks = gpu->threads;
    gpu->tiler_levels = param(DRM_PANFROST_PARAM_TILER_FEATURES) >> 8 & 15;
    const struct memory positions = gpu_memory(pan_sample_positions_buffer_size(), MEMORY_READ);
    if (!cores || !positions.at.gpu) return false;
    pan_upload_sample_positions(positions.at.cpu), gpu->sample_positions = positions.at.gpu;
    return true;
}

/* panfrost has no memory that the GPU can't write, so MEMORY_READ is only noted */
static struct memory create(uint64_t size, unsigned flags, uint32_t kernel_flags) {
    struct memory m = {.size = (size + 4095) & ~4095ull, .flags = flags};
    struct drm_panfrost_create_bo bo = {.size = (uint32_t)m.size, .flags = kernel_flags};
    if (m.size >> 32 || count == ARRAY_SIZE(all) || drmIoctl(fd, DRM_IOCTL_PANFROST_CREATE_BO, &bo)) return (struct memory){0};
    m.handle = bo.handle, m.at.gpu = bo.offset;
    if (!(flags & MEMORY_GPU_ONLY)) {
        struct drm_panfrost_mmap_bo map = {.handle = bo.handle};
        void *p = drmIoctl(fd, DRM_IOCTL_PANFROST_MMAP_BO, &map) ? MAP_FAILED : mmap(NULL, m.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)map.offset);
        if (p == MAP_FAILED) return (struct memory){0};
        m.at.cpu = p; /* new memory is zero */
    }
    return all[count++] = m;
}
struct memory gpu_memory(uint64_t size, unsigned flags) { return create(size, flags, flags & MEMORY_CODE ? 0 : PANFROST_BO_NOEXEC); }
struct mali_heap gpu_heap(uint64_t size) {
    const struct memory m = create(size, MEMORY_GPU_ONLY, PANFROST_BO_NOEXEC | PANFROST_BO_HEAP);
    return (struct mali_heap){m.at.gpu, m.size, m.handle};
}
struct mali_ptr gpu_block(void *context, uint32_t size, uint32_t *got) {
    const struct memory m = gpu_memory(MAX2(size, 1u << 18), *(const unsigned *)context);
    *got = (uint32_t)m.size;
    return m.at;
}

static const char *chain(uint64_t at, bool fragment, unsigned ms) {
    static uint32_t handles[ARRAY_SIZE(all)], done;
    const char *wrong = dry ? jobs_places(all, count, at) : NULL;
    if (wrong) return wrong;
    for (unsigned i = 0; i < count; i++) handles[i] = all[i].handle;
    if (!done && drmSyncobjCreate(fd, 0, &done)) return "no syncobj";
    struct drm_panfrost_submit submit = {.jc = at, .bo_handles = (uintptr_t)handles, .bo_handle_count = count, .out_sync = done,
                                         .requirements = fragment ? PANFROST_JD_REQ_FS : 0};
    __sync_synchronize();
    if (drmSyncobjReset(fd, &done, 1) || drmIoctl(fd, DRM_IOCTL_PANFROST_SUBMIT, &submit)) return "refused";
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    const bool ended = !drmSyncobjWait(fd, &done, 1, now.tv_sec * 1000000000ll + now.tv_nsec + ms * 1000000ll, 0, NULL);
    __sync_synchronize();
    if (!dry && (wrong = jobs_fault(all, count, at))) return wrong;
    return ended ? NULL : "did not end";
}
/* One after the other, and nothing else of this program in between: that is what makes it a pass */
const char *gpu_run(const struct mali_work *work, unsigned ms) {
    static char text[200];
    for (int i = 0; i < 2; i++) {
        const uint64_t at = i ? work->fragment : work->first;
        const char *wrong = at ? chain(at, i, ms) : NULL;
        if (!wrong) continue;
        snprintf(text, sizeof(text), "%s%s", !work->fragment ? "" : i ? "the pixels: " : "the draws: ", wrong);
        return text;
    }
    return NULL;
}
bool gpu_counted(struct gpu_counts *to) { return (void)to, false; }
