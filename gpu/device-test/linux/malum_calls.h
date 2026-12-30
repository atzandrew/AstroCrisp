/* The part of Malum's xf86drm.h that libdrm does not have */
#pragma once
#include <stddef.h>
#include <stdint.h>
int malum_drm_open(void);
int malum_drm_open_conn(uint32_t conn);
uint64_t malum_drm_surface_size(uint32_t handle);
int malum_drm_wrap_kernel_bo(uint32_t kernel_handle, uint64_t size_bytes, int cached);
void malum_drm_forget_kernel_bo(uint32_t kernel_handle);
void malum_drm_drop_unimported_token(int prime_token);
int malum_drm_bo_sync(uint32_t kernel_handle, uint64_t offset, uint64_t length, uint32_t sync_op);
int malum_drm_surface_writing(uint32_t surface, int step);
int malum_drm_surfaces_wait(const uint32_t *surfaces, unsigned count, unsigned timeout_us);
int malum_drm_check_submission(int fence_ok);
int malum_drm_clear_loss(void);
int malum_drm_submission_failed(void);
int malum_drm_idle(void);
int malum_drm_syncobj_lost(uint32_t handle);
int malum_drm_munmap(void *address, size_t length);
