/* SPDX-License-Identifier: MIT */
/* The native driver's compiler: AIR functions to G57 code. No Metal, no Gallium. */
#pragma once
#include "air2nir.h"
#include "mali_air_nir.h"
#include "mali_bindings.h"
#include "pan_blend.h"
#include "panfrost/compiler/pan_compiler.h"
#include "util/u_dynarray.h"

struct mali_function {
    struct mf_air_info air;
    struct pan_shader_info info;
    struct pan_varying_layout varyings; /* of a vertex function: where its outputs are */
    struct mali_bindings bindings;
    struct util_dynarray code; /* empty: the function does nothing */
    uint16_t group[3]; /* threads in a group, as the GPU runs it */
};
struct mali_source {
    const void *air;
    size_t size;
    const char *name;
    const struct mf_air_constants *constants; /* or NULL */
};
/* 'shape': the settings of a kernel, or NULL */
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

/* The first half of it, up to what depends on the GPU (cases_on_cpu.c). NULL: refused */
struct nir_shader *mali_to_nir(const void *air, size_t size, const char *name, const struct mf_air_constants *constants, struct mf_air_varyings *varyings,
                               const struct mali_air_cs_config *shape, struct mali_function *out, char *err, size_t err_size);
/* The second half: from there to code. 'nir' is gone afterwards */
bool mali_finish(struct nir_shader *nir, struct mali_function *out, char *err, size_t err_size);
