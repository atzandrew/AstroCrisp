/* Puts job_check() before panfrost's submit call. Link with -Wl,--wrap=drmIoctl; the driver under test stays as it is.
 * A chain that is refused does not reach the GPU: its fault is printed and the program ends with status 70.
 * JOB_CHECK=0: off. JOB_CHECK=2: also says at the end what was checked. */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#include "drm-uapi/drm.h"
#include "drm-uapi/panfrost_drm.h"
#include "job_check.h"

int __real_drmIoctl(int fd, unsigned long request, void *arg);

struct seen { int fd; uint32_t handle; struct job_memory memory; void *map; };
static struct seen *all;
static size_t count, room;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct job_gpu gpu;
static struct job_counts total;
static unsigned chains;
static int level = -1;

static void at_end(void) {
    fprintf(stderr, "job check: %u chains, %u jobs, of them %u compute, %u draws, %u passes: nothing wrong\n", chains, total.jobs, total.compute, total.draws, total.fragment);
    if (total.unlisted) fprintf(stderr, "job check: memory that the submit call did not name was used %u times\n", total.unlisted);
}
static uint64_t param(int fd, uint32_t what) {
    struct drm_panfrost_get_param p = {.param = what};
    return __real_drmIoctl(fd, DRM_IOCTL_PANFROST_GET_PARAM, &p) ? 0 : p.value;
}
static struct seen *lookup(int fd, uint32_t handle) {
    for (size_t i = 0; i < count; i++)
        if (all[i].fd == fd && all[i].handle == handle) return &all[i];
    return NULL;
}
static void forget(int fd, uint32_t handle) {
    struct seen *s = lookup(fd, handle);
    if (!s) return;
    if (s->map) munmap(s->map, s->memory.size);
    *s = all[--count];
}
static struct seen *learn(int fd, uint32_t handle, uint64_t size, bool heap, bool no_execute) {
    struct drm_panfrost_get_bo_offset at = {.handle = handle};
    if (__real_drmIoctl(fd, DRM_IOCTL_PANFROST_GET_BO_OFFSET, &at)) return NULL;
    if (!size) { /* it came from another connection */
        struct drm_prime_handle prime = {.handle = handle, .flags = DRM_CLOEXEC};
        if (__real_drmIoctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime)) return NULL;
        const off_t end = lseek(prime.fd, 0, SEEK_END);
        close(prime.fd);
        if (end <= 0) return NULL;
        size = (uint64_t)end;
    }
    if (count == room) {
        room = room ? room * 2 : 256;
        if (!(all = realloc(all, room * sizeof(*all)))) abort();
    }
    struct seen *s = &all[count++];
    *s = (struct seen){.fd = fd, .handle = handle, .memory = {.gpu = at.offset, .size = size, .no_execute = no_execute}};
    struct drm_panfrost_mmap_bo map = {.handle = handle};
    if (!heap && !__real_drmIoctl(fd, DRM_IOCTL_PANFROST_MMAP_BO, &map)) {
        void *p = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, (off_t)map.offset);
        if (p != MAP_FAILED) s->map = p, s->memory.cpu = p;
    }
    return s;
}

static void check(int fd, const struct drm_panfrost_submit *a) {
    if (!gpu.threads) {
        const uint64_t cores = param(fd, DRM_PANFROST_PARAM_SHADER_PRESENT), threads = param(fd, DRM_PANFROST_PARAM_MAX_THREADS),
                       group = param(fd, DRM_PANFROST_PARAM_THREAD_MAX_WORKGROUP_SZ);
        gpu = (struct job_gpu){.threads = threads ? (uint32_t)threads : 512, .group_threads = group ? (uint32_t)group : 512,
                               .cores = cores ? 64u - (uint32_t)__builtin_clzll(cores) : 1};
        if (level > 1) atexit(at_end);
    }
    const uint32_t *handles = (const uint32_t *)(uintptr_t)a->bo_handles;
    char why[512] = "";
    struct job_counts counts = {0};
    bool ok = true;
    for (uint32_t i = 0; i < a->bo_handle_count && ok; i++)
        if (!lookup(fd, handles[i]) && !learn(fd, handles[i], 0, false, false)) ok = false, snprintf(why, sizeof(why), "buffer %u does not exist", handles[i]);
    struct job_memory *memory = calloc(count + 1, sizeof(*memory));
    if (!memory) abort();
    size_t n = 0;
    for (size_t i = 0; i < count; i++) {
        if (all[i].fd != fd) continue;
        memory[n] = all[i].memory, memory[n].unlisted = true;
        for (uint32_t k = 0; k < a->bo_handle_count && memory[n].unlisted; k++) memory[n].unlisted = handles[k] != all[i].handle;
        n++;
    }
    if (ok) ok = job_check(&gpu, memory, n, a->jc, a->requirements & PANFROST_JD_REQ_FS, &counts, why, sizeof(why));
    free(memory);
    if (!ok) {
        fflush(stdout), fprintf(stderr, "JOB REFUSED: %s\n", why), fflush(stderr);
        _exit(70);
    }
    chains++, total.jobs += counts.jobs, total.compute += counts.compute, total.draws += counts.draws, total.fragment += counts.fragment, total.unlisted += counts.unlisted;
}

int __wrap_drmIoctl(int fd, unsigned long request, void *arg) {
    pthread_mutex_lock(&lock);
    if (level < 0) level = getenv("JOB_CHECK") ? atoi(getenv("JOB_CHECK")) : 1;
    if (level && request == DRM_IOCTL_PANFROST_SUBMIT) check(fd, arg);
    if (level && request == DRM_IOCTL_GEM_CLOSE) forget(fd, ((struct drm_gem_close *)arg)->handle);
    pthread_mutex_unlock(&lock);
    const int result = __real_drmIoctl(fd, request, arg), error = errno;
    if (level && !result && request == DRM_IOCTL_PANFROST_CREATE_BO) {
        const struct drm_panfrost_create_bo *b = arg;
        pthread_mutex_lock(&lock);
        forget(fd, b->handle), learn(fd, b->handle, b->size, b->flags & PANFROST_BO_HEAP, b->flags & PANFROST_BO_NOEXEC);
        pthread_mutex_unlock(&lock);
    }
    errno = error;
    return result;
}
