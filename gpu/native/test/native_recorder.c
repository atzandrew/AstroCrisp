/* SPDX-License-Identifier: MIT */
/* The recorder (../mali_recorder.c): dispatches as Metal has them, and the order between them. On the phone under Debian with the GPU; with NO_GPU=1 the job check looks
 * at the chains and native_on_cpu.h runs them, so the results are looked at in both.
 *
 * native_recorder [NAME...]: all, or the ones named. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "kernel.h"
#include "mali_builtin.h"
#include "mali_recorder.h"
#include "native_on_cpu.h"

#include "compiler/glsl_types.h"

static struct mali_gpu gpu;
static bool dry;
static int bad;
__attribute__((format(printf, 2, 3))) static void say(const char *how, const char *format, ...) {
    va_list list;
    printf("  %-6s ", how), va_start(list, format), vprintf(format, list), va_end(list), putchar('\n'), fflush(stdout);
}
__attribute__((noreturn)) static void gone(int line, const char *what) { say("WRONG", "line %d: %s", line, what), exit(1); }
#define NEED(x) ((x) ? (void)0 : gone(__LINE__, #x))

/* ---- memory ---- */

static struct mali_ptr memory(uint64_t bytes) { const struct mali_ptr at = gpu_memory(bytes, 0).at; NEED(at.gpu); return cpu_note(at, bytes); }

static unsigned plain = 0, code_flags = MEMORY_CODE, local_flags = MEMORY_GPU_ONLY, read_flags = MEMORY_READ;
static struct mali_pool pool = {cpu_block_of, &plain}, code = {cpu_block_of, &code_flags}, local = {cpu_block_of, &local_flags}, descriptors = {cpu_block_of, &read_flags};
static struct mali_tables tables;

/* ---- kernels ---- */

static nir_builder kernel(const char *name, bool any_size) {
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, mf_nir_options(NULL), "%s", name);
    b.shader->info.workgroup_size_variable = any_size;
    if (!any_size) b.shader->info.workgroup_size[0] = b.shader->info.workgroup_size[1] = b.shader->info.workgroup_size[2] = 1;
    return b;
}
static nir_def *buffer(nir_builder *b, unsigned n) { return nir_load_push_constant(b, 1, 64, nir_imm_int(b, 0), .base = 8 * n, .range = 8); }
static nir_def *word_of(nir_builder *b, nir_def *at, nir_def *i) { return nir_iadd(b, at, nir_ishl_imm(b, nir_u2u64(b, i), 2)); }
static nir_def *get(nir_builder *b, nir_def *at, unsigned n) { return nir_load_global(b, n, 32, at, .align_mul = 4); }
static void put(nir_builder *b, nir_def *at, nir_def *v) { nir_store_global(b, v, at, .align_mul = 4); }

/* 'nir' is gone afterwards */
static struct mali_program program(nir_shader *nir) {
    struct mali_function *const f = calloc(1, sizeof(*f));
    struct mali_program p;
    char err[400];
    nir_shader *const kept = cpu_keep(nir);
    if (!mali_builtin_compile(nir, f, err, sizeof(err))) { say("WRONG", "%s", err); exit(1); }
    NEED(mali_program_make(&p, f, &code, &descriptors));
    return cpu_add(&p, kept), p;
}

enum { THREADS = 1 << 16 };
static struct mali_ptr out, in;
static uint32_t words[MALI_WORDS + 1];
static struct mali_program mark, step, team, team_own, dispatch_helper;

static void start(void) {
    if (!gpu_open(&gpu)) { say("WRONG", "no GPU"); exit(1); }
    cpu_gpu = gpu;
    NEED(mali_tables_make(&tables, &descriptors, gpu_memory(32 * 4096, MEMORY_READ).at, 4096, gpu_memory(32 * 64, MEMORY_READ).at, 64));
    out = memory(THREADS * 32), in = memory(1 << 20);

    /* each thread: one more in its own place of buffer 0, and what it knows about itself. Buffer 1: width and height of the grid */
    nir_builder b = kernel("mark", true);
    nir_def *id = nir_load_global_invocation_id(&b, 32), *size = get(&b, buffer(&b, 1), 2);
    nir_def *i = nir_iadd(&b, nir_channel(&b, id, 0), nir_imul(&b, nir_channel(&b, size, 0), nir_iadd(&b, nir_channel(&b, id, 1), nir_imul(&b, nir_channel(&b, size, 1), nir_channel(&b, id, 2)))));
    nir_def *const at = nir_iadd(&b, buffer(&b, 0), nir_ishl_imm(&b, nir_u2u64(&b, i), 5)), *const ten = nir_imm_ivec3(&b, 0, 10, 20);
    nir_def *const all[4] = {nir_load_workgroup_id(&b), nir_load_local_invocation_id(&b), nir_load_workgroup_size(&b), nir_load_num_workgroups(&b)};
    nir_global_atomic(&b, 32, at, nir_imm_int(&b, 1), .atomic_op = nir_atomic_op_iadd);
    for (unsigned k = 0; k < 4; k++) {
        nir_def *const v = nir_ishl(&b, nir_u2u32(&b, all[k]), ten);
        put(&b, nir_iadd_imm(&b, at, 4 + 4 * k), nir_ior(&b, nir_channel(&b, v, 0), nir_ior(&b, nir_channel(&b, v, 1), nir_channel(&b, v, 2))));
    }
    mark = program(b.shader);

    /* x = 3 x + buffer 1: only right in the right order */
    b = kernel("step", true);
    nir_def *const mine = word_of(&b, buffer(&b, 0), nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0));
    put(&b, mine, nir_iadd(&b, nir_imul_imm(&b, get(&b, mine, 1), 3), get(&b, buffer(&b, 1), 1)));
    step = program(b.shader);

    /* threads of a group give each other numbers through two threadgroup arguments, the second time with variables of the kernel's own before them */
    for (unsigned own = 0; own < 2; own++) {
        b = kernel("team", true);
        b.shader->info.shared_size = own ? 48 : 0;
        nir_def *const g = nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0), *const l = nir_channel(&b, nir_load_local_invocation_id(&b), 0);
        nir_def *const n = nir_channel(&b, nir_load_workgroup_size(&b), 0), *const next = nir_umod(&b, nir_iadd_imm(&b, l, 1), n);
        nir_def *arg[2], *const seed = get(&b, buffer(&b, 1), 1);
        for (unsigned k = 0; k < 2; k++) arg[k] = nir_load_ubo(&b, 1, 32, nir_imm_int(&b, MF_AIR_IB_PARAM_UBO), nir_imm_int(&b, MF_AIR_TG_PARAM_OFF + 4 * (k ? 5 : 0)), .align_mul = 4, .range = ~0u);
        if (own) nir_store_shared(&b, nir_iadd(&b, l, seed), nir_ishl_imm(&b, nir_umin(&b, l, nir_imm_int(&b, 11)), 2), .align_mul = 4);
        for (unsigned k = 0; k < 2; k++) nir_store_shared(&b, nir_iadd(&b, nir_imul_imm(&b, g, 2 + k), seed), nir_iadd(&b, arg[k], nir_ishl_imm(&b, l, 2)), .align_mul = 4);
        nir_barrier(&b, .execution_scope = SCOPE_WORKGROUP, .memory_scope = SCOPE_WORKGROUP, .memory_semantics = NIR_MEMORY_ACQ_REL, .memory_modes = nir_var_mem_shared);
        nir_def *sum = nir_imm_int(&b, 0);
        for (unsigned k = 0; k < 2; k++) sum = nir_iadd(&b, sum, nir_load_shared(&b, 1, 32, nir_iadd(&b, arg[k], nir_ishl_imm(&b, next, 2)), .align_mul = 4));
        put(&b, word_of(&b, buffer(&b, 0), g), sum);
        if (!own && !b.shader->info.shared_size) b.shader->info.shared_size = 16; /* so that the compiler knows that there is some */
        *(own ? &team_own : &team) = program(b.shader);
        ((struct mali_function *)(own ? &team_own : &team)->function)->threadgroup_bytes = own ? 48 : 0;
    }
    dispatch_helper = program(mali_helper_dispatch(NULL));
}

/* ---- running ---- */

static struct mali_recorder rec;
static void fresh(bool concurrent) {
    rec = (struct mali_recorder){.chain = {.gpu = &gpu, .pool = &pool, .descriptors = &descriptors, .local = &local}, .number = 1, .number_end = MALI_NUMBERS + 1, .concurrent = concurrent};
}
/* NULL or what went wrong. 'chains' run one after the other */
static const char *go_chain(uint64_t first) {
    const char *const fault = first ? gpu_run(&(struct mali_work){.first = first}, 10000) : NULL;
    return fault || !dry || !first ? fault : cpu_run(first, NULL);
}
static const char *go(void) { return rec.failed ? "no memory" : rec.full ? "full" : go_chain(rec.chain.first); }
static void bind(unsigned slot, uint64_t gpu_) { memcpy(&words[MALI_WORD_BUFFER + 2 * slot], &gpu_, 8); }
/* 'seed' goes into a place of its own, since the jobs only run later */
static uint64_t number(uint32_t n) {
    const struct mali_ptr at = mali_take(&descriptors, 16, 16);
    NEED(at.gpu);
    return *(uint32_t *)at.cpu = n, at.gpu;
}
static void result(bool good, const char *fault, const char *what) {
    if (!good || fault) bad = 1;
    say(!good || fault ? "WRONG" : dry ? "cpu" : "ok", "%s%s%s", what, fault ? ": " : "", fault ? fault : "");
}
static bool record(const struct mali_program *p, struct mali_compute d) {
    d.program = p, d.tables = &tables, d.words = words, d.helper = &dispatch_helper, d.own_bytes = p->function->threadgroup_bytes;
    return mali_record_compute(&rec, &d);
}

/* ---- the cases ---- */

static uint32_t pack(uint32_t x, uint32_t y, uint32_t z) { return x | y << 10 | z << 20; }
/* NULL, or the first thread that is wrong */
static const char *marks(const uint32_t grid[3], const uint32_t group[3], unsigned rounds) {
    static char text[200];
    const uint32_t (*o)[8] = out.cpu;
    uint32_t n[3];
    for (unsigned i = 0; i < 3; i++) n[i] = DIV_ROUND_UP(grid[i], group[i]);
    const uint64_t threads = (uint64_t)grid[0] * grid[1] * grid[2];
    for (uint32_t i = 0; i < THREADS; i++) {
        const uint32_t at[3] = {i % grid[0], i / grid[0] % grid[1], i / grid[0] / grid[1]};
        uint32_t want[5] = {0}, g[3], l[3], s[3];
        if (i < threads) {
            for (unsigned k = 0; k < 3; k++) g[k] = at[k] / group[k], l[k] = at[k] % group[k], s[k] = MIN2(group[k], grid[k] - g[k] * group[k]);
            want[0] = rounds, want[1] = pack(g[0], g[1], g[2]), want[2] = pack(l[0], l[1], l[2]), want[3] = pack(s[0], s[1], s[2]), want[4] = pack(n[0], n[1], n[2]);
        }
        if (!memcmp(want, o[i], 20)) continue;
        snprintf(text, sizeof(text), "thread %u, %u, %u: %u times, group %#x, place %#x, size %#x, groups %#x; should be %u, %#x, %#x, %#x, %#x", at[0], at[1], at[2], o[i][0], o[i][1], o[i][2], o[i][3], o[i][4],
                 want[0], want[1], want[2], want[3], want[4]);
        return text;
    }
    return NULL;
}
static uint64_t shape(const uint32_t grid[3]) {
    const struct mali_ptr at = mali_take(&descriptors, 16, 16);
    return memcpy(at.cpu, grid, 8), at.gpu;
}
static void c_grids(void) {
    static const struct { uint32_t grid[3], group[3]; const char *what; } G[] = {
        {{256, 1, 1}, {64, 1, 1}, "even"}, {{32, 32, 8}, {8, 4, 2}, "even in three axes"}, {{250, 1, 1}, {64, 1, 1}, "uneven in x"}, {{64, 30, 1}, {8, 8, 1}, "uneven in y"}, {{16, 16, 7}, {4, 4, 4}, "uneven in z"},
        {{61, 45, 1}, {8, 8, 1}, "uneven in x and y"}, {{30, 8, 9}, {8, 4, 4}, "uneven in x and z"}, {{8, 13, 9}, {8, 4, 4}, "uneven in y and z"}, {{29, 23, 11}, {8, 8, 4}, "uneven in all three"},
        {{3, 1, 1}, {64, 1, 1}, "smaller than a group"}, {{5, 3, 2}, {16, 8, 4}, "smaller than a group in all three"}, {{100, 3, 1}, {16, 8, 1}, "smaller than a group in y, uneven in x"},
        {{1, 1, 1}, {1, 1, 1}, "one thread"}, {{1, 1, 1}, {8, 8, 8}, "one thread in a large group"}, {{1023, 1, 1}, {512, 1, 1}, "the largest groups, uneven"}, {{1, 700, 1}, {1, 3, 1}, "only along y"},
    };
    for (unsigned c = 0; c < ARRAY_SIZE(G); c++) {
        char what[160];
        memset(out.cpu, 0, THREADS * 32), fresh(false);
        bind(0, out.gpu), bind(1, shape(G[c].grid));
        NEED(record(&mark, (struct mali_compute){.grid = G[c].grid, .group = {G[c].group[0], G[c].group[1], G[c].group[2]}}));
        const unsigned jobs = rec.number - 1;
        const char *fault = go();
        if (!fault) fault = marks(G[c].grid, G[c].group, 1);
        snprintf(what, sizeof(what), "a grid of %u x %u x %u in groups of %u x %u x %u, %s, %u jobs", G[c].grid[0], G[c].grid[1], G[c].grid[2], G[c].group[0], G[c].group[1], G[c].group[2], G[c].what, jobs);
        result(true, fault, what);
    }
    for (unsigned axis = 0; axis < 3; axis++) { /* 0 threads */
        uint32_t grid[3] = {4, 4, 4};
        grid[axis] = 0, fresh(false);
        NEED(record(&mark, (struct mali_compute){.grid = grid, .group = {4, 4, 4}}));
        if (rec.chain.first) result(false, NULL, "a grid with 0 threads has jobs");
    }
}

/* Numbers that went through 'steps' steps with 1, 2, 3...: the result, if all were in order */
static uint32_t stepped(uint32_t x, unsigned steps) { for (unsigned i = 1; i <= steps; i++) x = 3 * x + i; return x; }
static const char *numbers(unsigned n, unsigned total, unsigned steps) {
    static char text[120];
    const uint32_t *const o = out.cpu;
    for (unsigned i = 0; i < total; i++) {
        const uint32_t want = i < n ? stepped(i, steps) : i;
        if (o[i] != want) return snprintf(text, sizeof(text), "number %u is %u and should be %u", i, o[i], want), text;
    }
    return NULL;
}
static void counted(void) { for (unsigned i = 0; i < 65536; i++) ((uint32_t *)out.cpu)[i] = i; }
static void c_order(void) {
    enum { STEPS = 20, N = 1000 };
    bind(0, out.gpu);
    for (unsigned uneven = 0; uneven < 2; uneven++) { /* whatever comes after an uneven grid waits for all of its jobs */
        const uint32_t grid[3] = {uneven ? N : 1024, 1, 1};
        counted(), fresh(false);
        for (unsigned i = 1; i <= STEPS; i++) bind(1, number(i)), NEED(record(&step, (struct mali_compute){.grid = grid, .group = {64, 1, 1}}));
        const char *fault = go();
        result(true, fault ? fault : numbers(grid[0], 4096, STEPS), uneven ? "20 dependent dispatches of an uneven grid, serial" : "20 dependent dispatches, serial");
    }
    counted(), fresh(true);
    for (unsigned i = 1; i <= STEPS; i++) {
        bind(1, number(i));
        for (unsigned part = 0; part < 7; part++) {
            const uint32_t grid[3] = {100, 1, 1};
            bind(0, out.gpu + 400 * part), NEED(record(&step, (struct mali_compute){.grid = grid, .group = {64, 1, 1}}));
        }
        mali_recorder_barrier(&rec), mali_recorder_barrier(&rec);
    }
    const unsigned all = rec.number;
    const char *fault = go();
    result(all < STEPS * 7 * 2 * 2 + 1, fault ? fault : numbers(700, 4096, STEPS), "20 times 7 uneven dispatches side by side, barriers between");

    bind(0, out.gpu), counted(), fresh(true); /* one that can go wrong: without barriers the order is open */
    for (unsigned i = 1; i <= STEPS; i++) bind(1, number(i)), NEED(record(&step, (struct mali_compute){.groups = {16, 1, 1}, .group = {64, 1, 1}}));
    fault = go();
    const bool other = !fault && numbers(1024, 4096, STEPS);
    if (dry && !other) bad = 1;
    say(dry && !other ? "WRONG" : "info", "the same without barriers: %s", fault ? fault : other ? "in another order, as it may be" : "in order by chance");
}

static void c_indirect(void) {
    static const uint32_t G[][3] = {{1, 1, 1}, {37, 1, 1}, {1, 50, 1}, {1, 1, 90}, {3, 5, 7}, {0, 4, 4}, {4, 0, 4}, {4, 4, 0}, {700, 2, 1}, {2, 300, 3}, {1, 2, 500}};
    const uint32_t group[3] = {4, 2, 2};
    for (unsigned c = 0; c < ARRAY_SIZE(G); c++) {
        char what[120];
        uint32_t grid[3], *const args = (uint32_t *)in.cpu + 16 * c;
        for (unsigned i = 0; i < 3; i++) grid[i] = G[c][i] * group[i];
        memcpy(args, G[c], 12), memset(out.cpu, 0, THREADS * 32), fresh(false);
        bind(0, out.gpu), bind(1, shape(grid));
        for (unsigned round = 0; round < 2; round++) NEED(record(&mark, (struct mali_compute){.indirect = in.gpu + 64 * c, .group = {group[0], group[1], group[2]}}));
        const uint32_t *const filled = rec.chain.last;
        const char *fault = go();
        const bool none = !grid[0] || !grid[1] || !grid[2];
        if (!fault) fault = marks(none ? (const uint32_t[3]){1, 1, 0} : grid, group, 2);
        if (!none) { /* the helper cuts it into tasks as the CPU does */
            fresh(false), NEED(record(&mark, (struct mali_compute){.groups = {G[c][0], G[c][1], G[c][2]}, .group = {group[0], group[1], group[2]}}));
            if (!fault && filled[9] != rec.chain.last[9]) fault = "other tasks than the CPU would make";
        }
        snprintf(what, sizeof(what), "two dispatches that find %u x %u x %u groups in memory", G[c][0], G[c][1], G[c][2]);
        result(true, fault, what);
    }
    /* their sizes come from a dispatch before, which "step" makes: 3 * 10 + 4 = 34 */
    for (unsigned concurrent = 0; concurrent < 2; concurrent++) {
        uint32_t *const args = (uint32_t *)in.cpu + 1024, grid[3] = {34 * 4, 2, 2};
        args[0] = 10, args[1] = args[2] = 1, memset(out.cpu, 0, THREADS * 32), fresh(concurrent);
        bind(0, in.gpu + 4096), bind(1, number(4)), NEED(record(&step, (struct mali_compute){.groups = {1, 1, 1}, .group = {1, 1, 1}}));
        if (concurrent) mali_recorder_barrier(&rec);
        bind(0, out.gpu), bind(1, shape(grid)), NEED(record(&mark, (struct mali_compute){.indirect = in.gpu + 4096, .group = {4, 2, 2}}));
        const char *const fault = go();
        result(true, fault ? fault : marks(grid, group, 1), concurrent ? "a size that an earlier dispatch makes, with a barrier" : "a size that an earlier dispatch makes, serial");
    }
}

/* Groups that are too large for the GPU need the function in its other form. Each job of an uneven dispatch decides for itself. Two functions stand for the forms */
static void c_large(void) {
    static const uint32_t GRID[][3] = {{256, 4, 1}, {100, 2, 1}, {130, 3, 1}, {20, 1, 1}};
    for (unsigned c = 0; c < ARRAY_SIZE(GRID); c++) {
        memset(out.cpu, 0, THREADS * 32), fresh(false), bind(0, out.gpu), bind(1, shape(GRID[c]));
        NEED(record(&mark, (struct mali_compute){.combined = &step, .plain_threads = 48, .grid = GRID[c], .group = {32, 2, 1}}));
        unsigned jobs[2] = {0};
        const char *fault = NULL;
        for (uint64_t at = rec.chain.first; at;) {
            const void *const job = cpu_at(at, 128);
            pan_unpack((const struct mali_job_header_packed *)job, JOB_HEADER, h);
            pan_section_unpack((const struct mali_compute_job_packed *)job, COMPUTE_JOB, PAYLOAD, p);
            const bool large = p.workgroup_size_x * p.workgroup_size_y * p.workgroup_size_z > 48;
            if (h.type == MALI_JOB_TYPE_COMPUTE && p.compute.shader != (large ? &step : &mark)->descriptor) fault = "the wrong form of the function";
            jobs[large]++, at = h.next;
        }
        const char *const ran = go();
        char what[120];
        snprintf(what, sizeof(what), "%u x %u threads in groups of 32 x 2: %u jobs of the large form, %u of the plain one", GRID[c][0], GRID[c][1], jobs[1], jobs[0]);
        result(jobs[0] + jobs[1] > 0, fault ? fault : ran, what);
    }
    fresh(false), bind(0, out.gpu), bind(1, shape(GRID[0]));
    const bool taken = record(&mark, (struct mali_compute){.plain_threads = 48, .groups = {1, 1, 1}, .group = {64, 1, 1}});
    result(!taken && rec.failed, NULL, "a large group without that form is refused");
}

/* Threadgroup memory: of arguments, alone and behind the kernel's own, in jobs that run at the same time */
static void c_team(void) {
    static const uint32_t GROUP[] = {16, 64, 100, 256, 7};
    for (unsigned concurrent = 0; concurrent < 2; concurrent++) for (unsigned own = 0; own < 2; own++) {
        enum { EACH = 1000, PARTS = 40 };
        char what[160];
        static char text[100];
        memset(out.cpu, 0, EACH * PARTS * 4), fresh(concurrent);
        for (unsigned part = 0; part < PARTS; part++) {
            const uint32_t grid[3] = {EACH, 1, 1}, group = GROUP[part % ARRAY_SIZE(GROUP)];
            struct mali_compute d = {.grid = grid, .group = {group, 1, 1}};
            d.threadgroup[0] = 4 * group, d.threadgroup[5] = 4 * group; /* not a multiple of 16 with 7 */
            bind(0, out.gpu + 4 * EACH * part), bind(1, number(1000 * part));
            NEED(record(own ? &team_own : &team, d));
            if (concurrent && part % 15 == 14) mali_recorder_barrier(&rec);
        }
        const char *fault = go();
        for (unsigned i = 0; i < EACH * PARTS && !fault; i++) {
            const unsigned part = i / EACH, g = i % EACH, group = GROUP[part % ARRAY_SIZE(GROUP)], first = g / group * group, size = MIN2(group, EACH - first), next = first + (g - first + 1) % size;
            const uint32_t want = next * 5 + 2000 * part, is = ((uint32_t *)out.cpu)[i];
            if (is != want) snprintf(text, sizeof(text), "thread %u of dispatch %u got %u and should have %u", g, part, is, want), fault = text;
        }
        snprintf(what, sizeof(what), "%u uneven dispatches with threadgroup memory%s, %s: %llu KB for it", PARTS, own ? " behind the kernel's own" : "", concurrent ? "side by side" : "serial", (unsigned long long)rec.shared_bytes >> 10);
        if (!fault && !concurrent && rec.shared_bytes > 1 << 20) fault = "serial dispatches don't use it again";
        result(true, fault, what);
    }
}

/* Two encoders with numbers of their own become one chain */
static void c_join(void) {
    counted();
    struct mali_recorder part[4];
    for (unsigned k = 0; k < 4; k++) {
        fresh(true), rec.number = 1 + 100 * k, rec.number_end = 101 + 100 * k;
        for (unsigned i = 1; i <= 5 && k != 1; i++) { /* the middle one has nothing */
            bind(0, out.gpu + 1024 * k), bind(1, number(i));
            NEED(record(&step, (struct mali_compute){.groups = {2, 1, 1}, .group = {64, 1, 1}}));
            bind(0, out.gpu + 1024 * k + 512), NEED(record(&step, (struct mali_compute){.groups = {2, 1, 1}, .group = {64, 1, 1}}));
            mali_recorder_barrier(&rec);
        }
        part[k] = rec;
    }
    uint32_t jobs = part[0].chain.jobs;
    for (unsigned k = 1; k < 4; k++) jobs += part[k].chain.jobs, mali_recorder_join(&part[0], &part[k]);
    rec = part[0];
    const char *fault = go();
    if (!fault && (!jobs || rec.chain.jobs != jobs)) fault = "the number of jobs is not that of all";
    const uint32_t *const o = out.cpu;
    bool good = true;
    for (unsigned i = 0; i < 1024; i++) good &= o[i] == (i / 256 != 1 ? stepped(i, 5) : i);
    result(good, fault, "four recorders joined, the second one empty");
}

/* A chain goes on with larger stacks, and the jobs before keep theirs. The kernels don't use them, they only say so */
static void c_stacks(void) {
    static const uint32_t NEED_[] = {0, 128, 64, 4096, 1000, 0, 16384};
    struct mali_function f[ARRAY_SIZE(NEED_)];
    struct mali_program p[ARRAY_SIZE(NEED_)];
    bool good = true;
    counted(), fresh(false), bind(0, out.gpu);
    for (unsigned i = 0; i < ARRAY_SIZE(NEED_); i++) {
        f[i] = *step.function, f[i].info.tls_size = NEED_[i], NEED(mali_program_make(&p[i], &f[i], &code, &descriptors));
        cpu_add(&p[i], cpu_program[1].nir); /* "step" */
        bind(1, number(i + 1));
        NEED(mali_recorder_stack(&rec, NEED_[i]) && record(&p[i], (struct mali_compute){.groups = {16, 1, 1}, .group = {64, 1, 1}}));
    }
    uint64_t at = rec.chain.first, last = 0;
    for (unsigned i = 0; at; i++) {
        pan_section_unpack(cpu_at(at, 128), COMPUTE_JOB, PAYLOAD, c);
        pan_unpack((const struct mali_local_storage_packed *)cpu_at(c.compute.thread_storage, 32), LOCAL_STORAGE, l);
        const uint64_t stack = l.tls_base_pointer << 8, bytes = NEED_[i] ? 16ull << l.tls_size : 0;
        if (NEED_[i]) good &= bytes >= NEED_[i] && stack && (stack == last) == (i == 2 || i == 4), last = stack;
        else good &= !l.tls_size;
        pan_unpack((const struct mali_job_header_packed *)cpu_at(at, 32), JOB_HEADER, h);
        at = h.next;
    }
    const char *const fault = go();
    result(good, fault ? fault : numbers(1024, 4096, ARRAY_SIZE(NEED_)), "stacks that grow within a chain");
}

/* More dispatches than a chain has numbers */
static void c_many(void) {
    enum { MANY = 70000 };
    uint64_t chain[4];
    unsigned chains = 0;
    for (unsigned concurrent = 0; concurrent < 2; concurrent++) {
        struct timespec from, to;
        chains = 0;
        for (unsigned i = 0; i < 64; i++) ((uint32_t *)out.cpu)[i] = 0;
        fresh(concurrent), bind(1, number(1));
        clock_gettime(CLOCK_MONOTONIC, &from);
        for (unsigned i = 0; i < MANY; i++) { /* x = 3 x + 1 on 64 numbers in turn */
            bind(0, out.gpu + 4 * (i % 64));
            if (concurrent && i % 64 == 0) mali_recorder_barrier(&rec);
            const struct mali_compute d = {.groups = {1, 1, 1}, .group = {1, 1, 1}};
            if (!rec.full && record(&step, d)) continue;
            NEED(rec.full && !rec.failed && chains < 4);
            chain[chains++] = rec.chain.first, fresh(concurrent), NEED(record(&step, d));
        }
        clock_gettime(CLOCK_MONOTONIC, &to);
        NEED(chains < 4), chain[chains++] = rec.chain.first;
        const char *fault = NULL;
        for (unsigned i = 0; i < chains && !fault; i++) fault = go_chain(chain[i]);
        bool good = true;
        for (unsigned i = 0; i < 64; i++) {
            uint32_t want = 0;
            for (unsigned k = 0; k < MANY / 64 + (i < MANY % 64); k++) want = 3 * want + 1;
            good &= ((uint32_t *)out.cpu)[i] == want;
        }
        char what[160];
        snprintf(what, sizeof(what), "%u dispatches, %s: %u chains, %.0f ns to record one", MANY, concurrent ? "with a barrier after each 64" : "serial", chains,
                 ((double)(to.tv_sec - from.tv_sec) * 1e9 + (double)(to.tv_nsec - from.tv_nsec)) / MANY);
        result(good && chains > 1, fault, what);
    }
}

/* How long one chain can be. The jobs have no numbers and add one each. What comes after the first length that fails is not tried */
static void c_long(void) {
    static const uint32_t JOBS[] = {1000, 65536, 200000};
    const struct mali_ptr one = mali_take(&descriptors, 16, 16);
    static const uint32_t ONE[3] = {1, 1, 1};
    memcpy(one.cpu, ONE, 12);
    for (unsigned n = 0; n < ARRAY_SIZE(JOBS) && !bad; n++) {
        fresh(true), *(uint32_t *)out.cpu = 0, bind(0, out.gpu), bind(1, one.gpu);
        mali_words_grid(words, ONE, ONE, ONE);
        for (unsigned i = 0; i < JOBS[n]; i++) NEED(mali_dispatch(&rec.chain, &(struct mali_dispatch){.program = &mark, .tables = &tables, .words = words, .groups = {1, 1, 1}, .group = {1, 1, 1}}) == MALI_ADDED);
        const char *const fault = go();
        char what[100];
        snprintf(what, sizeof(what), "%u jobs in one chain: %u have run", JOBS[n], *(uint32_t *)out.cpu);
        result(*(uint32_t *)out.cpu == JOBS[n] && rec.chain.jobs == JOBS[n], fault, what);
    }
    /* and the recorder ends one by itself */
    fresh(true), rec.chain.jobs = MALI_CHAIN_JOBS - 1;
    const struct mali_compute d = {.groups = {1, 1, 1}, .group = {1, 1, 1}};
    const bool last = record(&mark, d), none = !record(&mark, d) && rec.full && !rec.failed;
    result(last && none, NULL, "the recorder says when a chain is long enough");
}

static const struct { const char *name; void (*run)(void); } ALL[] = {{"grids", c_grids}, {"order", c_order}, {"indirect", c_indirect}, {"large", c_large}, {"team", c_team}, {"join", c_join}, {"stacks", c_stacks}, {"many", c_many}, {"long", c_long}};
int main(int argc, char **argv) {
    dry = getenv("NO_GPU") != NULL;
    glsl_type_singleton_init_or_ref();
    int wrong = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(ALL); i++) {
        bool wanted = argc < 2;
        for (int k = 1; k < argc; k++) wanted |= !strcmp(argv[k], ALL[i].name);
        if (!wanted) continue;
        printf("%s\n", ALL[i].name), fflush(stdout);
        const pid_t pid = fork();
        if (!pid) { alarm(280), start(), ALL[i].run(), exit(bad); }
        int status;
        waitpid(pid, &status, 0);
        if (WIFSIGNALED(status)) printf("  WRONG  died of signal %d\n", WTERMSIG(status));
        wrong += status != 0;
    }
    printf("%d of the cases are wrong\n", wrong);
    return wrong != 0;
}
