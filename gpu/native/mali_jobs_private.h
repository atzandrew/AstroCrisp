/* SPDX-License-Identifier: MIT */
/* What mali_jobs.c and mali_draw.c share */
#pragma once
#define PAN_ARCH 9
#include "mali_jobs.h"

#include "genxml/gen_macros.h"
#include "pan_desc.h"
#include "pan_image.h"

struct mali_image {
    struct pan_image image;
    struct pan_image_plane plane;
};
bool mali_image_make(const struct mali_texture *t, uint64_t pixels, struct mali_image *i);
/* A view of one level and layer */
bool mali_image_view(const struct mali_texture *t, uint64_t pixels, unsigned level, unsigned layer, struct mali_image *i, struct pan_image_view *view);
/* The whole environment of a shader. 'groups': of a dispatch, or NULL. False: no memory */
bool mali_environment(struct mali_chain *c, struct MALI_SHADER_ENVIRONMENT *e, const struct mali_function *f, uint64_t descriptor, const struct mali_tables *tables,
                      uint32_t *words, const uint32_t groups[3]);
/* Only the part of it for stacks; for functions without threadgroup memory */
uint64_t mali_storage(struct mali_chain *c, const struct mali_function *f);
/* 'fills_next': as in a dispatch */
unsigned mali_add(struct mali_chain *c, struct mali_ptr job, enum mali_job_type type, const unsigned after[2], bool fills_next);
#define MALI_TAKE(pool, T) mali_take(pool, pan_size(T), pan_alignment(T))
