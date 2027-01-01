/* SPDX-License-Identifier: MIT */
/* What the files of pipelines/ have from each other: from a compiled function to what the encoders need, in plain C */
#pragma once
#include <pthread.h>

#include "../g57m_pipeline.h"

/* struct g57m_device.pipelines */
struct g57m_pipelines {
    struct mali_service *service;
    pthread_mutex_t lock;       /* of the driver's own kernels */
    pthread_cond_t made;
    struct g57m_builtin_kept *first;
    void *compiler;             /* the object in front of it (compiler.m), made when first asked for */
    void (*compiler_gone)(void *);
};

/* Both take the binary's reference, also when they fail. NULL: no memory */
struct g57m_compute_pipeline *g57m_compute_pipeline_make(struct g57m_device *d, struct mali_binary *b, const uint32_t required[3]);
/* 'info': functions and 'fixed' are filled in here. The targets' Metal formats, and what depth and stencil are, are up to the caller */
struct g57m_render_pipeline *g57m_render_pipeline_make(struct g57m_device *d, struct mali_binary *b, const struct mali_fixed *fixed, struct mali_pipeline_info *info);
