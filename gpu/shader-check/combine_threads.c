/* SPDX-License-Identifier: MIT */
/* Kernels with more threads in a group than the G57 has room for: 512, or 256 if they need many registers. Core Animation's
 * glass (backdrop_capture_compute_tile_*) has 32x32 = 1024. Malum has a pass for the same on the Pi's GPU: 256 threads do the work
 * of up to 1024, one part between two barriers after the other. This gives that pass, unchanged, what it uses of its surroundings. */
#include "mali_air_nir.h"

#include <stdlib.h>
#include <string.h>

#include "air2nir.h"
#include "imageblock_flush.h"
#include "mfcs.h"
#include "compiler/nir/nir_control_flow.h"
#include "util/hash_table.h"

#define V3D_MAX_WG MALI_COMBINED_THREADS
#define MFCS_MAX_COARSEN_WG 1024u
#define PARAM_GRID MF_AIR_GRID_PARAM_OFF
#define logf_(...) ((void)0)

struct variant_key { /* for functions of coarsen.inc that nobody calls here */
    uint16_t local[3];
    bool bounded;
};

static nir_def *param(nir_builder *b, unsigned at, unsigned count) {
    return nir_load_ubo(b, count, 32, nir_imm_int(b, MF_AIR_IB_PARAM_UBO), nir_imm_int(b, (int)at), .align_mul = 16, .align_offset = at % 16,
                        .range_base = 0, .range = ~0u);
}
static bool is_group_size_load(const nir_intrinsic_instr *in) { return in->intrinsic == nir_intrinsic_load_workgroup_size; }
#define is_wg_barrier coarsen_is_wg_barrier /* both files have one */
#ifdef NATIVE /* the size comes with the dispatch: threads behind it don't run */
struct nir_def *mali_bindings_threads(struct nir_builder *b);
#define COARSEN_RUNS(b, i) nir_ult(b, i, mali_bindings_threads(b))
#endif
#include "mfcs/coarsen.inc"

/* The size that the kernel is told stays its own */
static bool own_size(nir_builder *b, nir_intrinsic_instr *in, void *data) {
    const uint32_t *local = data;
    if (in->intrinsic != nir_intrinsic_load_workgroup_size) return false;
    b->cursor = nir_before_instr(&in->instr);
    nir_def *size = nir_imm_ivec3(b, (int)local[0], (int)local[1], (int)local[2]);
    nir_def_replace(&in->def, in->def.bit_size == 32 ? size : nir_u2uN(b, size, in->def.bit_size));
    return true;
}

bool mali_combine_threads(nir_shader *nir, const uint32_t local[3], bool bounded) {
    bool jump_at_barrier = false;
    (void)cf_list_has_wg_barrier(&nir_shader_get_entrypoint(nir)->body, NULL, false, &jump_at_barrier);
    if (jump_at_barrier) return false; /* as on the Pi */
    NIR_PASS(_, nir, nir_shader_intrinsics_pass, own_size, nir_metadata_control_flow, (void *)local);
    if (!coarsen_workgroup(nir, local, bounded)) return false;
    nir->info.workgroup_size[0] = MALI_COMBINED_THREADS;
    nir->info.workgroup_size[1] = nir->info.workgroup_size[2] = 1;
    return true;
}

#ifdef NATIVE
/* For groups of any size above MALI_COMBINED_THREADS and up to 'most'. The kernel asks only for its index (mali_bindings_lower_dispatch) */
bool mali_combine_up_to(nir_shader *nir, unsigned most) {
    bool jump_at_barrier = false;
    (void)cf_list_has_wg_barrier(&nir_shader_get_entrypoint(nir)->body, NULL, false, &jump_at_barrier);
    return !jump_at_barrier && coarsen_workgroup(nir, (const uint32_t[3]){ALIGN_POT(most, MALI_COMBINED_THREADS), 1, 1}, false);
}
#endif
