/* SPDX-License-Identifier: MIT */
#include "mali_compile.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir_builder.h"
#include "panfrost/model/pan_model.h"

#define ARCH 9
#define G57_GPU_ID 0x90930000u /* as Linux reads it on MT8192 */

static unsigned slots(const struct glsl_type *type, bool bindless) {
    (void)bindless;
    return glsl_count_attribute_slots(type, false);
}

nir_shader *mali_to_nir(const void *air, size_t size, const char *name, const struct mf_air_constants *constants, struct mf_air_varyings *varyings,
                        const struct mali_air_cs_config *shape, struct mali_function *out, char *err, size_t err_size) {
    memset(out, 0, sizeof(*out));
    util_dynarray_init(&out->code, NULL);
    struct mf_air_varyings *own = varyings ? NULL : calloc(1, sizeof(*own));
    if (!varyings && !(varyings = own)) return NULL;
    if (!varyings->null_address) varyings->null_address = MALI_NULL_ADDRESS;
    nir_shader *nir = mf_air_to_nir(NULL, air, size, name, constants, varyings, &out->air, err, err_size);
    free(own);
    if (!nir) return NULL;

    struct mali_air_cs_config cs = shape ? *shape : (struct mali_air_cs_config){.local_size = {8, 8, 1}};
    if (!cs.imageblock[0]) cs.imageblock[0] = cs.imageblock[1] = 32;
    cs.imageblock_base = out->air.imageblock_shared_base;
    cs.imageblock_pixel_bytes = out->air.imageblock_pixel_bytes;
    for (int i = 0; i < 31; i++)
        if (out->air.tg_buffer_mask >> i & 1 && !cs.tg_len[i]) cs.tg_len[i] = out->air.tg_buffer_size[i] ? out->air.tg_buffer_size[i] : 256;
    struct mali_air_binding_map map; /* the old driver's; here only the parameter block is left in it */
    const bool compute = nir->info.stage == MESA_SHADER_COMPUTE;
    bool ok = true;
    if (compute) { /* first, as it makes writes to textures. Only once: it takes shared memory for itself */
        mali_meet_at_barriers(nir);
        ok = mali_lower_imageblock(nir, &cs, err, err_size);
        cs.imageblock_pixel_bytes = 0;
    }
    if (ok && mali_bindings_lower(nir, &out->bindings, err, err_size) &&
        mali_air_prepare_nir(nir, compute ? &cs : NULL, &map, err, err_size))
        return nir;
    ralloc_free(nir);
    return NULL;
}

static bool unwritten(nir_builder *b, nir_intrinsic_instr *in, void *layout) {
    if ((in->intrinsic != nir_intrinsic_load_input && in->intrinsic != nir_intrinsic_load_interpolated_input) ||
        pan_varying_layout_find_slot(layout, nir_intrinsic_io_semantics(in).location)) return false;
    b->cursor = nir_before_instr(&in->instr);
    nir_def_replace(&in->def, nir_imm_zero(b, in->def.num_components, in->def.bit_size));
    return true;
}

bool mali_finish(nir_shader *nir, const struct mali_function *vertex, struct mali_function *out, char *err, size_t err_size) {
    const struct pan_model *model = pan_get_model(G57_GPU_ID, 0, 4, 0);
    const bool compute = nir->info.stage == MESA_SHADER_COMPUTE;
    bool ok = false;
    if (!model) { snprintf(err, err_size, "Mesa does not know the G57"); goto out; }
    memcpy(out->group, nir->info.workgroup_size, sizeof(out->group));
    struct pan_compile_inputs inputs = {.arch = ARCH, .model = model};
    pan_preprocess_nir(nir, ARCH);
    if (!compute && !nir->info.io_lowered) {
        NIR_PASS(_, nir, nir_lower_indirect_derefs_to_if_else_trees, nir_var_shader_in | nir_var_shader_out, UINT32_MAX);
        NIR_PASS(_, nir, nir_lower_io, nir_var_shader_in | nir_var_shader_out, slots, nir_lower_io_use_interpolated_input_intrinsics);
        NIR_PASS(_, nir, nir_opt_constant_folding);
    }
    if (nir->info.stage == MESA_SHADER_VERTEX) {
        pan_varying_collect_formats(&out->varyings, nir, ARCH);
        pan_build_varying_layout_compact(&out->varyings, nir, ARCH);
        inputs.varying_layout = &out->varyings;
    }
    if (nir->info.stage == MESA_SHADER_FRAGMENT && vertex) {
        inputs.varying_layout = &vertex->varyings;
        NIR_PASS(_, nir, nir_shader_intrinsics_pass, unwritten, nir_metadata_control_flow, (void *)&vertex->varyings);
    }
    mali_bindings_lower_late(nir);
    pan_postprocess_nir(nir, &inputs, &out->info);
    if (nir->info.stage == MESA_SHADER_VERTEX) NIR_PASS(_, nir, nir_inline_sysval, nir_intrinsic_load_noperspective_varyings_pan, 0);
    if (!(ok = mali_bindings_finish(nir, &out->bindings, err, err_size))) goto out;
    inputs.fau.reserved = out->bindings.registers;
    inputs.fau.promote_immediates = true;
    if (getenv("PRINT_NIR")) nir_print_shader(nir, stderr);
    pan_shader_compile(nir, &inputs, &out->code, &out->info);
    if (vertex && out->info.varyings.noperspective) /* the vertex function has to know, and it was first. Comes with real linking (step 2) */
        ok = false, snprintf(err, err_size, "an input without perspective is not done yet");
out:
    ralloc_free(nir);
    return ok;
}

bool mali_compile(const void *air, size_t size, const char *name, const struct mf_air_constants *constants, struct mf_air_varyings *varyings,
                  const struct mali_air_cs_config *shape, const struct mali_function *vertex, struct mali_function *out, char *err, size_t err_size) {
    nir_shader *nir = mali_to_nir(air, size, name, constants, varyings, shape, out, err, err_size);
    return nir && mali_finish(nir, vertex, out, err, err_size);
}
