/* SPDX-License-Identifier: MIT */
/* Runs chains of compute jobs on this computer, for tests without a GPU: the jobs are read as the hardware would read them (sizes, registers, threadgroup memory,
 * dependencies), and the functions are their NIR, as it was before compiling. So it shows what the driver writes into jobs, and whether it has put them in order;
 * it shows nothing of the compiler and of the hardware.
 *
 * Of all jobs that may begin, one is taken that others wait for, and those that nobody waits for come as late as possible; of equal ones the last of the chain. So
 * whatever lacks a dependency runs in the wrong order. Only what these tests need is there. */
#pragma once
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__ /* only ucontext.h asks for it: before the others it would change their functions */
#define _XOPEN_SOURCE 600
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif
#include <ucontext.h>

#include "mali_jobs_private.h"

#include "compiler/nir/nir_builder.h"
#include "compiler/nir/nir_constant_expressions.h"

struct cpu_program { uint64_t descriptor; nir_shader *nir; const struct mali_function *function; };
static struct cpu_program cpu_program[64];
static unsigned cpu_programs;

static bool cpu_writes; /* what cpu_at() is asked for just now */
#ifdef CPU_AT /* a test has a cpu_at() of its own */
static void *cpu_at(uint64_t gpu, uint64_t bytes);
#else
#include "kernel.h"
/* Memory that the jobs may use, and where the CPU has it */
static struct { struct mali_ptr at; uint64_t bytes; } cpu_piece[8192];
static unsigned cpu_pieces;
static struct mali_ptr cpu_note(struct mali_ptr at, uint64_t bytes) {
    if (cpu_pieces == ARRAY_SIZE(cpu_piece)) abort();
    if (at.gpu) cpu_piece[cpu_pieces].at = at, cpu_piece[cpu_pieces++].bytes = bytes;
    return at;
}
/* For pools, in place of gpu_block */
static struct mali_ptr cpu_block_of(void *flags, uint32_t size, uint32_t *got) {
    const struct mali_ptr at = gpu_block(flags, size, got);
    return cpu_note(at, *got);
}
/* NULL: nothing there */
static void *cpu_at(uint64_t gpu, uint64_t bytes) {
    static unsigned last;
    for (unsigned n = 0; n < cpu_pieces; n++) {
        const unsigned i = (last + n) % cpu_pieces;
        if (gpu < cpu_piece[i].at.gpu || gpu + bytes > cpu_piece[i].at.gpu + cpu_piece[i].bytes) continue;
        return last = i, cpu_piece[i].at.cpu ? (uint8_t *)cpu_piece[i].at.cpu + (gpu - cpu_piece[i].at.gpu) : NULL;
    }
    return NULL;
}
#endif

static char cpu_fault[256];
static jmp_buf cpu_end;
__attribute__((noreturn, format(printf, 1, 2))) static void cpu_stop(const char *format, ...) {
    va_list a;
    va_start(a, format), vsnprintf(cpu_fault, sizeof(cpu_fault), format, a), va_end(a);
    longjmp(cpu_end, 1);
}
static void *cpu_memory(uint64_t gpu, uint64_t bytes, bool writes) {
    static uint8_t nothing[256];
    if (gpu >> 63) return memset(nothing, 0, sizeof(nothing)); /* MALI_NULL_ADDRESS and behind it */
    cpu_writes = writes;
    void *const at = cpu_at(gpu, bytes);
    if (!at) cpu_stop("%s %llu bytes at %#llx, where nothing is", writes ? "writes" : "reads", (unsigned long long)bytes, (unsigned long long)gpu);
    return at;
}

/* 'nir' as mali_builtin_compile takes it. To be called before that. It is checked too, as the compiler itself doesn't do it everywhere */
static nir_shader *cpu_keep(const nir_shader *nir) {
    nir_shader *const own = nir_shader_clone(NULL, nir);
    NIR_PASS(_, own, nir_lower_vars_to_ssa);
    NIR_PASS(_, own, nir_opt_constant_folding);
    NIR_PASS(_, own, nir_opt_dce);
    nir_index_ssa_defs(nir_shader_get_entrypoint(own)), nir_index_blocks(nir_shader_get_entrypoint(own));
    return own;
}
static void cpu_add(const struct mali_program *p, nir_shader *kept) {
    if (cpu_programs == ARRAY_SIZE(cpu_program)) abort();
    cpu_program[cpu_programs++] = (struct cpu_program){p->descriptor, kept, p->function};
}

/* ---- one thread ---- */

typedef nir_const_value cpu_value[4];
struct cpu_group { const struct cpu_program *p; uint32_t words[MALI_WORDS + 1]; uint32_t id[3], size[3]; uint8_t *shared; uint32_t shared_bytes; };
struct cpu_thread { struct cpu_group *g; uint32_t local[3]; cpu_value *v; const nir_block *before; bool done; ucontext_t at; void *stack; };
static ucontext_t cpu_main;

static uint64_t cpu_number(struct cpu_thread *t, nir_src s, unsigned k) { return nir_const_value_as_uint(t->v[s.ssa->index][k], s.ssa->bit_size); }
static void cpu_set(struct cpu_thread *t, nir_def *d, unsigned k, uint64_t n) { t->v[d->index][k] = nir_const_value_for_raw_uint(n, d->bit_size); }
static uint64_t cpu_read(const void *from, unsigned bytes) { uint64_t n = 0; return memcpy(&n, from, bytes), n; }

static void cpu_intrinsic(struct cpu_thread *t, nir_intrinsic_instr *in) {
    struct cpu_group *const g = t->g;
    const uint32_t *const system = g->words + MALI_WORD_SYSTEM;
    nir_def *const d = &in->def;
    const unsigned n = nir_intrinsic_infos[in->intrinsic].has_dest ? d->num_components : 0;
    uint32_t three[3];
    switch (in->intrinsic) {
    case nir_intrinsic_load_push_constant: {
        const uint64_t at = nir_intrinsic_base(in) + cpu_number(t, in->src[0], 0);
        for (unsigned k = 0; k < n; k++) cpu_set(t, d, k, cpu_read((const uint8_t *)g->words + at + k * d->bit_size / 8, d->bit_size / 8));
        return;
    }
    case nir_intrinsic_load_ubo: { /* the translator's parameters. Only the offsets of threadgroup arguments are needed here */
        const uint64_t at = cpu_number(t, in->src[1], 0);
        if (cpu_number(t, in->src[0], 0) != MF_AIR_IB_PARAM_UBO || at < MF_AIR_TG_PARAM_OFF) cpu_stop("a parameter that this can't read");
        cpu_set(t, d, 0, g->words[MALI_WORD_THREADGROUP + (at - MF_AIR_TG_PARAM_OFF) / 4]);
        return;
    }
    case nir_intrinsic_load_global: {
        const uint8_t *const from = cpu_memory(cpu_number(t, in->src[0], 0), n * d->bit_size / 8, false);
        for (unsigned k = 0; k < n; k++) cpu_set(t, d, k, cpu_read(from + k * d->bit_size / 8, d->bit_size / 8));
        return;
    }
    case nir_intrinsic_store_global: case nir_intrinsic_store_shared: {
        const unsigned count = nir_src_num_components(in->src[0]), bytes = nir_src_bit_size(in->src[0]) / 8;
        uint64_t at = cpu_number(t, in->src[1], 0);
        uint8_t *to;
        if (in->intrinsic == nir_intrinsic_store_shared) {
            at += nir_intrinsic_base(in);
            if (at + count * bytes > g->shared_bytes) cpu_stop("writes threadgroup memory at %llu, of %u bytes", (unsigned long long)at, g->shared_bytes);
            to = g->shared + at;
        } else to = cpu_memory(at, count * bytes, true);
        for (unsigned k = 0; k < count; k++) {
            const uint64_t x = cpu_number(t, in->src[0], k);
            if (nir_intrinsic_write_mask(in) >> k & 1) memcpy(to + k * bytes, &x, bytes);
        }
        return;
    }
    case nir_intrinsic_load_shared: {
        const uint64_t at = cpu_number(t, in->src[0], 0) + nir_intrinsic_base(in);
        if (at + n * d->bit_size / 8 > g->shared_bytes) cpu_stop("reads threadgroup memory at %llu, of %u bytes", (unsigned long long)at, g->shared_bytes);
        for (unsigned k = 0; k < n; k++) cpu_set(t, d, k, cpu_read(g->shared + at + k * d->bit_size / 8, d->bit_size / 8));
        return;
    }
    case nir_intrinsic_global_atomic: {
        uint32_t *const at = cpu_memory(cpu_number(t, in->src[0], 0), 4, true);
        if (nir_intrinsic_atomic_op(in) != nir_atomic_op_iadd || d->bit_size != 32) cpu_stop("an atomic that this can't do");
        cpu_set(t, d, 0, *at), *at += (uint32_t)cpu_number(t, in->src[1], 0);
        return;
    }
    case nir_intrinsic_global_atomic_swap: {
        uint32_t *const at = cpu_memory(cpu_number(t, in->src[0], 0), 4, true);
        if (nir_intrinsic_atomic_op(in) != nir_atomic_op_cmpxchg || d->bit_size != 32) cpu_stop("an atomic that this can't do");
        const uint32_t was = *at;
        if (was == (uint32_t)cpu_number(t, in->src[1], 0)) *at = (uint32_t)cpu_number(t, in->src[2], 0);
        cpu_set(t, d, 0, was);
        return;
    }
    case nir_intrinsic_barrier: swapcontext(&t->at, &cpu_main); return;
    case nir_intrinsic_load_workgroup_id: memcpy(three, g->id, 12); break;
    case nir_intrinsic_load_local_invocation_id: memcpy(three, t->local, 12); break;
    case nir_intrinsic_load_global_invocation_id: for (unsigned k = 0; k < 3; k++) three[k] = g->id[k] * (g->p->function->group[0] && !g->p->function->combined ? g->size[k] : system[4 * MALI_SYSTEM_WHOLE_GROUP + k]) + t->local[k]; break; /* a fixed size is in the code */
    case nir_intrinsic_load_num_workgroups: memcpy(three, &system[4 * MALI_SYSTEM_GROUPS], 12); break;
    case nir_intrinsic_load_workgroup_size: memcpy(three, &system[4 * MALI_SYSTEM_GROUP_SIZE], 12); break;
    default: cpu_stop("%s, which this can't do", nir_intrinsic_infos[in->intrinsic].name);
    }
    for (unsigned k = 0; k < n; k++) cpu_set(t, d, k, three[k]);
}
static void cpu_alu(struct cpu_thread *t, nir_alu_instr *alu) {
    const nir_op_info *const info = &nir_op_infos[alu->op];
    nir_const_value src[NIR_ALU_MAX_INPUTS][NIR_MAX_VEC_COMPONENTS], *srcs[NIR_ALU_MAX_INPUTS], to[NIR_MAX_VEC_COMPONENTS] = {0};
    unsigned bits = nir_alu_type_get_type_size(info->output_type) ? 0 : alu->def.bit_size;
    for (unsigned i = 0; i < info->num_inputs; i++) {
        if (!bits && !nir_alu_type_get_type_size(info->input_types[i])) bits = alu->src[i].src.ssa->bit_size;
        for (unsigned k = 0; k < nir_ssa_alu_instr_src_components(alu, i); k++) src[i][k] = t->v[alu->src[i].src.ssa->index][alu->src[i].swizzle[k]];
        srcs[i] = src[i];
    }
    nir_eval_const_opcode(alu->op, to, NULL, alu->def.num_components, bits ? bits : 32, srcs, 0);
    memcpy(t->v[alu->def.index], to, alu->def.num_components * sizeof(to[0]));
}
enum cpu_way { CPU_ON, CPU_BREAK, CPU_CONTINUE };
static enum cpu_way cpu_block(struct cpu_thread *t, nir_block *b) {
    cpu_value phi[16];
    unsigned phis = 0, k = 0;
    nir_foreach_phi(p, b) { /* all at once */
        nir_foreach_phi_src(s, p) if (s->pred == t->before) memcpy(phi[phis], t->v[s->src.ssa->index], sizeof(cpu_value));
        if (++phis > ARRAY_SIZE(phi)) cpu_stop("too many phis");
    }
    nir_foreach_phi(p, b) memcpy(t->v[p->def.index], phi[k++], sizeof(cpu_value));
    t->before = b;
    nir_foreach_instr(instr, b) {
        switch (instr->type) {
        case nir_instr_type_phi: case nir_instr_type_undef: break;
        case nir_instr_type_alu: cpu_alu(t, nir_instr_as_alu(instr)); break;
        case nir_instr_type_load_const: {
            const nir_load_const_instr *const c = nir_instr_as_load_const(instr);
            memcpy(t->v[c->def.index], c->value, c->def.num_components * sizeof(c->value[0]));
            break;
        }
        case nir_instr_type_tex: { /* there are no texels here: what comes back is what the texture and the sampler were bound as */
            nir_tex_instr *const x = nir_instr_as_tex(instr);
            const uint32_t *const w = t->g->words;
            for (unsigned k = 0; k < x->def.num_components; k++) cpu_set(t, &x->def, k, k == 0 ? w[MALI_WORD_TEXTURE + x->texture_index] : k == 1 ? w[MALI_WORD_SAMPLER + x->sampler_index] : 0);
            break;
        }
        case nir_instr_type_intrinsic: cpu_intrinsic(t, nir_instr_as_intrinsic(instr)); break;
        case nir_instr_type_jump: return nir_instr_as_jump(instr)->type == nir_jump_break ? CPU_BREAK : CPU_CONTINUE;
        default: cpu_stop("an instruction that this can't do");
        }
    }
    return CPU_ON;
}
static enum cpu_way cpu_list(struct cpu_thread *t, struct exec_list *list) {
    foreach_list_typed(nir_cf_node, node, node, list) {
        enum cpu_way way = CPU_ON;
        if (node->type == nir_cf_node_block) way = cpu_block(t, nir_cf_node_as_block(node));
        else if (node->type == nir_cf_node_if) {
            nir_if *const i = nir_cf_node_as_if(node);
            way = cpu_list(t, t->v[i->condition.ssa->index][0].b ? &i->then_list : &i->else_list);
        } else if (node->type == nir_cf_node_loop) {
            for (unsigned n = 0; cpu_list(t, &nir_cf_node_as_loop(node)->body) != CPU_BREAK;) if (++n > 1u << 24) cpu_stop("a loop without an end");
        }
        if (way != CPU_ON) return way;
    }
    return CPU_ON;
}
static struct cpu_thread *cpu_started;
static void cpu_enter(void) {
    struct cpu_thread *const t = cpu_started;
    cpu_list(t, &nir_shader_get_entrypoint(t->g->p->nir)->body);
    t->done = true;
    swapcontext(&t->at, &cpu_main);
}
/* All threads of a group, each up to the next barrier in turn. Without barriers no thread needs a stack of its own */
static void cpu_group(struct cpu_group *g) {
    const unsigned n = g->size[0] * g->size[1] * g->size[2], values = nir_shader_get_entrypoint(g->p->nir)->ssa_alloc;
    bool barriers = false;
    nir_foreach_block(b, nir_shader_get_entrypoint(g->p->nir)) nir_foreach_instr(i, b) barriers |= i->type == nir_instr_type_intrinsic && nir_instr_as_intrinsic(i)->intrinsic == nir_intrinsic_barrier;
    enum { STACK = 128 << 10 };
    static uint8_t *stacks;
    struct cpu_thread *const t = calloc(n, sizeof(*t));
    cpu_value *const v = calloc((size_t)(barriers ? n : 1) * values, sizeof(*v));
    if (barriers && !stacks) stacks = malloc((size_t)STACK * 1024);
    for (unsigned i = 0; i < n; i++) {
        t[i] = (struct cpu_thread){.g = g, .v = v + (barriers ? (size_t)i * values : 0), .local = {i % g->size[0], i / g->size[0] % g->size[1], i / g->size[0] / g->size[1]}};
        if (!barriers) { cpu_list(&t[i], &nir_shader_get_entrypoint(g->p->nir)->body); continue; }
        getcontext(&t[i].at), t[i].at.uc_stack.ss_sp = stacks + (size_t)STACK * i, t[i].at.uc_stack.ss_size = STACK;
        makecontext(&t[i].at, cpu_enter, 0);
    }
    for (bool left = barriers; left;) {
        left = false;
        for (unsigned i = 0; i < n; i++) if (!t[i].done) cpu_started = &t[i], swapcontext(&cpu_main, &t[i].at), left |= !t[i].done;
    }
    free(v), free(t);
}

/* ---- jobs ---- */

struct cpu_job { uint64_t gpu; uint32_t type, number, after[2], left; uint64_t shared, shared_end; };
static struct mali_gpu cpu_gpu;

static void cpu_local(const struct MALI_SHADER_ENVIRONMENT *e, uint64_t *from, uint64_t *to, uint32_t *bytes) {
    pan_unpack((const struct mali_local_storage_packed *)cpu_memory(e->thread_storage, pan_size(LOCAL_STORAGE), false), LOCAL_STORAGE, l);
    *from = *to = 0, *bytes = 0;
    if (l.wls_instances == MALI_LOCAL_STORAGE_NO_WORKGROUP_MEM) return;
    *bytes = 1u << (l.wls_size_scale - 1), *from = l.wls_base_pointer, *to = *from + (uint64_t)*bytes * l.wls_instances * cpu_gpu.core_range;
}
static unsigned cpu_ran; /* groups */
static void cpu_compute(const void *job, struct cpu_job *j, bool run) {
    pan_section_unpack(job, COMPUTE_JOB, PAYLOAD, c);
    struct cpu_group g = {0};
    for (unsigned i = 0; i < cpu_programs; i++) if (cpu_program[i].descriptor == c.compute.shader) g.p = &cpu_program[i];
    if (!g.p) cpu_stop("a program that nobody knows");
    cpu_local(&c.compute, &j->shared, &j->shared_end, &g.shared_bytes);
    if (!run) return;
    const struct mali_function *const f = g.p->function;
    const uint32_t group[3] = {c.workgroup_size_x, c.workgroup_size_y, c.workgroup_size_z}, groups[3] = {c.workgroup_count_x, c.workgroup_count_y, c.workgroup_count_z};
    if (!groups[0] || !groups[1] || !groups[2] || !c.task_increment) cpu_stop("%u x %u x %u groups in steps of %u would hang the GPU", groups[0], groups[1], groups[2], c.task_increment);
    if (c.task_axis > 2 || c.task_increment > groups[c.task_axis]) cpu_stop("steps of %u along axis %u with %u groups", c.task_increment, c.task_axis, groups[c.task_axis]);

    for (unsigned i = 0; i < MALI_WORDS; i++) g.words[i] = 0xdeadbeef; /* what a function has no register for is not for it to know */
    const uint32_t *const registers = f->bindings.registers ? cpu_memory(c.compute.fau, 8 * c.compute.fau_count, false) : NULL;
    for (unsigned i = 0; i < f->bindings.registers; i++) if (f->bindings.in_register[i] < MALI_WORDS) g.words[f->bindings.in_register[i]] = registers[i];
    if (f->bindings.more) {
        uint64_t more;
        memcpy(&more, &g.words[MALI_WORD_MORE], 8);
        const uint32_t *const at = cpu_memory(more, 4 * f->bindings.more, false);
        for (unsigned i = 0; i < f->bindings.more; i++) if (f->bindings.in_memory[i] < MALI_WORDS) g.words[f->bindings.in_memory[i]] = at[i];
    }
    if (f->group[0] && memcmp(group, (const uint32_t[3]){f->group[0], f->group[1], f->group[2]}, 12)) cpu_stop("groups of another size than the function's");
    const uint32_t *const said = &g.words[MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_GROUP_SIZE], *const first = &g.words[MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_FIRST_GROUP];
    memcpy(g.size, f->combined ? said : group, 12);
    if (!f->group[0]) for (unsigned k = 0; k < 3; k++) if (said[k] != 0xdeadbeef && said[k] != group[k]) cpu_stop("the job has groups of %u along axis %u, and its words say %u", group[k], k, said[k]);
    g.shared = g.shared_bytes ? malloc(g.shared_bytes) : NULL;
    for (uint64_t n = 0; n < (uint64_t)groups[0] * groups[1] * groups[2]; n++, cpu_ran++) {
        const uint32_t at[3] = {(uint32_t)(n % groups[0]), (uint32_t)(n / groups[0] % groups[1]), (uint32_t)(n / groups[0] / groups[1])};
        for (unsigned k = 0; k < 3; k++) g.id[k] = at[k] + (f->group[0] && !f->combined ? 0 : first[k] == 0xdeadbeef ? 0 : first[k]);
        if (g.shared) memset(g.shared, 0xcc, g.shared_bytes);
        cpu_group(&g);
    }
    free(g.shared);
}

/* Jobs that may begin, the last of the chain on top: [0] those that others wait for, [1] the rest */
static struct { uint32_t at[1 << 18], count; } cpu_ready[2];
static void cpu_ready_add(unsigned k, uint32_t i) {
    uint32_t *const h = cpu_ready[k].at, n = cpu_ready[k].count++;
    for (; n && h[(n - 1) / 2] < i; n = (n - 1) / 2) h[n] = h[(n - 1) / 2];
    h[n] = i;
}
static uint32_t cpu_ready_take(unsigned k) {
    uint32_t *const h = cpu_ready[k].at, top = h[0], last = h[--cpu_ready[k].count], n = 0;
    for (uint32_t c; (c = 2 * n + 1) < cpu_ready[k].count; h[n] = h[c], n = c) {
        if (c + 1 < cpu_ready[k].count && h[c + 1] > h[c]) c++;
        if (h[c] <= last) break;
    }
    return h[n] = last, top;
}

/* NULL if all went well. 'others': jobs of the other types, when it's their turn; may be NULL */
static const char *cpu_run(uint64_t chain, void (*others)(uint32_t type, uint64_t gpu, void *job)) {
    static struct cpu_job job[1 << 18];
    static uint32_t by_number[65536];
    unsigned n = 0, left;
    cpu_fault[0] = 0;
    memset(by_number, 0, sizeof(by_number));
    if (setjmp(cpu_end)) return cpu_fault;
    for (uint64_t at = chain; at; n++) {
        if (n == ARRAY_SIZE(job)) cpu_stop("too many jobs");
        pan_unpack((const struct mali_job_header_packed *)cpu_memory(at, 128, false), JOB_HEADER, h);
        job[n] = (struct cpu_job){.gpu = at, .type = h.type, .number = h.index, .after = {h.dependency_1, h.dependency_2}};
        if (h.index) by_number[h.index] = n + 1;
        at = h.next;
    }
    /* jobs that could run at the same time must not have the same threadgroup memory */
    if (n <= 2048) {
        uint64_t *const before = calloc((size_t)n * 32, 8); /* bit k of job i: i waits for k, be it through others */
        for (unsigned i = 0; i < n; i++) {
            for (unsigned d = 0; d < 2; d++) {
                const unsigned k = job[i].after[d] ? by_number[job[i].after[d]] : 0;
                if (!k) continue;
                before[32 * i + (k - 1) / 64] |= 1ull << (k - 1) % 64;
                for (unsigned w = 0; w < 32; w++) before[32 * i + w] |= before[32 * (k - 1) + w];
            }
            if (job[i].type != MALI_JOB_TYPE_COMPUTE && job[i].type != MALI_JOB_TYPE_NOT_STARTED) continue;
            cpu_compute(cpu_memory(job[i].gpu, 128, false), &job[i], false);
            for (unsigned k = 0; k < i; k++)
                if (job[i].shared < job[k].shared_end && job[k].shared < job[i].shared_end && !(before[32 * i + k / 64] >> k % 64 & 1)) {
                    free(before);
                    cpu_stop("jobs %u and %u can run at the same time and have the same threadgroup memory", k + 1, i + 1);
                }
        }
        free(before);
    }
    /* who waits for whom: a list for each job, with an entry for each of the two dependencies of every other */
    static uint32_t waiter[ARRAY_SIZE(job)], more[2 * ARRAY_SIZE(job)];
    memset(waiter, 0, n * sizeof(*waiter)), cpu_ready[0].count = cpu_ready[1].count = 0;
    for (unsigned i = 0; i < n; i++) for (unsigned d = job[i].left = 0; d < 2; d++) {
        const uint32_t from = job[i].after[d] ? by_number[job[i].after[d]] : 0;
        if (job[i].after[d] && !from) cpu_stop("job %u waits for number %u, which nobody has", i + 1, job[i].after[d]);
        if (from) more[2 * i + d] = waiter[from - 1], waiter[from - 1] = 2 * i + d + 1, job[i].left++;
    }
    for (unsigned i = 0; i < n; i++) if (!job[i].left) cpu_ready_add(!waiter[i], i);
    for (left = n; cpu_ready[0].count || cpu_ready[1].count; left--) {
        const unsigned i = cpu_ready_take(!cpu_ready[0].count);
        struct cpu_job *const j = &job[i];
        uint32_t *const at = cpu_memory(j->gpu, 128, true);
        const uint32_t type = at[4] >> 1 & 127; /* it can have got one since */
        if (at[4] >> 16 != j->number) cpu_stop("job %u has another number now", i + 1);
        if (type == MALI_JOB_TYPE_COMPUTE) cpu_compute(at, j, true);
        else if (type == MALI_JOB_TYPE_NOT_STARTED) cpu_stop("job %u never got a type", i + 1);
        else if (type != MALI_JOB_TYPE_NULL && others) others(type, j->gpu, at);
        for (uint32_t k = waiter[i]; k; k = more[k - 1]) if (!--job[(k - 1) / 2].left) cpu_ready_add(!waiter[(k - 1) / 2], (k - 1) / 2);
    }
    if (left) cpu_stop("%u jobs wait for ever", left);
    return NULL;
}

/* ---- draws ---- */

static uint32_t cpu_index(const struct MALI_PRIMITIVE *p, uint64_t from, uint32_t i) {
    if (p->index_type == MALI_INDEX_TYPE_NONE) return i;
    if (p->index_type == MALI_INDEX_TYPE_UINT32) return *(const uint32_t *)cpu_memory(from + 4ull * i, 4, false);
    const uint16_t n = *(const uint16_t *)cpu_memory(from + 2ull * i, 2, false);
    return n == 0xffff ? ~0u : n;
}
/* Whether two draws are the same but for their addresses. Of lines, those that a restart leaves out don't count. NULL, or what differs */
static const char *cpu_differ(uint64_t a, uint64_t b, const struct mali_pipeline *pipe) {
    const void *const job[2] = {cpu_at(a, 384), cpu_at(b, 384)};
    cpu_fault[0] = 0;
    if (setjmp(cpu_end)) return cpu_fault;
    struct MALI_PRIMITIVE p[2];
    struct MALI_INDICES at[2];
    struct MALI_COUNT instances[2];
    struct MALI_SHADER_ENVIRONMENT e[2];
    for (unsigned k = 0; k < 2; k++) {
        pan_section_unpack(job[k], MALLOC_VERTEX_JOB, PRIMITIVE, x);
        pan_section_unpack(job[k], MALLOC_VERTEX_JOB, INDICES, y);
        pan_section_unpack(job[k], MALLOC_VERTEX_JOB, INSTANCE_COUNT, z);
        pan_section_unpack(job[k], MALLOC_VERTEX_JOB, POSITION, w);
        p[k] = x, at[k] = y, instances[k] = z, e[k] = w;
    }
    if (p[0].draw_mode != p[1].draw_mode || p[0].index_type != p[1].index_type) cpu_stop("mode %u with indices %u, and not %u with %u", p[0].draw_mode, p[0].index_type, p[1].draw_mode, p[1].index_type);
    if (p[0].base_vertex_offset != p[1].base_vertex_offset || instances[0].count != instances[1].count)
        cpu_stop("first vertex %d, %u instances, and not %d, %u", (int)p[0].base_vertex_offset, (unsigned)instances[0].count, (int)p[1].base_vertex_offset, (unsigned)instances[1].count);
    const bool lines = p[0].draw_mode == MALI_DRAW_MODE_LINES;
    if (!lines && p[0].index_count != p[1].index_count) cpu_stop("%u vertices and not %u", (unsigned)p[0].index_count, (unsigned)p[1].index_count);
    for (uint32_t i = 0, k = 0, n = 0;; i++, k++, n++) {
        while (lines && i < p[0].index_count && cpu_index(&p[0], at[0].address, i) == ~0u) i++;
        while (lines && k < p[1].index_count && cpu_index(&p[1], at[1].address, k) == ~0u) k++;
        const bool end[2] = {i >= p[0].index_count, k >= p[1].index_count};
        if (end[0] != end[1]) cpu_stop("%s indices, from %u on", end[0] ? "too few" : "too many", n);
        if (end[0]) break;
        const uint32_t x = cpu_index(&p[0], at[0].address, i), y = cpu_index(&p[1], at[1].address, k);
        if (x != y) cpu_stop("index %u is %u and should be %u", n, x, y);
    }
    const struct mali_bindings *const f = &pipe->vertex.function->bindings;
    const uint32_t *const r[2] = {cpu_memory(e[0].fau, 8 * e[0].fau_count, false), cpu_memory(e[1].fau, 8 * e[1].fau_count, false)};
    for (unsigned i = 0; i < f->registers; i++) {
        const unsigned w = f->in_register[i];
        if (w >= MALI_WORDS || w == MALI_WORD_MORE || w == MALI_WORD_MORE + 1) continue;
        if (r[0][i] != r[1][i]) cpu_stop("word %u is %#x and should be %#x", w, r[0][i], r[1][i]);
    }
    if (pipe->buffers) { /* sizes and addresses, as in the hardware's table */
        const uint8_t *t[2];
        for (unsigned k = 0; k < 2; k++) {
            const struct mali_resource_packed *const table = cpu_memory(e[k].resources & ~63ull, 4 * sizeof(*table), false);
            pan_unpack(&table[MALI_TABLE_VERTEX_BUFFER], RESOURCE, x);
            t[k] = cpu_memory(x.address, x.size, false);
        }
        for (unsigned i = 0; i < pipe->buffers; i++) if (memcmp(t[0] + 32 * i, t[1] + 32 * i, 16)) {
            const uint32_t *const x = (const uint32_t *)(t[0] + 32 * i), *const y = (const uint32_t *)(t[1] + 32 * i);
            cpu_stop("vertex buffer %u has %u bytes at %#x%08x and should have %u at %#x%08x", i, x[1], x[3], x[2], y[1], y[3], y[2]);
        }
    }
    return NULL;
}
/* The draws of a chain, in its order */
static unsigned cpu_draws(uint64_t chain, uint64_t *to, unsigned room) {
    unsigned n = 0;
    while (chain) {
        pan_unpack((const struct mali_job_header_packed *)cpu_at(chain, 32), JOB_HEADER, h);
        if (h.type == MALI_JOB_TYPE_MALLOC_VERTEX && n < room) to[n++] = chain;
        chain = h.next;
    }
    return n;
}
