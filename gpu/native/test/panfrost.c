/* SPDX-License-Identifier: MIT */
#include "panfrost.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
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
int panfrost_open_node(void); /* open_node.c, or fake_panfrost.c */

static uint64_t param(uint32_t what) {
    struct drm_panfrost_get_param p = {.param = what};
    return drmIoctl(fd, DRM_IOCTL_PANFROST_GET_PARAM, &p) ? 0 : p.value;
}
bool gpu_open(struct mali_gpu *gpu) {
    if (fd < 0 && (fd = panfrost_open_node()) < 0) return false;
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
    const struct memory positions = gpu_memory(pan_sample_positions_buffer_size(), 0);
    if (!cores || !positions.at.gpu) return false;
    pan_upload_sample_positions(positions.at.cpu), gpu->sample_positions = positions.at.gpu;
    return true;
}

struct memory gpu_memory(uint64_t size, unsigned flags) {
    struct memory m = {.size = (size + 4095) & ~4095ull};
    struct drm_panfrost_create_bo create = {.size = (uint32_t)m.size, .flags = (flags & MEMORY_CODE ? 0 : PANFROST_BO_NOEXEC) | (flags & MEMORY_GROWS ? PANFROST_BO_HEAP : 0)};
    if (m.size >> 32 || count == ARRAY_SIZE(all) || drmIoctl(fd, DRM_IOCTL_PANFROST_CREATE_BO, &create)) return (struct memory){0};
    m.handle = create.handle, m.at.gpu = create.offset;
    if (!(flags & (MEMORY_GPU_ONLY | MEMORY_GROWS))) {
        struct drm_panfrost_mmap_bo map = {.handle = create.handle};
        void *p = drmIoctl(fd, DRM_IOCTL_PANFROST_MMAP_BO, &map) ? MAP_FAILED : mmap(NULL, m.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)map.offset);
        if (p == MAP_FAILED) return (struct memory){0};
        m.at.cpu = p; /* new memory is zero */
    }
    return all[count++] = m;
}
struct mali_ptr gpu_block(void *context, uint32_t size, uint32_t *got) {
    const struct memory m = gpu_memory(MAX2(size, 1u << 18), *(const unsigned *)context);
    *got = (uint32_t)m.size;
    return m.at;
}

bool gpu_run(uint64_t chain, bool fragment, unsigned ms) {
    static uint32_t handles[ARRAY_SIZE(all)], done;
    for (unsigned i = 0; i < count; i++) handles[i] = all[i].handle;
    if (!done && drmSyncobjCreate(fd, 0, &done)) return false;
    struct drm_panfrost_submit submit = {.jc = chain, .bo_handles = (uintptr_t)handles, .bo_handle_count = count, .out_sync = done,
                                         .requirements = fragment ? PANFROST_JD_REQ_FS : 0};
    __sync_synchronize();
    if (drmSyncobjReset(fd, &done, 1) || drmIoctl(fd, DRM_IOCTL_PANFROST_SUBMIT, &submit)) return false;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    const bool ok = !drmSyncobjWait(fd, &done, 1, now.tv_sec * 1000000000ll + now.tv_nsec + ms * 1000000ll, 0, NULL);
    __sync_synchronize();
    return ok;
}

const char *gpu_fault(uint64_t chain) {
    static char text[128];
    for (unsigned n = 1; chain; n++) {
        const uint32_t *h = NULL;
        for (unsigned i = 0; i < count && !h; i++)
            if (all[i].at.cpu && chain - all[i].at.gpu < all[i].size) h = (const uint32_t *)((const uint8_t *)all[i].at.cpu + (chain - all[i].at.gpu));
        if (!h) return "a job is not in memory";
        if ((h[0] & 0xff) != 1) { /* 1: done */
            snprintf(text, sizeof(text), "job %u: status %#x at %#llx", n, h[0], (unsigned long long)h[3] << 32 | h[2]);
            return text;
        }
        chain = (uint64_t)h[7] << 32 | h[6];
    }
    return NULL;
}
