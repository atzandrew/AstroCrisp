/* SPDX-License-Identifier: MIT */
/* The native driver's compiler: AIR functions to G57 code. No Metal, no Gallium. */
#pragma once
#include "air2nir.h"
#include "mali_air_nir.h"
#include "mali_bindings.h"
#include "pan_blend.h"
#include "panfrost/compiler/pan_compiler.h"
#include "util/u_dynarray.h"

/* What a function does with what is bound, as bits. What can't be told counts as both */
struct mali_uses {
    uint32_t buffer_read, buffer_written; /* of 31 */
    uint64_t texture_read[2], texture_written[2];
    uint32_t samplers;                    /* the function's own, from MF_AIR_INLINE_SAMPLER_BASE on, included */
    bool argument_buffers;                /* it follows addresses or handles that it finds in memory */
};
struct mali_function {
    struct mf_air_info air;
    struct pan_shader_info info;
    struct pan_varying_layout varyings; /* of a vertex function: where its outputs are */
    struct mali_bindings bindings;
    struct util_dynarray code; /* empty: the function does nothing */
    /* Of a kernel: the threads in a group, if the GPU always runs that many. 0: what the dispatch says, which the code reads from the words */
    uint16_t group[3];
    bool combined; /* those in 'group' do the work of up to 1,024 */
    uint32_t threadgroup_bytes; /* the function's own variables. The arguments come behind them */
    struct mali_uses uses;
};
struct mali_source {
    const void *air;
    size_t size;
    const char *name;
    const struct mf_air_constants *constants; /* or NULL */
    const struct mali_source *linked; /* the visible functions that it calls */
    unsigned linked_count;
};
/* The most threads that the GPU has in a group, if none needs more than 32 registers; else half of it. And what combined ones can do */
enum { MALI_MOST_THREADS = 512, MALI_MOST_COMBINED = 1024 };
/* A kernel of a program's. Its size comes with each dispatch. 'max_threads' and 'required': of a group, as the pipeline says it, or 0. Needs it more than
 * the GPU has, then there is a second function: groups of more than *plain threads run that one */
bool mali_compile_kernel(const struct mali_source *source, const struct mf_air_stage_input *stage_input, unsigned max_threads, const uint16_t required[3],
                         struct mali_function out[2], unsigned *functions, uint16_t *most, uint16_t *plain, char *err, size_t err_size);
/* The driver's own, and tests: 'shape' gives the group's size, which is then part of the code. NULL: any size */
bool mali_compile(const struct mali_source *source, const struct mali_air_cs_config *shape, struct mali_function *out, char *err, size_t err_size);

/* What of a pipeline that draws can end up in the code */
struct mali_fixed {
    unsigned samples;
    enum pipe_format format[8]; /* of the targets; 0: none with this number */
    struct pan_blend_equation blend[8]; /* 'is_float' is filled in here */
    bool alpha_to_coverage, alpha_to_one;
};
/* Both functions of a pipeline, made for each other: what nobody reads is not written, and what nobody writes is 0. 'fragment' may be NULL. Then
 * 'f' has no code, except where clipping needs some. 'vertex_buffers': the numbers of the buffers that attributes come from */
bool mali_compile_pair(const struct mali_source *vertex, const struct mali_source *fragment, const struct mali_fixed *fixed, uint32_t vertex_buffers,
                       struct mali_function *v, struct mali_function *f, char *err, size_t err_size);
/* The blending of a target as simple as it gets, and whether the hardware lacks it. Then it is in the fragment function */
struct pan_blend_equation mali_blend_equation(const struct mali_fixed *fixed, unsigned target);
bool mali_blends_in_code(enum pipe_format format, struct pan_blend_equation equation);
/* Whether the fragment function turns alpha into coverage. If not, and it is wanted, the hardware has to */
bool mali_covers_in_code(const struct mali_fixed *fixed);

/* The first half of it, up to what depends on the GPU (cases_on_cpu.c). 'most': above 0, the combined form for groups of up to that many threads.
 * NULL: refused */
struct nir_shader *mali_to_nir(const struct mali_source *source, struct mf_air_varyings *varyings, const struct mali_air_cs_config *shape, unsigned most,
                               struct mali_function *out, char *err, size_t err_size);
/* The second half: from there to code. 'nir' is gone afterwards */
bool mali_finish(struct nir_shader *nir, struct mali_function *out, char *err, size_t err_size);

/* mali_bindings.c: between mali_bindings_lower and mali_air_prepare_nir, the size of a group and what follows from it. 'fixed': known already, or NULL */
void mali_bindings_lower_dispatch(struct nir_shader *nir, const uint16_t *fixed, bool combined);
struct nir_builder;
struct nir_def *mali_bindings_threads(struct nir_builder *b); /* in the group of this job */
void mali_bindings_uses(struct nir_shader *nir, struct mali_uses *uses); /* before mali_bindings_lower */
/* ../shader-check/meet_at_barriers.c: all threads of a group come to each barrier, also in loops. False: it can't be done */
bool mali_meet_at_all_barriers(struct nir_shader *nir);
/* ../shader-check/combine_threads.c: MALI_COMBINED_THREADS threads do the work of up to 'most' */
bool mali_combine_up_to(struct nir_shader *nir, unsigned most);
