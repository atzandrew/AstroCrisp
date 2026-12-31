/* SPDX-License-Identifier: MIT */
/* What the Metal plug-in calls and Malum's Mali code does not have:
 * - The V3D driver's calls for buffers. Here they become the Mali driver's.
 * - The Pi's own compositor (mfws). It is off here, and everything is drawn by Apple's shaders. A flush still has to end the queued passes.
 * - Settings and shortcuts of the V3D's render queue. Without them passes are neither merged nor split. */
#include <stdbool.h>
#include <string.h>
#include <sys/mman.h>
#include "malum_drm_internal.h"
#include "mali_gallium_present.h"
#include "mfcs.h"
#include "mfws.h"
#include "../v3d_jobs.h"
#include "not_merged.h"
#include "../../boot/picture.h"

#define DESKTOP_BYTES (DESKTOP_W * DESKTOP_H * 4u)

/* WebKit's quiet numbers (malum_request): refused, so the plug-in uses the plain ones */
kern_return_t astro_call_scalar(io_connect_t conn, uint32_t method, const uint64_t *in, uint32_t in_count, uint64_t *out, uint32_t *out_count) {
    switch (method) {
    case MALUM_CREATE_BUFFER:
    case MALUM_IMPORT_SURFACE: {
        const uint64_t wanted[2] = {in[0], MALUM_MALI_BO_UNMAPPED};
        const kern_return_t error = malum_drm_call_scalar(conn, method == MALUM_CREATE_BUFFER ? MALUM_MALI_BO_ALLOC : MALUM_MALI_BO_IMPORT_IOSURFACE, wanted, 2, out, out_count);
        if (!error) out[1] = out[0]; /* the plug-in takes 0 for "no GPU address"; Mesa picks the real one */
        return error;
    }
    case MALUM_RELEASE_BUFFER:
        return malum_drm_call_scalar(conn, MALUM_MALI_BO_FREE, in, 1, NULL, NULL);
    case MALUM_SYNC_BUFFER:
        return malum_drm_bo_sync((uint32_t)in[0], 0, 0, MALUM_MALI_SYNC_CLEAN_FOR_GPU) ? kIOReturnIOError : KERN_SUCCESS;
    case MALUM_FRAMEBUFFER_INFO: { /* generation, width, height, bytes a line and in all, HDR */
        const uint64_t info[6] = {1, DESKTOP_W, DESKTOP_H, DESKTOP_W * 4u, DESKTOP_BYTES, 0};
        if (in[0] || !out || !out_count || *out_count < 6) return kIOReturnUnsupported;
        memcpy(out, info, sizeof(info));
        *out_count = 6;
        return KERN_SUCCESS;
    }
    case MALUM_QUERY_QUEUE:
        if (!out || !out_count || *out_count < MALUM_QUEUE_WORDS) return kIOReturnBadArgument;
        memset(out, 0, MALUM_QUEUE_WORDS * sizeof(*out));
        *out_count = MALUM_QUEUE_WORDS;
        return KERN_SUCCESS;
    }
    return method < 0x100 ? kIOReturnUnsupported : malum_drm_call_scalar(conn, method, in, in_count, out, out_count);
}

kern_return_t astro_call_struct(io_connect_t conn, uint32_t method, const void *in, size_t in_size, void *out, size_t *out_size) {
    if (method != MALUM_GPU_INFO) return method < 0x100 ? kIOReturnUnsupported : malum_drm_call_struct(conn, method, in, in_size, out, out_size);
    if (*out_size != sizeof(MalumGpuInfo)) return kIOReturnBadArgument;
    memset(out, 0, *out_size);
    ((MalumGpuInfo *)out)->board_rev = 0x3588; /* pull request 107's mark for "a Mali, ask with MALUM_MALI_GET_INFO" */
    return KERN_SUCCESS;
}

/* The plug-in shows the desktop only if it has the display's memory. present.c draws there with the GPU, so all it needs is an address: these
 * pages are never used. */
kern_return_t astro_map_memory(io_connect_t conn, uint32_t type, mach_port_t task, mach_vm_address_t *at, mach_vm_size_t *size, uint32_t options) {
    if (type != MALUM_MALI_MAP_PLANE0) return IOConnectMapMemory64(conn, type, task, at, size, options);
    void *const pages = mmap(NULL, DESKTOP_BYTES, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (pages == MAP_FAILED) return kIOReturnNoMemory;
    *at = (uintptr_t)pages;
    *size = DESKTOP_BYTES;
    return KERN_SUCCESS;
}

static void (*g_before_flush)(void);
static void flush(void) { if (g_before_flush) g_before_flush(); }
void mfws_set_pre_flush(void (*fn)(void)) { g_before_flush = fn; }
void mfws_flush(void) { flush(); }
void mfws_flush_for(const struct mfws_use *uses, unsigned n) { (void)uses, (void)n; flush(); }
void mfws_flush_before_pass(void) {}
void mfws_flush_air(const struct mfws_use *dst, const struct mfws_use *reads, unsigned n, int how) { (void)dst, (void)reads, (void)n, (void)how; }
int mfws_enabled(void) { return 0; }
int mfws_draw(uint32_t conn, const struct mfws_draw *d) { (void)conn, (void)d; flush(); return 0; }
int mfws_clear(uint32_t conn, const struct mfws_surface *dst, const float rgba[4]) { (void)conn, (void)dst, (void)rgba; flush(); return 0; }
int mfws_submit_async(void) { return 0; }
uint64_t mfws_submit_nowait(void) { return 0; }
int mfws_wait_job(uint64_t job) { (void)job; return 1; }
void mfws_submit_pending(void) {}
void mfws_submit_for(const struct mfws_use *uses, unsigned n) { (void)uses, (void)n; }
void mfws_wait_queued(const struct mf_submit_cl *next) { (void)next; }
uint64_t mfws_fold(const struct mf_job *src, const struct mfws_use *reads, unsigned n) { (void)src, (void)reads, (void)n; return 0; }
int mfws_fold_finish(uint64_t id) { (void)id; return 0; }
void mfws_onepass_pair(const struct mfws_surface *src, const struct mfws_surface *bgra) { (void)src, (void)bgra; }
void mfws_onepass_forget(uint32_t handle) { (void)handle; }
int mfws_onepass(const struct mfws_surface *src, uint32_t handle, int (*rects)[4], int n) { (void)src, (void)handle, (void)rects, (void)n; return 0; }
void mfws_count_conversion(uint64_t px, uint64_t full) { (void)px, (void)full; }
const char *mfws_stats(void) { return "off"; }
void mfws_log(const char *format, ...) { (void)format; }

bool mf_iokit_seq_cache, mf_iokit_wait_room;
void mf_waitstat_frame(const char *path) { (void)path; }
void mfcs_perf_scanout(uint64_t acquire_ns, int slot, int fresh, int full, int fused, int same_source, int other_slot, int lost, int remapped) {
    (void)acquire_ns, (void)slot, (void)fresh, (void)full, (void)fused, (void)same_source, (void)other_slot, (void)lost, (void)remapped;
}
void mfcs_set_cleaning(int ranges, int reads) { (void)ranges, (void)reads; }
void mfcs_surface_written(uint32_t surface) { (void)surface; } /* no copies are kept */
void mfcs_pipeline_set_exact_sampling(struct mfcs_pipeline *p, uint32_t textures) { (void)p, (void)textures; } /* the V3D filters 8 bit colours less exactly */
void mfrp_debug_counts(uint64_t *translations, uint64_t *compiles, uint32_t *queued, uint32_t *threads) {
    if (translations) *translations = 0;
    if (compiles) *compiles = 0;
    if (queued) *queued = 0;
    if (threads) *threads = 0;
}
void mfrp_flush_kept(struct mfrp_ticket *ticket) { (void)ticket; } /* none are kept */
struct mfrp_pass *mfrp_pass_resume(const struct mfrp_pass_desc *desc, const struct mfrp_ticket *ticket) { (void)desc, (void)ticket; return NULL; }
void mfrp_pass_set_prepare_split(struct mfrp_pass *pass, void (*prepare)(void *), void *ctx) { (void)pass, (void)prepare, (void)ctx; }
uint32_t mfrp_self_read_mask(const struct mfrp_pass *pass, const struct mfrp_draw_state *st) { (void)pass, (void)st; return 0; }
void mfrp_set_bin_window(int on) { (void)on; }
void mfrp_set_compile_note(void (*note)(const char *line)) { (void)note; }
void mfrp_set_fold(const struct mfrp_fold_ops *ops) { (void)ops; }
void mfrp_set_foreign_wait(void (*fn)(const struct mf_submit_cl *next)) { (void)fn; }
void mfrp_set_merge(int flags) { (void)flags; }
void mfrp_ws_bound_draws(struct mfrp_pass *pass, mfrp_ws_lookup lookup, void *ctx) { (void)pass, (void)lookup, (void)ctx; }
