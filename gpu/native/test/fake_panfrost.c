/* SPDX-License-Identifier: MIT */
/* panfrost's calls without a GPU, so that the job check can look at every chain on this computer. Nothing runs: memory keeps what the
 * CPU wrote. The numbers are the Astro's G57's. */
#include <errno.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xf86drm.h>

#include "drm-uapi/panfrost_drm.h"

static int memory = -1;
static struct { uint64_t offset, gpu; } bos[8192];
static uint32_t count;
static uint64_t file, space = 32ull << 20;

/* Each that opens it has addresses of its own. One at a time here: the one before gets EBADF */
int panfrost_open_node(void) { return count = 0, file = 0, space = 32ull << 20, memory = memfd_create("gpu", MFD_CLOEXEC); }

int drmIoctl(int fd, unsigned long request, void *arg) {
    if (fd != memory) return errno = EBADF, -1;
    switch (request) {
    case DRM_IOCTL_PANFROST_GET_PARAM: {
        struct drm_panfrost_get_param *p = arg;
        switch (p->param) {
        case DRM_PANFROST_PARAM_SHADER_PRESENT: p->value = 0x50005; break;
        case DRM_PANFROST_PARAM_MAX_THREADS: case DRM_PANFROST_PARAM_THREAD_TLS_ALLOC: p->value = 1024; break;
        case DRM_PANFROST_PARAM_THREAD_MAX_WORKGROUP_SZ: p->value = 512; break;
        case DRM_PANFROST_PARAM_THREAD_FEATURES: p->value = 4u << 24 | 32768; break;
        case DRM_PANFROST_PARAM_TILER_FEATURES: p->value = 0x809; break;
        default: p->value = 0;
        }
        return 0;
    }
    case DRM_IOCTL_PANFROST_CREATE_BO: {
        struct drm_panfrost_create_bo *b = arg;
        const uint64_t size = (b->size + 0xffffull) & ~0xffffull; /* this computer may have large pages */
        if (count == sizeof(bos) / sizeof(*bos) || space + size > 1ull << 32 || ftruncate(memory, (off_t)(file + size))) return errno = ENOMEM, -1;
        bos[count].offset = file, bos[count].gpu = b->offset = space, b->handle = ++count, file += size, space += size + 0x10000; /* a gap finds what goes over the end */
        return 0;
    }
    case DRM_IOCTL_PANFROST_MMAP_BO: {
        struct drm_panfrost_mmap_bo *m = arg;
        return m->offset = bos[m->handle - 1].offset, 0;
    }
    case DRM_IOCTL_PANFROST_GET_BO_OFFSET: {
        struct drm_panfrost_get_bo_offset *o = arg;
        return o->offset = bos[o->handle - 1].gpu, 0;
    }
    case DRM_IOCTL_PANFROST_SUBMIT: return 0;
    default: return errno = EINVAL, -1;
    }
}
int drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle) { return *handle = 1, 0; }
int drmSyncobjReset(int fd, const uint32_t *handles, uint32_t n) { return 0; }
int drmSyncobjWait(int fd, uint32_t *handles, unsigned n, int64_t until, unsigned flags, uint32_t *first) { return 0; }
int drmSyncobjExportSyncFile(int fd, uint32_t handle, int *file) { return errno = EINVAL, -1; }
