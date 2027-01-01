/* SPDX-License-Identifier: MIT */
/* The native driver's compiler: one AIR function to G57 code. No Metal, no Gallium. */
#pragma once
#include "air2nir.h"
#include "mali_air_nir.h"
#include "mali_bindings.h"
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
/* 'shape': the settings of a kernel, or NULL. For a pipeline that draws, the vertex function comes first, and both get the same 'varyings', where
 * the first call writes the names of what goes from one to the other. The fragment function gets the finished 'vertex' function: inputs
 * that this one does not write are 0 */
bool mali_compile(const void *air, size_t size, const char *name, const struct mf_air_constants *constants, struct mf_air_varyings *varyings,
                  const struct mali_air_cs_config *shape, const struct mali_function *vertex, struct mali_function *out, char *err, size_t err_size);
/* The first half of it, up to what depends on the GPU (cases_on_cpu.c). NULL: refused */
struct nir_shader *mali_to_nir(const void *air, size_t size, const char *name, const struct mf_air_constants *constants, struct mf_air_varyings *varyings,
                               const struct mali_air_cs_config *shape, struct mali_function *out, char *err, size_t err_size);
/* The second half: from there to code. 'nir' is gone afterwards */
bool mali_finish(struct nir_shader *nir, const struct mali_function *vertex, struct mali_function *out, char *err, size_t err_size);
