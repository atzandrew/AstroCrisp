/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Mesa's calls to Linux's panfrost, in macOS. Malum has the same for panthor, the driver of newer Mali GPUs: buffers, address
 * spaces, a queue with its thread, syncobjs. This file translates panfrost's calls to those, and so uses all of it unchanged.
 *
 * What panfrost does and panthor leaves to Mesa is done here: an address for every buffer, and knowing which jobs use a
 * buffer. For that each job gets the next point of one timeline, and a buffer remembers the last point that concerns it. */
#define drmIoctl panthor_ioctl
#define drmGetVersion panthor_version
#define drmCloseBufferHandle panthor_close
#define malum_drm_clear_loss panthor_clear_loss
#include "malum_drm_mali.c"
#undef drmIoctl
#undef drmGetVersion
#undef drmCloseBufferHandle
#undef malum_drm_clear_loss

#include "drm-uapi/panfrost_drm.h"
#include "malum_drm_chain.h"
#include "util/vma.h"

int drmIoctl(int fd, unsigned long request, void *arg);
drmVersionPtr drmGetVersion(int fd);
int drmCloseBufferHandle(int fd, uint32_t handle);
int malum_drm_clear_loss(void);

/* Several streams in one submission is something that only firmware can do */
bool malum_drm_chain_open(struct malum_drm_chain *chain, io_connect_t conn, unsigned slot) {
    (void)chain, (void)conn, (void)slot;
    return false;
}
void malum_drm_chain_close(struct malum_drm_chain *chain, io_connect_t conn) { (void)chain, (void)conn; }
struct malum_drm_stream malum_drm_chain_write(struct malum_drm_chain *chain, const struct malum_drm_stream *streams, unsigned count) {
    (void)chain, (void)count;
    return streams[0];
}
unsigned malum_drm_chain_finished(const struct malum_drm_chain *chain, unsigned count) {
    (void)chain, (void)count;
    return 0u;
}

/* As in Linux: 4 GB without the first 32 MB. A shader may not cross a multiple of 16 MB, nor lie at the end. */
#define VA_START (32ull << 20)
#define VA_END ((4ull << 30) - (16ull << 20))
#define SHADER_SHIFT 24

/* The tiler's memory is no buffer of Malum's, but a heap that the kernel makes larger when a job needs it. A program has one. Its
 * handle comes after those of the buffers. */
#define HEAP_HANDLE MAX_HANDLES
#define HEAP_PIECE (2u << 20) /* as in Linux */

struct buffer {
    uint64_t va, size, point;
    uint32_t group; /* whose job the point is */
};
static pthread_mutex_t g_state = PTHREAD_MUTEX_INITIALIZER;
static struct buffer g_buffers[MAX_HANDLES + 1u];
static struct util_vma_heap g_heap;
static uint32_t g_timeline, g_group, g_tiler_heap; /* 0: not yet */
static uint64_t g_point;

static int prepare_locked(int fd) {
    if (g_timeline) return 0;
    if (drmSyncobjCreate(fd, 0u, &g_timeline)) return -errno;
    util_vma_heap_init(&g_heap, VA_START, VA_END - VA_START);
    return 0;
}

static int make_group(int fd, uint32_t priority, uint32_t *handle) {
    struct drm_panthor_gpu_info gpu = {0};
    struct drm_panthor_dev_query query = {.type = DRM_PANTHOR_DEV_QUERY_GPU_INFO, .size = sizeof(gpu), .pointer = (uintptr_t)&gpu};
    if (panthor_ioctl(fd, DRM_IOCTL_PANTHOR_DEV_QUERY, &query)) return -errno;
    const struct drm_panthor_queue_create queue = {.priority = 1, .ringbuf_size = 65536};
    struct drm_panthor_group_create group = {
        .queues = {.stride = sizeof(queue), .count = 1, .array = (uintptr_t)&queue},
        .max_compute_cores = 1, .max_fragment_cores = 1, .max_tiler_cores = 1, .priority = (uint8_t)priority,
        .compute_core_mask = gpu.shader_present, .fragment_core_mask = gpu.shader_present, .tiler_core_mask = 1, .vm_id = 1,
    };
    if (panthor_ioctl(fd, DRM_IOCTL_PANTHOR_GROUP_CREATE, &group)) return -errno;
    *handle = group.group_handle;
    return 0;
}

static int close_group(int fd, uint32_t handle) {
    struct drm_panthor_group_destroy destroy = {.group_handle = handle};
    return panthor_ioctl(fd, DRM_IOCTL_PANTHOR_GROUP_DESTROY, &destroy) ? -errno : 0;
}

static int wait_point(int fd, uint64_t point, int64_t deadline) {
    /* One wait of Malum's lasts at most six seconds */
    while (point && drmSyncobjTimelineWait(fd, &g_timeline, &point, 1u, deadline, 0u, NULL)) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (errno != ETIME || (int64_t)now.tv_sec * 1000000000LL + now.tv_nsec >= deadline) return errno == ETIME ? -ETIMEDOUT : -errno;
    }
    return 0;
}

static int give_address_locked(int fd, uint32_t handle, uint64_t size, bool shader) {
    int ret = prepare_locked(fd);
    if (ret) return ret;
    struct buffer *b = &g_buffers[handle];
    if (b->va) return 0;
    size = (size + 4095u) & ~4095ull;
    g_heap.nospan_shift = shader ? SHADER_SHIFT : 0u;
    const uint64_t va = util_vma_heap_alloc(&g_heap, size, 4096u);
    if (!va) return -ENOMEM;
    const struct drm_panthor_vm_bind_op op = {
        .flags = DRM_PANTHOR_VM_BIND_OP_TYPE_MAP | (shader ? DRM_PANTHOR_VM_BIND_OP_MAP_READONLY : DRM_PANTHOR_VM_BIND_OP_MAP_NOEXEC),
        .bo_handle = handle, .va = va, .size = size,
    };
    struct drm_panthor_vm_bind bind = {.vm_id = 1, .ops = {.stride = sizeof(op), .count = 1, .array = (uintptr_t)&op}};
    if (panthor_ioctl(fd, DRM_IOCTL_PANTHOR_VM_BIND, &bind)) {
        ret = -errno;
        util_vma_heap_free(&g_heap, va, size);
        return ret;
    }
    *b = (struct buffer){.va = va, .size = size};
    return 0;
}

static int create_heap(int fd, struct drm_panfrost_create_bo *a) {
    struct drm_panthor_tiler_heap_create heap = {.vm_id = 1, .initial_chunk_count = 1, .chunk_size = HEAP_PIECE, .max_chunks = a->size / HEAP_PIECE, .target_in_flight = 1};
    if (a->size % HEAP_PIECE || !(a->flags & PANFROST_BO_NOEXEC)) return -EINVAL;
    pthread_mutex_lock(&g_state);
    int ret = g_tiler_heap ? -EBUSY : 0;
    if (!ret && panthor_ioctl(fd, DRM_IOCTL_PANTHOR_TILER_HEAP_CREATE, &heap)) ret = -errno;
    if (!ret) {
        g_tiler_heap = heap.handle;
        g_buffers[HEAP_HANDLE] = (struct buffer){.va = heap.first_heap_chunk_gpu_va, .size = a->size};
        a->handle = HEAP_HANDLE, a->offset = heap.first_heap_chunk_gpu_va;
    }
    pthread_mutex_unlock(&g_state);
    return ret;
}

static int close_heap(int fd) {
    pthread_mutex_lock(&g_state);
    struct drm_panthor_tiler_heap_destroy heap = {.handle = g_tiler_heap};
    int ret = g_tiler_heap ? wait_point(fd, g_buffers[HEAP_HANDLE].point, INT64_MAX) : -EINVAL;
    if (!ret && panthor_ioctl(fd, DRM_IOCTL_PANTHOR_TILER_HEAP_DESTROY, &heap)) ret = -errno;
    if (!ret) g_tiler_heap = 0u, g_buffers[HEAP_HANDLE] = (struct buffer){0};
    pthread_mutex_unlock(&g_state);
    return ret;
}

int drmCloseBufferHandle(int fd, uint32_t handle) {
    if (!is_drm_fd(fd)) return malum_drm_set_ret(-EBADF);
    if (!handle || handle > HEAP_HANDLE) return malum_drm_set_ret(-EINVAL);
    if (handle == HEAP_HANDLE) return malum_drm_set_ret(close_heap(fd));
    pthread_mutex_lock(&g_state);
    struct buffer *b = &g_buffers[handle];
    int ret = 0;
    if (b->va) {
        /* Linux keeps the memory until its jobs have ended. Here the caller waits. */
        (void)wait_point(fd, b->point, INT64_MAX);
        ret = malum_drm_unmap(b->va, b->size);
        if (!ret) util_vma_heap_free(&g_heap, b->va, b->size), *b = (struct buffer){0};
    }
    if (!ret && panthor_close(fd, handle)) ret = -errno;
    pthread_mutex_unlock(&g_state);
    return malum_drm_set_ret(ret);
}

static int create_buffer(int fd, struct drm_panfrost_create_bo *a) {
    if (!a->size || a->pad || (a->flags & ~(PANFROST_BO_NOEXEC | PANFROST_BO_HEAP | PANFROST_BO_WB_MMAP))) return -EINVAL;
    if (a->flags & PANFROST_BO_HEAP) return create_heap(fd, a);
    struct drm_panthor_bo_create create = {.size = a->size};
    if (a->flags & PANFROST_BO_WB_MMAP) create.flags |= DRM_PANTHOR_BO_WB_MMAP;
    if (panthor_ioctl(fd, DRM_IOCTL_PANTHOR_BO_CREATE, &create)) return -errno;
    pthread_mutex_lock(&g_state);
    const int ret = give_address_locked(fd, create.handle, create.size, !(a->flags & PANFROST_BO_NOEXEC));
    a->offset = g_buffers[create.handle].va;
    pthread_mutex_unlock(&g_state);
    if (ret) {
        (void)panthor_close(fd, create.handle);
        return ret;
    }
    a->handle = create.handle;
    a->size = (uint32_t)create.size;
    return 0;
}

static int submit(int fd, const struct drm_panfrost_submit *a) {
    struct drm_panthor_sync_op syncs[18];
    unsigned n = 0u;
    if (a->pad || !a->jc || a->in_sync_count > 8u || (a->requirements & ~(uint32_t)(PANFROST_JD_REQ_FS | PANFROST_JD_REQ_CYCLE_COUNT))) return -EINVAL;
    const uint32_t *in = (const uint32_t *)(uintptr_t)a->in_syncs, *used = (const uint32_t *)(uintptr_t)a->bo_handles;
    for (uint32_t i = 0; i < a->in_sync_count; i++) syncs[n++] = (struct drm_panthor_sync_op){.flags = DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ, .handle = in[i]};
    pthread_mutex_lock(&g_state);
    int ret = prepare_locked(fd);
    if (!ret && !a->jm_ctx_handle && !g_group) ret = make_group(fd, PANTHOR_GROUP_PRIORITY_MEDIUM, &g_group);
    const uint32_t group = a->jm_ctx_handle ? a->jm_ctx_handle : g_group;
    /* The jobs of one group run in their order. For a buffer that another one's job uses, wait for that. */
    uint64_t other = 0u;
    for (uint32_t i = 0; !ret && i < a->bo_handle_count; i++) {
        if (!used[i] || used[i] > HEAP_HANDLE || !g_buffers[used[i]].va) ret = -EINVAL;
        else if (g_buffers[used[i]].group != group && g_buffers[used[i]].point > other) other = g_buffers[used[i]].point;
    }
    if (other) syncs[n++] = (struct drm_panthor_sync_op){.flags = DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ, .handle = g_timeline, .timeline_value = other};
    syncs[n++] = (struct drm_panthor_sync_op){.flags = DRM_PANTHOR_SYNC_OP_SIGNAL | DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ, .handle = g_timeline, .timeline_value = g_point + 1u};
    if (a->out_sync) syncs[n++] = (struct drm_panthor_sync_op){.flags = DRM_PANTHOR_SYNC_OP_SIGNAL | DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ, .handle = a->out_sync};
    /* Which slot a job is for goes to the kernel in a word that this GPU has no other use for: 0 is for pixels */
    const struct drm_panthor_queue_submit queue = {.stream_size = 8, .stream_addr = a->jc, .latest_flush = !(a->requirements & PANFROST_JD_REQ_FS),
                                                   .syncs = {.stride = sizeof(syncs[0]), .count = n, .array = (uintptr_t)syncs}};
    struct drm_panthor_group_submit all = {.group_handle = group, .queue_submits = {.stride = sizeof(queue), .count = 1, .array = (uintptr_t)&queue}};
    if (!ret && panthor_ioctl(fd, DRM_IOCTL_PANTHOR_GROUP_SUBMIT, &all)) ret = -errno;
    if (!ret) {
        g_point++;
        for (uint32_t i = 0; i < a->bo_handle_count; i++) g_buffers[used[i]].point = g_point, g_buffers[used[i]].group = group;
    }
    pthread_mutex_unlock(&g_state);
    return ret;
}

/* After a lost job Malum's queue takes no more until its group is a new one. Panthor's Mesa makes that with its context; the
 * group of the usual context here is this file's. */
int malum_drm_clear_loss(void) {
    pthread_mutex_lock(&g_state);
    struct drm_panthor_group_get_state state = {.group_handle = g_group};
    if (g_group && !malum_drm_handle_group_get_state(&state) && state.fatal_queues && !malum_drm_handle_group_destroy(g_group)) {
        const int fd = open(STAND_IN, O_RDONLY | O_CLOEXEC);
        g_group = 0u;
        (void)make_group(fd, PANTHOR_GROUP_PRIORITY_MEDIUM, &g_group);
        close(fd);
    }
    pthread_mutex_unlock(&g_state);
    return panthor_clear_loss();
}

static int get_param(struct drm_panfrost_get_param *a) {
    const MalumMaliPanthorInfo *i = &g_info;
    if (a->pad) return -EINVAL;
    switch (a->param) {
    case DRM_PANFROST_PARAM_GPU_PROD_ID: a->value = i->gpu_id >> 16; return 0;
    case DRM_PANFROST_PARAM_GPU_REVISION: a->value = i->gpu_id & 0xffffu; return 0;
    case DRM_PANFROST_PARAM_SHADER_PRESENT: a->value = i->shader_present; return 0;
    case DRM_PANFROST_PARAM_TILER_PRESENT: a->value = i->tiler_present; return 0;
    case DRM_PANFROST_PARAM_L2_PRESENT: a->value = i->l2_present; return 0;
    case DRM_PANFROST_PARAM_AS_PRESENT: a->value = i->as_present; return 0;
    case DRM_PANFROST_PARAM_L2_FEATURES: a->value = i->l2_features; return 0;
    case DRM_PANFROST_PARAM_CORE_FEATURES: a->value = i->core_features; return 0;
    case DRM_PANFROST_PARAM_TILER_FEATURES: a->value = i->tiler_features; return 0;
    case DRM_PANFROST_PARAM_MEM_FEATURES: a->value = i->mem_features; return 0;
    case DRM_PANFROST_PARAM_MMU_FEATURES: a->value = i->mmu_features; return 0;
    case DRM_PANFROST_PARAM_THREAD_FEATURES: a->value = i->thread_features; return 0;
    case DRM_PANFROST_PARAM_MAX_THREADS: a->value = i->max_threads; return 0;
    case DRM_PANFROST_PARAM_THREAD_MAX_WORKGROUP_SZ: a->value = i->thread_max_workgroup_size; return 0;
    case DRM_PANFROST_PARAM_THREAD_MAX_BARRIER_SZ: a->value = i->thread_max_barrier_size; return 0;
    case DRM_PANFROST_PARAM_COHERENCY_FEATURES: a->value = i->coherency_features; return 0;
    case DRM_PANFROST_PARAM_TEXTURE_FEATURES0 ... DRM_PANFROST_PARAM_TEXTURE_FEATURES3:
        a->value = i->texture_features[a->param - DRM_PANFROST_PARAM_TEXTURE_FEATURES0];
        return 0;
    case DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP: __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(a->value)); return 0;
    case DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP_FREQUENCY: __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(a->value)); return 0;
    case DRM_PANFROST_PARAM_SELECTED_COHERENCY: a->value = DRM_PANTHOR_GPU_COHERENCY_NONE; return 0;
    case DRM_PANFROST_PARAM_ALLOWED_JM_CTX_PRIORITIES:
        a->value = 1u << PANFROST_JM_CTX_PRIORITY_LOW | 1u << PANFROST_JM_CTX_PRIORITY_MEDIUM;
        return 0;
    case DRM_PANFROST_PARAM_THREAD_TLS_ALLOC: /* 0: as many as there are threads */
    case DRM_PANFROST_PARAM_AFBC_FEATURES: a->value = 0; return 0;
    default: return -EINVAL;
    }
}

static int sync_buffers(const struct drm_panfrost_sync_bo *a) {
    const struct drm_panfrost_bo_sync_op *ops = (const void *)(uintptr_t)a->ops;
    for (uint32_t i = 0; i < a->op_count; i++) {
        const uint32_t kernel = lookup_kernel_handle(ops[i].handle);
        if (!kernel || ops[i].type > PANFROST_BO_SYNC_CPU_CACHE_FLUSH_AND_INVALIDATE) return -EINVAL;
        if (ops[i].size && malum_drm_bo_sync(kernel, ops[i].offset, ops[i].size, ops[i].type == PANFROST_BO_SYNC_CPU_CACHE_FLUSH ? MALUM_MALI_SYNC_CLEAN_FOR_GPU : MALUM_MALI_SYNC_CLEAN_INV)) return -errno;
    }
    return 0;
}

static int panfrost(int fd, unsigned long request, void *arg) {
    if (!is_drm_fd(fd)) return -EBADF;
    if (!arg) return -EINVAL;
    int ret;
    switch (request) {
    case DRM_IOCTL_PANFROST_GET_PARAM: return get_param(arg);
    case DRM_IOCTL_PANFROST_CREATE_BO: return create_buffer(fd, arg);
    case DRM_IOCTL_PANFROST_SUBMIT: return submit(fd, arg);
    case DRM_IOCTL_PANFROST_SYNC_BO: return sync_buffers(arg);
    case DRM_IOCTL_PANFROST_GET_BO_OFFSET: { /* the first thing that Mesa asks about a buffer of somebody else */
        struct drm_panfrost_get_bo_offset *a = arg;
        const uint64_t size = malum_drm_surface_size(a->handle);
        if (!size) return -EINVAL;
        pthread_mutex_lock(&g_state);
        ret = give_address_locked(fd, a->handle, size, false);
        a->offset = g_buffers[a->handle].va;
        pthread_mutex_unlock(&g_state);
        return ret;
    }
    case DRM_IOCTL_PANFROST_MMAP_BO: {
        struct drm_panfrost_mmap_bo *a = arg;
        struct drm_panthor_bo_mmap_offset map = {.handle = a->handle};
        if (a->flags || panthor_ioctl(fd, DRM_IOCTL_PANTHOR_BO_MMAP_OFFSET, &map)) return a->flags ? -EINVAL : -errno;
        a->offset = map.offset;
        return 0;
    }
    case DRM_IOCTL_PANFROST_WAIT_BO: {
        const struct drm_panfrost_wait_bo *a = arg;
        if (!a->handle || a->handle > HEAP_HANDLE || a->pad) return -EINVAL;
        pthread_mutex_lock(&g_state);
        const uint64_t point = g_buffers[a->handle].point;
        pthread_mutex_unlock(&g_state);
        return wait_point(fd, point, a->timeout_ns);
    }
    case DRM_IOCTL_PANFROST_MADVISE: ((struct drm_panfrost_madvise *)arg)->retained = 1; return 0; /* nothing is ever taken away */
    case DRM_IOCTL_PANFROST_SET_LABEL_BO: return 0;
    case DRM_IOCTL_PANFROST_QUERY_BO_INFO: {
        struct drm_panfrost_query_bo_info *a = arg;
        struct drm_panthor_bo_query_info info = {.handle = a->handle};
        if (panthor_ioctl(fd, DRM_IOCTL_PANTHOR_BO_QUERY_INFO, &info)) return -errno;
        a->extra_flags = info.extra_flags & DRM_PANTHOR_BO_IS_IMPORTED ? DRM_PANFROST_BO_IS_IMPORTED : 0u;
        a->create_flags = info.create_flags & DRM_PANTHOR_BO_WB_MMAP ? PANFROST_BO_WB_MMAP : 0u;
        return 0;
    }
    case DRM_IOCTL_PANFROST_JM_CTX_CREATE: {
        struct drm_panfrost_jm_ctx_create *a = arg;
        if (a->priority > PANFROST_JM_CTX_PRIORITY_MEDIUM) return -EACCES;
        return make_group(fd, a->priority == PANFROST_JM_CTX_PRIORITY_LOW ? PANTHOR_GROUP_PRIORITY_LOW : PANTHOR_GROUP_PRIORITY_MEDIUM, &a->handle);
    }
    case DRM_IOCTL_PANFROST_JM_CTX_DESTROY: return close_group(fd, ((struct drm_panfrost_jm_ctx_destroy *)arg)->handle);
    default: return -ENOTTY;
    }
}

int drmIoctl(int fd, unsigned long request, void *arg) { return malum_drm_set_ret(panfrost(fd, request, arg)) ? -1 : 0; }

drmVersionPtr drmGetVersion(int fd) {
    drmVersionPtr v = panthor_version(fd);
    if (!v) return NULL;
    char *name = strdup("panfrost");
    if (!name) { drmFreeVersion(v); return NULL; }
    free(v->name);
    v->name = name, v->name_len = 8, v->version_minor = 6;
    return v;
}
