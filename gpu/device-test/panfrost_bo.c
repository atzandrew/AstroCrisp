/* The calls that Malum's render code makes to the kernel (its xf86drm.h), on Linux's panfrost instead of macOS.
 *
 * The buffers belong to a connection of their own. Mesa has another one and imports them as dma-bufs, as it imports the
 * plug-in's buffers on macOS. Their CPU mappings are uncached, so there is no cache to look after. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "drm-uapi/drm.h"
#include "drm-uapi/panfrost_drm.h"
#include "panfrost_bo.h"

#define FIRST 1000u
static struct { int fd; uint64_t size; void *memory; } bos[1024];
static uint32_t count;
static int owner = -1;

static int open_gpu(void) {
    for (int i = 128; i < 136; i++) {
        char path[32], name[32] = "";
        snprintf(path, sizeof(path), "/dev/dri/renderD%d", i);
        const int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        struct drm_version version = {.name = name, .name_len = sizeof(name) - 1};
        if (!ioctl(fd, DRM_IOCTL_VERSION, &version) && !strcmp(name, "panfrost")) return fd;
        close(fd);
    }
    errno = ENODEV;
    return -1;
}

uint32_t bo_new(uint64_t size, void **memory) {
    if (owner < 0) owner = open_gpu();
    if (owner < 0 || count == sizeof(bos) / sizeof(bos[0])) return 0;
    struct drm_panfrost_create_bo create = {.size = (uint32_t)((size + 4095) & ~4095ull), .flags = PANFROST_BO_NOEXEC};
    if (ioctl(owner, DRM_IOCTL_PANFROST_CREATE_BO, &create)) return 0;
    struct drm_panfrost_mmap_bo map = {.handle = create.handle};
    struct drm_prime_handle prime = {.handle = create.handle, .flags = DRM_CLOEXEC | DRM_RDWR};
    if (ioctl(owner, DRM_IOCTL_PANFROST_MMAP_BO, &map) || ioctl(owner, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime)) return 0;
    void *p = mmap(NULL, create.size, PROT_READ | PROT_WRITE, MAP_SHARED, owner, (off_t)map.offset);
    if (p == MAP_FAILED) return 0;
    memset(p, 0, create.size);
    *memory = p;
    bos[count].fd = prime.fd, bos[count].size = create.size, bos[count].memory = p;
    return FIRST + count++;
}

void *bo_memory(uint32_t handle, uint64_t *size) {
    if (handle < FIRST || handle - FIRST >= count) return NULL;
    *size = bos[handle - FIRST].size;
    return bos[handle - FIRST].memory;
}

int malum_drm_open(void) { return open_gpu(); }
int malum_drm_open_conn(uint32_t connection) { (void)connection; return open_gpu(); }
int malum_drm_wrap_kernel_bo(uint32_t handle, uint64_t bytes, int cached) {
    (void)cached;
    if (handle < FIRST || handle - FIRST >= count || bytes > bos[handle - FIRST].size) { errno = EINVAL; return -1; }
    return bos[handle - FIRST].fd;
}
void malum_drm_forget_kernel_bo(uint32_t handle) { (void)handle; }
void malum_drm_drop_unimported_token(int token) { (void)token; }
int malum_drm_bo_sync(uint32_t handle, uint64_t offset, uint64_t length, uint32_t operation) {
    (void)handle, (void)offset, (void)length, (void)operation;
    atomic_thread_fence(memory_order_seq_cst);
    return 0;
}
int malum_drm_surface_writing(uint32_t surface, int step) { (void)surface, (void)step; return 0; }
int malum_drm_surfaces_wait(const uint32_t *surfaces, unsigned n, unsigned us) { (void)surfaces, (void)n, (void)us; return 0; }
/* panfrost has no word for a lost job here. The pixels tell. */
int malum_drm_check_submission(int fence_ok) { return fence_ok ? 0 : -EIO; }
int malum_drm_clear_loss(void) { return 0; }
int malum_drm_submission_failed(void) { return 0; }
int malum_drm_idle(void) { return 0; }
int malum_drm_syncobj_lost(uint32_t handle) { (void)handle; return 0; }
