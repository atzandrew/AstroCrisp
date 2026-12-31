/* SPDX-License-Identifier: MIT */
/* Barriers that not every thread of the group comes to.
 *
 * In Metal a thread that has ended no longer counts at a barrier: Apple's kernels let the threads outside the picture return first,
 * and those that are left go on to the barrier. Translated, such a return is an `if` around the rest of the kernel, and the
 * barrier in it is one that some threads go around. NIR, llvmpipe and the G57 want all threads of the group at each barrier.
 *
 *     if (c) { A; barrier; B } else { C }   becomes   if (c) { A } else { C }   barrier;   if (c) { B }
 *
 * so that all come to it, and nobody does more than before. Only for a condition that can differ within the group: the code of
 * all other kernels stays as it is. A loop with a barrier that some threads don't enter, or leave earlier, is not changed. */
#include "mali_air_nir.h"

#include "imageblock_flush.h"

static bool barrier_at_top(struct exec_list *list, nir_instr **found) {
    foreach_list_typed(nir_cf_node, node, node, list) {
        if (node->type != nir_cf_node_block) continue;
        nir_foreach_instr(instr, nir_cf_node_as_block(node))
            if (is_wg_barrier(instr)) { *found = instr; return true; }
    }
    return false;
}

/* The innermost such `if`. some: only a part of the group may be here */
static nir_if *find(struct exec_list *list, bool some) {
    foreach_list_typed(nir_cf_node, node, node, list) {
        nir_if *inner = NULL;
        if (node->type == nir_cf_node_loop) inner = find(&nir_cf_node_as_loop(node)->body, some);
        if (node->type == nir_cf_node_if) {
            nir_if *nif = nir_cf_node_as_if(node);
            const bool part = some || nif->condition.ssa->divergent;
            inner = find(&nif->then_list, part);
            if (!inner) inner = find(&nif->else_list, part);
            nir_instr *b;
            if (!inner && part && barrier_at_top(&nif->then_list, &b) != barrier_at_top(&nif->else_list, &b) &&
                !nir_block_ends_in_jump(nir_if_last_then_block(nif)) && !nir_block_ends_in_jump(nir_if_last_else_block(nif)))
                inner = nif;
        }
        if (inner) return inner;
    }
    return NULL;
}

static void split(nir_if *nif) {
    nir_instr *barrier;
    const bool in_then = barrier_at_top(&nif->then_list, &barrier);
    if (!in_then) barrier_at_top(&nif->else_list, &barrier);
    nir_lower_phis_to_regs_block(nir_cf_node_as_block(nir_cf_node_next(&nif->cf_node)), false);

    nir_cf_list rest;
    nir_cf_extract(&rest, nir_after_instr(barrier), nir_after_cf_list(in_then ? &nif->then_list : &nif->else_list));
    nir_instr_remove(barrier);
    nir_builder b = nir_builder_at(nir_after_cf_node(&nif->cf_node));
    nir_builder_instr_insert(&b, barrier);
    nir_if *again = nir_push_if(&b, nif->condition.ssa);
    if (!in_then) nir_push_else(&b, again);
    nir_cf_reinsert(&rest, nir_before_cf_list(in_then ? &again->then_list : &again->else_list));
    nir_pop_if(&b, again);
}

bool mali_meet_at_barriers(nir_shader *nir) {
    nir_function_impl *impl = nir_shader_get_entrypoint(nir);
    if (!cf_list_has_wg_barrier(&impl->body, NULL, false, NULL)) return false;
    nir_metadata_require(impl, nir_metadata_block_index | nir_metadata_dominance);
    nir_divergence_analysis_impl(impl, nir->options->divergence_analysis_options | nir_divergence_across_subgroups);
    nir_if *nif = find(&impl->body, false);
    if (!nif) return false;
    for (; nif; nif = find(&impl->body, false)) split(nif);
    nir_progress(true, impl, nir_metadata_none);
    nir_lower_reg_intrinsics_to_ssa_impl(impl);
    nir_repair_ssa_impl(impl);
    nir_validate_shader(nir, "after mali_meet_at_barriers");
    return true;
}
