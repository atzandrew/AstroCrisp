/* SPDX-License-Identifier: MIT */
/* What a pipeline is for the encoders. Made by pipelines/, never changes afterwards. */
#pragma once
#include "g57m.h"
#include "mali_jobs.h"
#include "mali_service.h"

/* What a function does with what is bound, as bits. What can't be told counts as both */
struct g57m_slots {
    uint32_t buffer_read, buffer_written; /* of 31 */
    uint64_t texture_read[2], texture_written[2];
    uint32_t samplers, threadgroup;       /* of 16, of 31 */
    bool argument_buffers;                /* it follows addresses that it finds in memory */
};
struct g57m_compute_pipeline {
    struct g57m_object object;
    struct g57m_device *device;
    struct mali_binary *binary;
    struct mali_program program;
    struct mali_program combined;         /* for groups of more than plain_threads threads. No descriptor: there is none */
    struct g57m_piece code, descriptors;
    struct g57m_slots slots;
    uint32_t inline_samplers;             /* handles for these stand in 'sampler', from MALI_WORD_SAMPLER + 16 on */
    uint32_t sampler[16];
    uint32_t max_threads, plain_threads, required[3]; /* of a group. 'required' 0: any */
    uint32_t stack, threadgroup_bytes;    /* a thread's stack; the function's own threadgroup variables, a multiple of 16 */
    struct mali_attribute attribute[16];  /* of a kernel with a stage input descriptor, as for drawing */
    struct mali_layout layout[31];
};
struct g57m_render_pipeline {
    struct g57m_object object;
    struct g57m_device *device;
    struct mali_binary *binary;
    struct mali_pipeline pipeline;
    struct g57m_piece code, descriptors;
    struct g57m_slots slots[2];           /* vertex, fragment */
    uint32_t inline_samplers[2], sampler[2][16];
    uint32_t stack;                       /* the larger of both */
    uint32_t vertex_buffers;              /* those with attributes */
    uint32_t color[8], depth, stencil;    /* MTLPixelFormat of the targets */
    uint32_t samples;
    bool rasterizes, writes_depth, writes_stencil;
};
/* The depth and stencil state. The address of 'depth' stays the same as long as somebody has a reference */
struct g57m_depth_state { struct g57m_object object; struct mali_depth depth; };

/* A kernel of the driver's own (fills, copies, helpers), made on first use and kept by the device. 'make' returns NIR that reads its words as bound ones. NULL: no memory */
struct nir_shader;
struct g57m_builtin { const char *name; struct nir_shader *(*make)(const void *parameter); uint32_t parameter_bytes; };
const struct g57m_compute_pipeline *g57m_builtin(struct g57m_device *d, const struct g57m_builtin *b, const void *parameter);
