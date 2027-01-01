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
 * all other kernels stays as it is. Loops are only handled for the native driver, below. */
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

#ifdef NATIVE
/* Loops with a barrier that some threads don't enter, or leave earlier than others of their SIMD group. Threads that are done stay in the loop, without doing
 * anything but meet the others, until all of the group are done:
 *
 *     while (true) { A; if (c) break; barrier; B }   becomes
 *     while (any thread is not done) { if (!done) { A; if (c) done = true; } if (!done) { barrier; B } }
 *
 * and the `if`s are split as above. "Any thread" is asked through threadgroup memory. Three words take turns: in round r those that are not done write 1 to word
 * r % 3 and everybody 0 to the next one; then a barrier, and all read word r % 3. So nobody clears or sets a word that others may still read.
 * A loop that only whole SIMD groups could leave at different times stays as it is: Metal says that if one thread of the group comes to a barrier in a loop, all
 * do, in each round. */
static bool has_barrier(struct exec_list *list) { return cf_list_has_wg_barrier(list, NULL, false, NULL); }

struct leaving { nir_def *done, *skip; }; /* registers: has left the loop; goes on with the next round */

static void phis_to_registers(struct exec_list *list) {
    foreach_list_typed(nir_cf_node, node, node, list) {
        if (node->type == nir_cf_node_block) nir_lower_phis_to_regs_block(nir_cf_node_as_block(node), false);
        if (node->type == nir_cf_node_if) phis_to_registers(&nir_cf_node_as_if(node)->then_list), phis_to_registers(&nir_cf_node_as_if(node)->else_list);
        if (node->type == nir_cf_node_loop) phis_to_registers(&nir_cf_node_as_loop(node)->body);
    }
}
/* Jumps of this loop become notes, and what follows one is only done without a note. 1: there was a jump, 0: none, -1: one that isn't a loop's */
static int jumps_to_notes(struct exec_list *list, const struct leaving *l) {
    int any = 0;
    foreach_list_typed(nir_cf_node, node, node, list) {
        int here = 0;
        if (node->type == nir_cf_node_block) {
            nir_instr *last = nir_block_last_instr(nir_cf_node_as_block(node));
            if (!last || last->type != nir_instr_type_jump) continue;
            const nir_jump_type type = nir_instr_as_jump(last)->type;
            if (type != nir_jump_break && type != nir_jump_continue) return -1;
            nir_builder b = nir_builder_at(nir_before_instr(last));
            nir_store_reg(&b, nir_imm_true(&b), type == nir_jump_break ? l->done : l->skip);
            nir_instr_remove(last);
            return 1;
        }
        if (node->type == nir_cf_node_loop) continue; /* its jumps are its own */
        nir_if *nif = nir_cf_node_as_if(node);
        const int a = jumps_to_notes(&nif->then_list, l), b_ = a < 0 ? a : jumps_to_notes(&nif->else_list, l);
        here = a < 0 || b_ < 0 ? -1 : a | b_;
        if (here < 0) return here;
        if (!here) continue;
        any = 1;
        nir_cf_list rest;
        nir_cf_extract(&rest, nir_after_cf_node(node), nir_after_cf_list(list));
        nir_builder b = nir_builder_at(nir_after_cf_node(node));
        nir_if *more = nir_push_if(&b, nir_inot(&b, nir_ior(&b, nir_load_reg(&b, l->done), nir_load_reg(&b, l->skip))));
        nir_cf_reinsert(&rest, b.cursor);
        nir_pop_if(&b, more);
        return jumps_to_notes(&more->then_list, l) < 0 ? -1 : 1;
    }
    return any;
}
static void group_barrier(nir_builder *b) {
    nir_barrier(b, .execution_scope = SCOPE_WORKGROUP, .memory_scope = SCOPE_WORKGROUP, .memory_semantics = NIR_MEMORY_ACQ_REL, .memory_modes = nir_var_mem_shared);
}
/* 'enters': who takes part, or NULL for all */
static bool wait_for_all(nir_loop *loop, nir_def *enters) {
    nir_function_impl *impl = nir_cf_node_get_function(&loop->cf_node);
    nir_shader *nir = impl->function->shader;
    if (nir_loop_has_continue_construct(loop)) return false;
    phis_to_registers(&loop->body);
    nir_lower_phis_to_regs_block(nir_cf_node_as_block(nir_cf_node_next(&loop->cf_node)), false);

    nir_builder b = nir_builder_at(nir_before_cf_node(&loop->cf_node));
    const struct leaving l = {nir_decl_reg(&b, 1, 1, 0), nir_decl_reg(&b, 1, 1, 0)};
    nir_def *round = nir_decl_reg(&b, 1, 32, 0);
    const unsigned words = ALIGN_POT(nir->info.shared_size, 4);
    nir->info.shared_size = words + 12;
    nir->info.shared_memory_explicit_layout = true;
    nir_store_reg(&b, enters ? nir_inot(&b, enters) : nir_imm_false(&b), l.done);
    nir_store_reg(&b, nir_imm_int(&b, 0), round);
    nir_store_shared(&b, nir_imm_int(&b, 0), nir_imm_int(&b, words), .align_mul = 4);
    group_barrier(&b);

    if (jumps_to_notes(&loop->body, &l) < 0) return false;
    nir_cf_list body;
    nir_cf_extract(&body, nir_before_cf_list(&loop->body), nir_after_cf_list(&loop->body));
    b = nir_builder_at(nir_before_cf_list(&loop->body));
    nir_def *now = nir_load_reg(&b, round), *next = nir_bcsel(&b, nir_ieq_imm(&b, now, 2), nir_imm_int(&b, 0), nir_iadd_imm(&b, now, 1));
    nir_def *here = nir_iadd_imm(&b, nir_ishl_imm(&b, now, 2), words);
    nir_store_shared(&b, nir_imm_int(&b, 0), nir_iadd_imm(&b, nir_ishl_imm(&b, next, 2), words), .align_mul = 4);
    nir_push_if(&b, nir_inot(&b, nir_load_reg(&b, l.done)));
    nir_store_shared(&b, nir_imm_int(&b, 1), here, .align_mul = 4);
    nir_pop_if(&b, NULL);
    group_barrier(&b);
    nir_store_reg(&b, next, round);
    nir_break_if(&b, nir_ieq_imm(&b, nir_load_shared(&b, 1, 32, here, .align_mul = 4), 0));
    nir_store_reg(&b, nir_imm_false(&b), l.skip);
    nir_if *work = nir_push_if(&b, nir_inot(&b, nir_load_reg(&b, l.done)));
    nir_cf_reinsert(&body, b.cursor);
    nir_pop_if(&b, work);
    return true;
}

static void analyze(nir_function_impl *impl, unsigned more) {
    nir_progress(true, impl, nir_metadata_none);
    nir_lower_reg_intrinsics_to_ssa_impl(impl);
    nir_repair_ssa_impl(impl);
    /* Every round puts phis into registers and back, and what nobody needs of them would double each time */
    nir_shader *const nir = impl->function->shader;
    nir_opt_copy_prop(nir), nir_opt_remove_phis(nir), nir_opt_dce(nir);
    nir_metadata_require(impl, nir_metadata_block_index | nir_metadata_dominance);
    nir_divergence_analysis_impl(impl, nir->options->divergence_analysis_options | more);
}
/* A loop with a barrier that threads of one SIMD group leave at different times */
static nir_loop *find_uneven(struct exec_list *list) {
    foreach_list_typed(nir_cf_node, node, node, list) {
        nir_loop *found = NULL;
        if (node->type == nir_cf_node_if && !(found = find_uneven(&nir_cf_node_as_if(node)->then_list))) found = find_uneven(&nir_cf_node_as_if(node)->else_list);
        if (node->type == nir_cf_node_loop) {
            nir_loop *loop = nir_cf_node_as_loop(node);
            found = nir_loop_is_divergent(loop) && has_barrier(&loop->body) ? loop : find_uneven(&loop->body);
        }
        if (found) return found;
    }
    return NULL;
}
/* An `if` that only a part of the group takes, with such a loop right in it, and what is in the way of taking it apart: nothing */
static nir_loop *loop_at_top(struct exec_list *list) {
    foreach_list_typed(nir_cf_node, node, node, list)
        if (node->type == nir_cf_node_loop && has_barrier(&nir_cf_node_as_loop(node)->body)) return nir_cf_node_as_loop(node);
    return NULL;
}
static nir_if *find_entered(struct exec_list *list, bool some) {
    foreach_list_typed(nir_cf_node, node, node, list) {
        nir_if *inner = NULL;
        if (node->type == nir_cf_node_loop) inner = find_entered(&nir_cf_node_as_loop(node)->body, some);
        if (node->type == nir_cf_node_if) {
            nir_if *nif = nir_cf_node_as_if(node);
            const bool part = some || nif->condition.ssa->divergent;
            inner = find_entered(&nif->then_list, part);
            if (!inner) inner = find_entered(&nif->else_list, part);
            if (!inner && part && (loop_at_top(&nif->then_list) || loop_at_top(&nif->else_list)) &&
                !nir_block_ends_in_jump(nir_if_last_then_block(nif)) && !nir_block_ends_in_jump(nir_if_last_else_block(nif)))
                inner = nif;
        }
        if (inner) return inner;
    }
    return NULL;
}
/* if (c) { A; loop; B } else { C }   becomes   if (c) { A } else { C }   loop for those with c;   if (c) { B } */
static bool take_out(nir_if *nif) {
    nir_loop *loop = loop_at_top(&nif->then_list);
    const bool in_then = loop;
    if (!in_then) loop = loop_at_top(&nif->else_list);
    nir_lower_phis_to_regs_block(nir_cf_node_as_block(nir_cf_node_next(&nif->cf_node)), false);
    phis_to_registers(&loop->body);
    nir_lower_phis_to_regs_block(nir_cf_node_as_block(nir_cf_node_next(&loop->cf_node)), false);
    nir_def *const c = nif->condition.ssa;
    nir_cf_list rest, whole;
    nir_cf_extract(&rest, nir_after_cf_node(&loop->cf_node), nir_after_cf_list(in_then ? &nif->then_list : &nif->else_list));
    nir_cf_extract(&whole, nir_before_cf_node(&loop->cf_node), nir_after_cf_node(&loop->cf_node));
    nir_builder b = nir_builder_at(nir_after_cf_node(&nif->cf_node));
    nir_if *again = nir_push_if(&b, c);
    if (!in_then) nir_push_else(&b, again);
    nir_cf_reinsert(&rest, nir_before_cf_list(in_then ? &again->then_list : &again->else_list));
    nir_pop_if(&b, again);
    nir_cf_reinsert(&whole, nir_before_cf_node(&again->cf_node));
    b = nir_builder_at(nir_before_cf_node(&loop->cf_node));
    return wait_for_all(loop, in_then ? c : nir_inot(&b, c));
}
/* Is there still a barrier that a part of a SIMD group goes around? */
static bool skipped(struct exec_list *list, bool some) {
    foreach_list_typed(nir_cf_node, node, node, list) {
        if (node->type == nir_cf_node_block) {
            if (some) nir_foreach_instr(instr, nir_cf_node_as_block(node)) if (is_wg_barrier(instr)) return true;
        } else if (node->type == nir_cf_node_loop) {
            nir_loop *loop = nir_cf_node_as_loop(node);
            if (skipped(&loop->body, some || nir_loop_is_divergent(loop))) return true;
        } else {
            nir_if *nif = nir_cf_node_as_if(node);
            const bool part = some || nif->condition.ssa->divergent;
            if (skipped(&nif->then_list, part) || skipped(&nif->else_list, part)) return true;
        }
    }
    return false;
}

bool mali_meet_at_all_barriers(nir_shader *nir) {
    nir_function_impl *impl = nir_shader_get_entrypoint(nir);
    if (!has_barrier(&impl->body)) return true;
    bool good = true;
    for (unsigned rounds = 0; good; rounds++) { /* each takes care of one, and none comes back */
        analyze(impl, 0);
        nir_loop *loop = find_uneven(&impl->body);
        if (loop) good = rounds < 64 && wait_for_all(loop, NULL);
        else {
            analyze(impl, nir_divergence_across_subgroups);
            nir_if *nif = find_entered(&impl->body, false);
            if (!nif) break;
            good = rounds < 64 && take_out(nif);
        }
    }
    if (good) mali_meet_at_barriers(nir);
    analyze(impl, 0);
    good = good && !skipped(&impl->body, false);
    nir_progress(true, impl, nir_metadata_none);
    nir_validate_shader(nir, "after mali_meet_at_all_barriers");
    return good;
}
#endif
