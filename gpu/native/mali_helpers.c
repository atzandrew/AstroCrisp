/* SPDX-License-Identifier: MIT */
/* Kernels that fill in jobs, because their sizes are in memory and the hardware only takes them from the job itself. What they write is in memory that the GPU
 * may write; everything that the sizes change is in mali_fill_dispatch and mali_fill_draw. */
#include "mali_jobs_private.h"

#include "compiler/nir/nir_builder.h"
#include "pan_shader.h"

static nir_builder begin(const char *name) {
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(PAN_ARCH, MESA_SHADER_COMPUTE, false), "%s", name);
    b.shader->info.workgroup_size[0] = b.shader->info.workgroup_size[1] = b.shader->info.workgroup_size[2] = 1;
    return b;
}
static nir_def *slot_0(nir_builder *b) { return nir_load_push_constant(b, 1, 64, nir_imm_int(b, 0), .base = 0, .range = 8); }
static nir_def *load(nir_builder *b, nir_def *at, unsigned offset, unsigned n, unsigned bits) {
    return nir_load_global(b, n, bits, nir_iadd_imm(b, at, offset), .align_mul = bits == 64 ? 8 : 4);
}
static void store(nir_builder *b, nir_def *at, unsigned offset, nir_def *v) { nir_store_global(b, v, nir_iadd_imm(b, at, offset), .align_mul = v->bit_size == 64 ? 8 : 4); }
/* into register 'place' of a job, if it has one for this */
static void store_register(nir_builder *b, nir_def *registers, nir_def *place, nir_def *v) {
    nir_if *there = nir_push_if(b, nir_ine_imm(b, place, ~0u));
    nir_store_global(b, v, nir_iadd(b, registers, nir_u2u64(b, nir_ishl_imm(b, place, 2))), .align_mul = 4);
    nir_pop_if(b, there);
}
#define FIELD(T, name, n) load(&b, at, offsetof(struct T, name), n, 8 * sizeof(((struct T *)0)->name) / (n))

nir_shader *mali_helper_dispatch(const void *parameter) {
    nir_builder b = begin("fill a dispatch");
    nir_def *const at = slot_0(&b), *const job = FIELD(mali_fill_dispatch, job, 1), *const registers = FIELD(mali_fill_dispatch, registers, 1);
    nir_def *const groups = load(&b, FIELD(mali_fill_dispatch, arguments, 1), 0, 3, 32);
    nir_def *const fit = FIELD(mali_fill_dispatch, fit, 1), *const cores = FIELD(mali_fill_dispatch, cores, 1), *const enough = nir_imul(&b, fit, cores);
    nir_def *g[3], *some = nir_imm_true(&b), *total = nir_imm_int(&b, 1);
    /* as split() in mali_jobs.c. 'enough' is below 2^12, so nothing overflows */
    for (unsigned i = 0; i < 3; i++) {
        g[i] = nir_channel(&b, groups, i);
        some = nir_iand(&b, some, nir_ine_imm(&b, g[i], 0));
        total = nir_umin(&b, nir_imul(&b, total, nir_umin(&b, g[i], enough)), enough);
    }
    nir_def *n = nir_udiv(&b, nir_iadd(&b, total, nir_iadd_imm(&b, cores, -1)), cores), *axis = nir_imm_int(&b, 0), *size = g[0];
    for (unsigned i = 0; i < 2; i++) {
        nir_def *const on = nir_iand(&b, nir_ieq_imm(&b, axis, i), nir_ult(&b, g[i], n));
        n = nir_bcsel(&b, on, nir_umax(&b, nir_udiv(&b, n, nir_umax(&b, g[i], nir_imm_int(&b, 1))), nir_imm_int(&b, 1)), n);
        axis = nir_bcsel(&b, on, nir_imm_int(&b, i + 1), axis), size = nir_bcsel(&b, on, g[i + 1], size);
    }
    n = nir_umax(&b, nir_umin(&b, nir_umin(&b, n, size), nir_imm_int(&b, (1 << 14) - 1)), nir_imm_int(&b, 1));
    store(&b, job, pan_section_offset(COMPUTE_JOB, PAYLOAD) + 4, nir_ior(&b, n, nir_ishl_imm(&b, axis, 14)));
    store(&b, job, pan_section_offset(COMPUTE_JOB, PAYLOAD) + 8, groups);
    nir_def *const group = FIELD(mali_fill_dispatch, group, 3);
    for (unsigned i = 0; i < 6; i++) {
        nir_def *const v = nir_channel(&b, i < 3 ? groups : nir_imul(&b, groups, group), i % 3);
        store_register(&b, registers, load(&b, at, offsetof(struct mali_fill_dispatch, place) + 4 * i, 1, 32), v);
    }
    store(&b, job, 16, nir_bcsel(&b, some, FIELD(mali_fill_dispatch, header, 1), FIELD(mali_fill_dispatch, nothing, 1)));
    return b.shader;
}

/* ---- draws ---- */

struct sizes { nir_def *count, *instances, *first, *first_instance, *start /* of the indices */; };
/* Metal's words for an indirect draw: with indices there are five of them */
static struct sizes arguments(nir_builder *b, nir_def *from, nir_def *indexed) {
    nir_def *const w = load(b, from, 0, 4, 32);
    nir_def *const none = nir_imm_int(b, 0);
    nir_push_if(b, indexed);
    nir_def *const last = load(b, from, 16, 1, 32);
    nir_pop_if(b, NULL);
    nir_def *const fifth = nir_if_phi(b, last, none);
    return (struct sizes){nir_channel(b, w, 0), nir_channel(b, w, 1), nir_bcsel(b, indexed, nir_channel(b, w, 3), nir_channel(b, w, 2)),
                          nir_bcsel(b, indexed, fifth, nir_channel(b, w, 3)), nir_bcsel(b, indexed, nir_channel(b, w, 2), nir_imm_int(b, 0))};
}
static nir_variable *number(nir_builder *b, const char *name, nir_def *v) {
    nir_variable *const n = nir_local_variable_create(b->impl, glsl_uint_type(), name);
    nir_store_var(b, n, v, 1);
    return n;
}
static void set(nir_builder *b, nir_variable *to, nir_def *v) { nir_store_var(b, to, v, 1); }
#define MOVE(b, to, by) set(b, to, nir_iadd_imm(b, nir_load_var(b, to), by))

/* Everything in the job at 'at' (struct mali_fill_draw) that depends on the sizes */
static void fill_draw(nir_builder *b_, nir_def *at, struct sizes s, nir_def *wrong) {
    nir_builder b = *b_;
    nir_def *const job = FIELD(mali_fill_draw, job, 1), *const registers = FIELD(mali_fill_draw, registers, 1);
    nir_def *const indices = nir_iadd(&b, FIELD(mali_fill_draw, indices, 1), nir_ishl(&b, nir_u2u64(&b, s.start), FIELD(mali_fill_draw, index_shift, 1)));
    store(&b, job, pan_section_offset(MALLOC_VERTEX_JOB, PRIMITIVE) + 4, s.first);
    store(&b, job, pan_section_offset(MALLOC_VERTEX_JOB, PRIMITIVE) + 12, s.count);
    store(&b, job, pan_section_offset(MALLOC_VERTEX_JOB, INSTANCE_COUNT), s.instances);
    store(&b, job, pan_section_offset(MALLOC_VERTEX_JOB, INDICES), indices);
    nir_def *const indexed = nir_ine_imm(&b, FIELD(mali_fill_draw, index_shift, 1), 0);
    nir_def *const value[3] = {s.first, s.first_instance, nir_bcsel(&b, indexed, nir_imm_int(&b, (int)MALI_ALL_VERTICES), s.count)};
    for (unsigned i = 0; i < 3; i++) store_register(&b, registers, load(&b, at, offsetof(struct mali_fill_draw, place) + 4 * i, 1, 32), value[i]);

    nir_def *const buffers = FIELD(mali_fill_draw, buffers, 1), *const list = FIELD(mali_fill_draw, instanced, 1);
    nir_variable *const i = number(&b, "i", nir_imm_int(&b, 0));
    nir_loop *loop = nir_push_loop(&b);
    nir_break_if(&b, nir_uge(&b, nir_load_var(&b, i), buffers));
    {
        nir_def *const at = nir_iadd(&b, list, nir_u2u64(&b, nir_imul_imm(&b, nir_load_var(&b, i), sizeof(struct mali_fill_buffer))));
        nir_def *const bytes = FIELD(mali_fill_buffer, bytes, 1), *const descriptor = FIELD(mali_fill_buffer, descriptor, 1);
        nir_def *const skip = nir_umul_2x32_64(&b, s.first_instance, FIELD(mali_fill_buffer, stride, 1)), *const inside = nir_ult(&b, skip, nir_u2u64(&b, bytes));
        nir_def *const left = nir_bcsel(&b, nir_ieq_imm(&b, bytes, ~0u), bytes, nir_bcsel(&b, inside, nir_isub(&b, bytes, nir_u2u32(&b, skip)), nir_imm_int(&b, 0)));
        store(&b, descriptor, 4, left);
        store(&b, descriptor, 8, nir_bcsel(&b, nir_ieq_imm(&b, left, 0), nir_imm_int64(&b, 0), nir_iadd(&b, FIELD(mali_fill_buffer, address, 1), skip)));
        MOVE(&b, i, 1);
    }
    nir_pop_loop(&b, loop);
    nir_def *const some = nir_iand(&b, nir_ine_imm(&b, s.count, 0), nir_ine_imm(&b, s.instances, 0));
    nir_def *const header = nir_bcsel(&b, some, FIELD(mali_fill_draw, header, 1), FIELD(mali_fill_draw, nothing, 1));
    store(&b, job, 16, nir_bcsel(&b, wrong, nir_iand_imm(&b, header, ~0xffu), header)); /* without a type the GPU stops with an error */
    *b_ = b;
}

nir_shader *mali_helper_draw(const void *parameter) {
    nir_builder b = begin("fill draws");
    nir_def *const at = nir_iadd(&b, slot_0(&b), nir_u2u64(&b, nir_imul_imm(&b, nir_channel(&b, nir_load_workgroup_id(&b), 0), sizeof(struct mali_fill_draw))));
    nir_push_if(&b, nir_ine_imm(&b, FIELD(mali_fill_draw, job, 1), 0)); /* 0: outside of the picture */
    fill_draw(&b, at, arguments(&b, FIELD(mali_fill_draw, arguments, 1), nir_ine_imm(&b, FIELD(mali_fill_draw, index_shift, 1), 0)), nir_imm_false(&b));
    nir_pop_if(&b, NULL);
    return b.shader;
}

/* ---- triangles as lines ---- */

#define RESTART 0xffffffffu
/* Index 'p'. Without indices the hardware adds the first vertex to it, as it does to an index */
static nir_def *index_at(nir_builder *b, nir_def *from, nir_def *bits, nir_def *p) {
    nir_def *const at = nir_u2u64(b, p);
    nir_push_if(b, nir_ieq_imm(b, bits, 0));
    nir_def *const plain = nir_iadd_imm(b, p, 0);
    nir_push_else(b, NULL);
    nir_push_if(b, nir_ieq_imm(b, bits, 16));
    nir_def *half = nir_u2u32(b, nir_load_global(b, 1, 16, nir_iadd(b, from, nir_ishl_imm(b, at, 1)), .align_mul = 2));
    half = nir_bcsel(b, nir_ieq_imm(b, half, 0xffff), nir_imm_int(b, RESTART), half);
    nir_push_else(b, NULL);
    nir_def *const word = nir_load_global(b, 1, 32, nir_iadd(b, from, nir_ishl_imm(b, at, 2)), .align_mul = 4);
    nir_pop_if(b, NULL);
    nir_def *const read = nir_if_phi(b, half, word);
    nir_pop_if(b, NULL);
    return nir_if_phi(b, plain, read);
}
static void store_edges(nir_builder *b, nir_def *to, nir_def *slot, nir_def *x, nir_def *y, nir_def *z) {
    nir_def *const at = nir_iadd(b, to, nir_umul_2x32_64(b, slot, nir_imm_int(b, 24)));
    store(b, at, 0, nir_vec3(b, x, y, y)), store(b, at, 12, nir_vec3(b, z, z, x));
}

/* ---- the vertices that a draw has ---- */

static nir_shader *drawn(bool mark) {
    nir_builder b = begin(mark ? "note vertices" : "no vertices yet");
    b.shader->info.workgroup_size[0] = 64;
    nir_def *const at = slot_0(&b), *const me = nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0), *const table = FIELD(mali_drawn, table, 1);
    if (!mark) {
        store(&b, nir_iadd(&b, table, nir_ishl_imm(&b, nir_u2u64(&b, me), 4)), 0, nir_imm_zero(&b, 4, 32));
        return b.shader;
    }
    nir_def *const bits = FIELD(mali_drawn, bits, 1), *const shift = FIELD(mali_drawn, shift, 1), *const most = FIELD(mali_drawn, count, 1), *const words = FIELD(mali_drawn, arguments, 1), *const zero = nir_imm_int(&b, 0);
    nir_push_if(&b, nir_ine_imm(&b, words, 0));
    const struct sizes s = arguments(&b, words, nir_ine_imm(&b, FIELD(mali_drawn, indexed, 1), 0));
    nir_def *const less = nir_umin(&b, s.count, nir_usub_sat(&b, most, s.start));
    nir_pop_if(&b, NULL);
    nir_def *const count = nir_if_phi(&b, less, most), *const start = nir_if_phi(&b, s.start, zero);
    nir_push_if(&b, nir_ult(&b, me, count));
    nir_def *const index = index_at(&b, FIELD(mali_drawn, from, 1), bits, nir_iadd(&b, me, start)), *const key = nir_iadd_imm(&b, index, 1); /* 0 for a restart */
    nir_def *const last = nir_ushr(&b, nir_imm_int(&b, -1), shift);
    nir_push_if(&b, nir_ine_imm(&b, key, 0));
    nir_variable *const place = number(&b, "place", nir_ushr(&b, nir_imul_imm(&b, index, MALI_DRAWN_FACTOR), shift));
    nir_loop *loop = nir_push_loop(&b);
    nir_def *const word = nir_iadd(&b, table, nir_ishl_imm(&b, nir_u2u64(&b, nir_load_var(&b, place)), 2));
    nir_def *const was = nir_global_atomic_swap(&b, 32, word, zero, key, .atomic_op = nir_atomic_op_cmpxchg);
    nir_break_if(&b, nir_ior(&b, nir_ieq_imm(&b, was, 0), nir_ieq(&b, was, key)));
    set(&b, place, nir_iand(&b, nir_iadd_imm(&b, nir_load_var(&b, place), 1), last));
    nir_pop_loop(&b, loop);
    nir_pop_if(&b, NULL);
    nir_pop_if(&b, NULL);
    return b.shader;
}

nir_shader *mali_helper_edges(const void *parameter) {
    const enum mali_edges kind = *(const uint32_t *)parameter;
    if (kind == MALI_DRAWN_CLEAR || kind == MALI_DRAWN_MARK) return drawn(kind == MALI_DRAWN_MARK);
    nir_builder b = begin("edges");
    const bool alone = kind == MALI_EDGES_BEFORE || kind == MALI_EDGES_INDIRECT;
    if (!alone) b.shader->info.workgroup_size[0] = 64;
    nir_def *const at = slot_0(&b), *const zero = nir_imm_int(&b, 0), *const restart = nir_imm_int(&b, RESTART);
    nir_def *from = FIELD(mali_fill_edges, from, 1), *const to = FIELD(mali_fill_edges, to, 1), *const restarts = FIELD(mali_fill_edges, restarts, 1);
    nir_def *const bits = FIELD(mali_fill_edges, bits, 1), *const strip = nir_ine_imm(&b, FIELD(mali_fill_edges, strip, 1), 0), *count = FIELD(mali_fill_edges, count, 1);
    nir_def *const me = alone ? zero : nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0);
    nir_def *const blocks = nir_udiv_imm(&b, nir_iadd_imm(&b, count, MALI_EDGE_BLOCK - 1), MALI_EDGE_BLOCK);
#define V(x) nir_load_var(&b, x)
#define WORD(base, i) nir_iadd(&b, base, nir_ishl_imm(&b, nir_u2u64(&b, i), 2))
    switch (kind) {
    case MALI_EDGES_SIMPLE: {
        nir_def *const threads = nir_bcsel(&b, strip, nir_iadd_imm(&b, count, -2), nir_udiv_imm(&b, nir_iadd_imm(&b, count, 2), 3)), *v[3];
        nir_push_if(&b, nir_ult(&b, me, threads));
        nir_def *const p = nir_bcsel(&b, strip, me, nir_imul_imm(&b, me, 3)), *const whole = nir_ult(&b, nir_iadd_imm(&b, p, 2), count);
        nir_push_if(&b, whole);
        nir_def *cut = nir_imm_false(&b), *w[3];
        for (unsigned i = 0; i < 3; i++) v[i] = index_at(&b, from, bits, nir_iadd_imm(&b, p, i)), cut = nir_ior(&b, cut, nir_ieq_imm(&b, v[i], RESTART));
        for (unsigned i = 0; i < 3; i++) w[i] = nir_bcsel(&b, cut, restart, v[i]);
        store_edges(&b, to, me, w[0], w[1], w[2]);
        nir_push_else(&b, NULL);
        store_edges(&b, to, me, restart, restart, restart);
        nir_pop_if(&b, NULL);
        nir_pop_if(&b, NULL);
        break;
    }
    case MALI_EDGES_RESTARTS: case MALI_EDGES_LIST: {
        const bool list = kind == MALI_EDGES_LIST;
        nir_def *const block = list ? nir_udiv_imm(&b, me, MALI_EDGE_BLOCK / 3) : me, *const begins = nir_imul_imm(&b, block, MALI_EDGE_BLOCK), *const mine = nir_imul_imm(&b, me, 3);
        nir_def *const end = list ? mine : nir_umin(&b, nir_iadd_imm(&b, begins, MALI_EDGE_BLOCK), count);
        nir_push_if(&b, list ? nir_ult(&b, mine, count) : nir_ult(&b, me, blocks));
        nir_variable *const last = number(&b, "last", list ? load(&b, WORD(restarts, block), 0, 1, 32) : zero), *const q = number(&b, "q", begins);
        nir_loop *loop = nir_push_loop(&b);
        nir_break_if(&b, nir_uge(&b, V(q), end));
        nir_def *const cut = nir_ieq_imm(&b, index_at(&b, from, bits, V(q)), RESTART);
        MOVE(&b, q, 1);
        set(&b, last, nir_bcsel(&b, cut, V(q), V(last)));
        nir_pop_loop(&b, loop);
        if (!list) store(&b, WORD(restarts, me), 0, V(last));
        else {
            nir_variable *const ends = number(&b, "ends", zero); /* the triangle's last index, which is never 0 */
            for (unsigned i = 0; i < 3; i++) {
                nir_def *const p = nir_iadd_imm(&b, mine, i);
                nir_push_if(&b, nir_ult(&b, p, count));
                nir_def *const cut = nir_ieq_imm(&b, index_at(&b, from, bits, p), RESTART);
                nir_def *const third = nir_ieq_imm(&b, nir_umod_imm(&b, nir_isub(&b, p, V(last)), 3), 2);
                set(&b, ends, nir_bcsel(&b, nir_iand(&b, third, nir_inot(&b, cut)), p, V(ends)));
                set(&b, last, nir_bcsel(&b, cut, nir_iadd_imm(&b, p, 1), V(last)));
                nir_pop_if(&b, NULL);
            }
            nir_push_if(&b, nir_ine_imm(&b, V(ends), 0));
            nir_def *v[3];
            for (unsigned i = 0; i < 3; i++) v[i] = index_at(&b, from, bits, nir_iadd_imm(&b, V(ends), (int)i - 2));
            store_edges(&b, to, me, v[0], v[1], v[2]);
            nir_push_else(&b, NULL);
            store_edges(&b, to, me, restart, restart, restart);
            nir_pop_if(&b, NULL);
        }
        nir_pop_if(&b, NULL);
        break;
    }
    case MALI_EDGES_BEFORE: {
        nir_variable *const last = number(&b, "last", zero), *const i = number(&b, "i", zero);
        nir_loop *loop = nir_push_loop(&b);
        nir_break_if(&b, nir_uge(&b, V(i), blocks));
        nir_def *const word = WORD(restarts, V(i)), *const own = load(&b, word, 0, 1, 32);
        store(&b, word, 0, V(last));
        set(&b, last, nir_bcsel(&b, nir_ieq_imm(&b, own, 0), V(last), own));
        MOVE(&b, i, 1);
        nir_pop_loop(&b, loop);
        break;
    }
    default: {
        nir_push_if(&b, nir_ine_imm(&b, FIELD(mali_fill_draw, job, 1), 0));
        nir_def *const indexed = nir_ine_imm(&b, bits, 0), *const most = FIELD(mali_fill_edges, most, 1);
        struct sizes s = arguments(&b, FIELD(mali_fill_draw, arguments, 1), indexed);
        from = nir_iadd(&b, from, nir_imul(&b, nir_u2u64(&b, s.start), nir_u2u64(&b, nir_ushr_imm(&b, bits, 3))));
        /* past the end of the index buffer there is nothing. Without one, 'most' is only our own limit */
        count = nir_umin(&b, s.count, nir_usub_sat(&b, most, s.start));
        nir_def *const wrong = nir_iand(&b, nir_inot(&b, indexed), nir_ult(&b, most, s.count));
        nir_variable *const p = number(&b, "p", zero), *const run = number(&b, "run", zero), *const made = number(&b, "made", zero), *const x = number(&b, "x", zero), *const y = number(&b, "y", zero);
        nir_loop *loop = nir_push_loop(&b);
        nir_break_if(&b, nir_uge(&b, V(p), count));
        nir_def *const v = index_at(&b, from, bits, V(p));
        set(&b, run, nir_bcsel(&b, nir_iand(&b, indexed, nir_ieq_imm(&b, v, RESTART)), zero, nir_iadd_imm(&b, V(run), 1)));
        nir_def *const full = nir_uge_imm(&b, V(run), 3);
        nir_push_if(&b, full);
        store_edges(&b, to, V(made), V(x), V(y), v);
        MOVE(&b, made, 1);
        set(&b, run, nir_bcsel(&b, strip, nir_imm_int(&b, 2), zero));
        nir_pop_if(&b, NULL);
        set(&b, x, V(y)), set(&b, y, v);
        MOVE(&b, p, 1);
        nir_pop_loop(&b, loop);
        s.count = nir_imul_imm(&b, V(made), 6), s.start = zero;
        fill_draw(&b, at, s, wrong);
        nir_pop_if(&b, NULL);
    }
    }
    return b.shader;
}

nir_shader *mali_helper_sum(const void *parameter) {
    nir_builder b = begin("add up samples");
    nir_def *const me = nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0);
    nir_def *const at = nir_iadd(&b, slot_0(&b), nir_imul_imm(&b, nir_u2u64(&b, me), sizeof(struct mali_sum)));
    nir_def *const to = FIELD(mali_sum, to, 1), *const cores = FIELD(mali_sum, cores, 1), *const count = FIELD(mali_sum, count, 1), *const add = FIELD(mali_sum, add, 1);
    nir_push_if(&b, nir_ine_imm(&b, count, 0));
    nir_variable *const all = nir_local_variable_create(b.impl, glsl_uint64_t_type(), "all"), *const n = nir_local_variable_create(b.impl, glsl_uint_type(), "n");
    nir_variable *const core = nir_local_variable_create(b.impl, glsl_uint_type(), "core");
    nir_store_var(&b, all, nir_imm_int64(&b, 0), 1), nir_store_var(&b, n, nir_imm_int(&b, 0), 1);
    nir_push_loop(&b);
    {
        nir_break_if(&b, nir_uge(&b, nir_load_var(&b, n), count));
        nir_def *const from = load(&b, nir_iadd(&b, at, nir_imul_imm(&b, nir_u2u64(&b, nir_load_var(&b, n)), sizeof(struct mali_sum))), offsetof(struct mali_sum, from), 1, 64);
        nir_store_var(&b, core, nir_imm_int(&b, 0), 1);
        nir_push_loop(&b);
        {
            nir_def *const c = nir_load_var(&b, core);
            nir_break_if(&b, nir_uge(&b, c, cores));
            nir_store_var(&b, all, nir_iadd(&b, nir_load_var(&b, all), load(&b, nir_iadd(&b, from, nir_ishl_imm(&b, nir_u2u64(&b, c), 3)), 0, 1, 64)), 1);
            nir_store_var(&b, core, nir_iadd_imm(&b, c, 1), 1);
        }
        nir_pop_loop(&b, NULL);
        nir_store_var(&b, n, nir_iadd_imm(&b, nir_load_var(&b, n), 1), 1);
    }
    nir_pop_loop(&b, NULL);
    nir_push_if(&b, nir_ine_imm(&b, add, 0));
    nir_store_var(&b, all, nir_iadd(&b, nir_load_var(&b, all), load(&b, to, 0, 1, 64)), 1);
    nir_pop_if(&b, NULL);
    store(&b, to, 0, nir_load_var(&b, all));
    nir_pop_if(&b, NULL);
    return b.shader;
}

nir_shader *mali_helper_copy(const void *parameter) {
    nir_builder b = begin("copy");
    nir_def *const at = slot_0(&b), *const place = nir_imul_imm(&b, nir_u2u64(&b, nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0)), 16);
    nir_def *const from = FIELD(mali_copy, from, 1), *const to = FIELD(mali_copy, to, 1);
    store(&b, nir_iadd(&b, to, place), 0, load(&b, nir_iadd(&b, from, place), 0, 4, 32));
    return b.shader;
}
