/* SPDX-License-Identifier: MIT */
#include "mali_builtin.h"

#include <string.h>

#include "compiler/nir/nir.h"

bool mali_builtin_compile(nir_shader *nir, struct mali_function *out, char *err, size_t err_size) {
    memset(out, 0, sizeof(*out));
    util_dynarray_init(&out->code, NULL);
    const bool fixed = !nir->info.workgroup_size_variable;
    uint16_t size[3];
    memcpy(size, nir->info.workgroup_size, sizeof(size));
    NIR_PASS(_, nir, nir_lower_vars_to_ssa);
    NIR_PASS(_, nir, nir_opt_constant_folding);
    NIR_PASS(_, nir, nir_opt_dce);
    mali_bindings_uses(nir, &out->uses);
    if (!mali_bindings_lower(nir, &out->bindings, err, err_size)) return ralloc_free(nir), false;
    mali_bindings_lower_dispatch(nir, fixed ? size : NULL, false);
    out->threadgroup_bytes = align(nir->info.shared_size, 16);
    NIR_PASS(_, nir, nir_lower_compute_system_values, NULL);
    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
    return mali_finish(nir, out, err, err_size);
}
