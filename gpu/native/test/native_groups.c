/* SPDX-License-Identifier: MIT */
/* One compile of a kernel, then groups of every size from 1 thread to the most, on grids that don't end where a group does: places, sizes, numbers and
 * threadgroup memory have to be right for every thread (shaders/groups.ll). Also small groups of a kernel that allows 1,024, and barriers in loops and behind an `if`.
 *
 * native_groups FOLDER [NAME]: where groups.air is. STEP=n: every nth size. PLANT=1..4: a mistake of the test's own, which has to be found
 * native_groups -w FOLDER STEP: writes cases for ../cases_on_cpu instead, and what has to come out */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "kernel.h"
#include "mali_recorder.h"

#include "compiler/glsl_types.h"

enum kind { ALL, IF, LOOP, ENTER, SOME, MIDDLE, KINDS };
static const char *const NAME[KINDS] = {"groups", "groups_if", "groups_loop", "groups_enter", "groups_some", "groups_middle"};
enum { RECORD = 8, MOST = 1024 };

struct shape { uint32_t group[3], grid[3], stay, rounds, a, b; };
/* A group of n threads, as long, as square or as deep as it goes, and a grid that ends somewhere in the second or third group of each axis */
static struct shape shape(uint32_t n) {
    /* two more: 8 x 8 on a grid that ends in the middle both ways; and 1,024 with edges of 640, 320 and 200 threads, so for both programs */
    if (n == MOST + 1) return (struct shape){{8, 8, 1}, {37, 19, 1}, 9, 3, 256, 256};
    if (n == MOST + 2) return (struct shape){{32, 32, 1}, {84, 74, 1}, 150, 3, 4096, 4096};
    struct shape s = {.group = {n, 1, 1}, .stay = 1 + n * 5 / 8, .rounds = 1 + n % 4, .a = 4 * n + 16 * (n % 3), .b = 4 * n};
    if (n % 3) for (uint32_t d = 2; d * d <= n; d++) if (n % d == 0) s.group[0] = n / d, s.group[1] = d;
    if (n % 3 == 2) for (uint32_t d = 2; d * d <= s.group[0]; d++) if (s.group[0] % d == 0) s.group[0] /= d, s.group[2] = d;
    for (int i = 0; i < 3; i++) s.grid[i] = s.group[i] * (i == 2 ? 1 : 2) + (s.group[i] > 1 ? 1 + (n * 7 + i) % (s.group[i] - 1) : i == 0);
    return s;
}

/* What each thread has to write, straight from Metal's rules */
static void expected(enum kind kind, const struct shape *s, uint32_t *out) {
#define AT(v) ((v)[0] | (v)[1] << 11 | (v)[2] << 22)
    uint32_t groups[3], g[3], p[3];
    for (int i = 0; i < 3; i++) groups[i] = (s->grid[i] + s->group[i] - 1) / s->group[i];
    for (p[2] = 0; p[2] < s->grid[2]; p[2]++) for (p[1] = 0; p[1] < s->grid[1]; p[1]++) for (p[0] = 0; p[0] < s->grid[0]; p[0]++) {
        uint32_t l[3], here[3], *const o = out + RECORD * ((p[2] * s->grid[1] + p[1]) * s->grid[0] + p[0]);
        for (int i = 0; i < 3; i++) {
            g[i] = p[i] / s->group[i], l[i] = p[i] % s->group[i], here[i] = s->grid[i] - g[i] * s->group[i];
            if (here[i] > s->group[i]) here[i] = s->group[i];
        }
        const uint32_t n = here[0] * here[1] * here[2], i = (l[2] * here[1] + l[1]) * here[0] + l[0], mix = g[0] * 5000 + g[1] * 70000 + g[2] * 900001;
        const uint32_t with = (kind == IF || kind == ENTER) && s->stay < n ? s->stay : n, next = (i + 1) % with;
        uint32_t found = 1;
        if (i < with && kind <= IF) found = mix + next * 3 + (with - 1 - i) * (with - 1 - i) + i % (with < 4 ? with : 4) + 1 + g[0];
        else if (i < with) {
            found = 0;
            const uint32_t rounds = kind >= SOME ? 1 + i % 3 : s->rounds;
            for (uint32_t r = 0; r < rounds; r++) {
                const uint32_t last = kind >= SOME && r > next % 3 ? next % 3 : r; /* that thread has written for the last time before */
                found = found * 3 + mix + next * 3 + last * 11;
                if (kind == MIDDLE && (r + 1 < rounds || i & 1)) found += 7 * (r + 1);
            }
        }
        const uint32_t record[RECORD] = {AT(l), i, AT(here), AT(s->group), AT(g), AT(groups), found, i / 16 | (n + 15) / 16 << 16};
        memcpy(o, record, sizeof(record));
    }
}

static const void *load(const char *folder, size_t *size) {
    char path[600];
    snprintf(path, sizeof(path), "%s/groups.air", folder);
    FILE *f = fopen(path, "rb");
    if (!f) return perror(path), exit(2), NULL;
    fseek(f, 0, SEEK_END), *size = (size_t)ftell(f), rewind(f);
    void *const p = malloc(*size);
    if (fread(p, 1, *size, f) != *size) exit(2);
    return fclose(f), p;
}

/* ---- cases for ../cases_on_cpu, in the form of ../../shader-test/case.h ---- */

static void word(FILE *f, uint32_t v) { fwrite(&v, 4, 1, f); }
static void blob(FILE *f, const void *data, uint32_t size) { word(f, size), fwrite(data, 1, size, f), fwrite("\0\0\0", 1, -size & 3, f); }
static int cases(const char *folder, uint32_t step) {
    size_t size;
    const void *const air = load(folder, &size);
    for (enum kind k = 0; k < KINDS; k++) for (uint32_t n = 1; n <= MOST + 2; n = n < 20 || n >= MOST ? n + 1 : MIN2(n + step, MOST)) {
        const struct shape s = shape(n);
        const uint32_t threads = s.grid[0] * s.grid[1] * s.grid[2], none = 0;
        uint32_t *const out = calloc(threads, 4 * RECORD);
        char name[100], path[700];
        snprintf(name, sizeof(name), "%s.%u", NAME[k], n);
        snprintf(path, sizeof(path), "%s/%s.case", folder, name);
        FILE *f = fopen(path, "wb");
        if (!f || !out) return perror(path), 1;
        word(f, 0), blob(f, name, strlen(name)), blob(f, NAME[k], strlen(NAME[k])), blob(f, air, size), word(f, 0);
        word(f, 2), word(f, 0), word(f, 1), blob(f, out, 4 * RECORD * threads), word(f, 1), word(f, 0), blob(f, &s.stay, 8);
        word(f, 0), word(f, 0), word(f, 0);
        for (int i = 0; i < 3; i++) word(f, (s.grid[i] + s.group[i] - 1) / s.group[i]);
        fwrite(s.group, 4, 3, f), word(f, none), word(f, none), fwrite(s.grid, 4, 3, f), word(f, 16);
        word(f, 2), word(f, 0), word(f, s.a), word(f, 5), word(f, s.b);
        for (int i = 0; i < 3 + 3 + 2; i++) word(f, 0);
        fclose(f);
        expected(k, &s, out);
        snprintf(path, sizeof(path), "%s/%s.want", folder, name);
        if (!(f = fopen(path, "wb"))) return perror(path), 1;
        blob(f, out, 4 * RECORD * threads), fclose(f), free(out);
    }
    return 0;
}

/* ---- on the GPU ---- */

#define DIE(...) do { printf("  WRONG  "), printf(__VA_ARGS__), putchar('\n'), fflush(stdout), exit(1); } while (0)
#define NEED(x) do { if (!(x)) DIE("no memory, line %d", __LINE__); } while (0)
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

/* Threadgroup memory is large, and a finished dispatch needs its own no more: the next one gets it again */
static struct { struct memory m; bool taken; } held[16];
static struct mali_ptr again(void *unused, uint32_t size, uint32_t *got) {
    unsigned i = 0;
    while (i < 16 && held[i].m.size && (held[i].taken || held[i].m.size < size)) i++;
    if (i == 16) return (struct mali_ptr){0};
    if (!held[i].m.size) held[i].m = gpu_memory(util_next_power_of_two(MAX2(size, 1 << 20)), MEMORY_GPU_ONLY);
    held[i].taken = true, *got = held[i].m.at.gpu ? held[i].m.size : 0;
    return held[i].m.at;
}

static void confuse(struct mali_bindings *b, unsigned word, unsigned with) {
    for (unsigned i = 0; i < b->registers; i++) if (b->in_register[i] >= word && b->in_register[i] < word + 3) b->in_register[i] += with - word;
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "-w")) return cases(argv[2], atoi(argv[3]));
    if (argc < 2) return 2;
    const bool dry = getenv("NO_GPU");
    const uint32_t step = getenv("STEP") ? MAX2(atoi(getenv("STEP")), 1) : 1;
    const int plant = getenv("PLANT") ? atoi(getenv("PLANT")) : 0;
    static unsigned plain = 0, code_flags = MEMORY_CODE, read_flags = MEMORY_READ;
    struct mali_pool pool = {gpu_block, &plain}, code = {gpu_block, &code_flags}, local = {again}, descriptors = {gpu_block, &read_flags};
    struct mali_gpu gpu;
    struct mali_tables tables;
    size_t size;
    const void *const air = load(argv[1], &size);
    glsl_type_singleton_init_or_ref();
    if (!gpu_open(&gpu)) DIE("no GPU");
    NEED(mali_tables_make(&tables, &descriptors, gpu_memory(32 * 64, MEMORY_READ).at, 64, gpu_memory(32 * 64, MEMORY_READ).at, 64));
    struct memory out = gpu_memory(64 << 20, 0), ps = gpu_memory(4096, 0), stack = {0};
    NEED(out.at.gpu && ps.at.gpu);
    uint32_t *const want = malloc(out.size);
    NEED(want);
    unsigned bad = 0;
    for (enum kind k = 0; k < KINDS; k++) {
        if (argc > 2 && strcmp(argv[2], NAME[k])) continue;
        static struct mali_function f[2];
        struct mali_program program[2] = {0};
        unsigned functions;
        uint16_t most, few;
        char err[512] = "";
        const double a = now();
        if (!mali_compile_kernel(&(struct mali_source){air, size, NAME[k]}, NULL, MOST, NULL, f, &functions, &most, &few, err, sizeof(err))) DIE("%s: %s", NAME[k], err);
        const double b = now();
        if (functions != 2 || most != MOST || few < 256) DIE("%s: %u functions, %u threads, %u in the plain one", NAME[k], functions, most, few);
        for (unsigned i = 0; i < 2; i++) {
            if (plant == 1) confuse(&f[i].bindings, MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_FIRST_GROUP, MALI_WORD_PARAMETER + 1000);
            if (plant == 2) confuse(&f[i].bindings, MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_GROUP_SIZE, MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_WHOLE_GROUP);
            NEED(mali_program_make(&program[i], &f[i], &code, &descriptors));
        }
        /* a required size is only a limit: the sizes still come with the dispatch, since edges are smaller */
        static struct mali_function asked[2];
        struct mali_program required = {0};
        uint16_t limit, same;
        if (!mali_compile_kernel(&(struct mali_source){air, size, NAME[k]}, NULL, 0, (const uint16_t[3]){8, 8, 1}, asked, &functions, &limit, &same, err, sizeof(err))) DIE("%s, 8 x 8: %s", NAME[k], err);
        if (functions != 1 || limit != 64 || asked[0].group[0]) DIE("%s, 8 x 8: %u functions, %u threads, size %u in the code", NAME[k], functions, limit, asked[0].group[0]);
        NEED(mali_program_make(&required, &asked[0], &code, &descriptors));
        const uint32_t need = MAX3(f[0].info.tls_size, f[1].info.tls_size, asked[0].info.tls_size);
        struct mali_stacks stacks = {0};
        if (need) {
            stacks.bytes = util_next_power_of_two(need);
            if (stack.size < mali_stacks_size(&gpu, stacks.bytes)) stack = gpu_memory(mali_stacks_size(&gpu, stacks.bytes), MEMORY_GPU_ONLY);
            NEED(stacks.gpu = stack.at.gpu);
        }
        unsigned sizes = 0, wrong = 0;
        uint64_t threads = 0;
        for (uint32_t n = 1; n <= MOST + 2; n = n < 20 || n == few || n >= MOST ? n + 1 : MIN2(n + step, n < few ? few : MOST)) {
            const struct shape s = shape(n);
            const uint32_t all = s.grid[0] * s.grid[1] * s.grid[2];
            if ((uint64_t)all * 4 * RECORD > out.size) DIE("a grid of %u threads", all);
            static uint32_t words[MALI_WORDS + 1];
            memset(words, 0, sizeof(words));
            memcpy(&words[MALI_WORD_BUFFER], &out.at.gpu, 8), memcpy(&words[MALI_WORD_BUFFER + 2], &ps.at.gpu, 8);
            memcpy(ps.at.cpu, &s.stay, 8), memset(out.at.cpu, 0, 4 * RECORD * all);
            struct mali_recorder r = {.chain = {.gpu = &gpu, .pool = &pool, .descriptors = &descriptors, .local = &local, .stacks = stacks}, .number = 1, .number_end = MALI_NUMBERS};
            struct mali_compute d = {.program = &program[0], .combined = &program[1], .plain_threads = few, .tables = &tables, .words = words, .grid = s.grid, .own_bytes = f[0].threadgroup_bytes,
                                     .threadgroup = {[0] = s.a, [5] = s.b}};
            if (n == MOST + 1) d.program = &required, d.combined = NULL, d.plain_threads = 0, d.own_bytes = asked[0].threadgroup_bytes;
            if (plant == 3) d.own_bytes = 0;
            if (plant == 4) d.threadgroup[0] = 0;
            memcpy(d.group, s.group, 12);
            local.left = 0, local.at = (struct mali_ptr){0};
            for (unsigned i = 0; i < 16; i++) held[i].taken = false;
            NEED(mali_record_compute(&r, &d));
            const char *const fault = gpu_run(&(struct mali_work){.first = r.chain.first}, 10000);
            if (fault) DIE("%s, %u threads in a group: %s", NAME[k], n, fault);
            sizes++, threads += all;
            if (dry) continue;
            expected(k, &s, want);
            const uint32_t *const got = out.at.cpu;
            for (uint32_t i = 0; i < all * RECORD; i++) {
                if (got[i] == want[i]) continue;
                if (wrong++ < 5) printf("  %s, group %u x %u x %u, grid %u x %u x %u, thread %u, word %u: %x and not %x\n", NAME[k], s.group[0], s.group[1], s.group[2], s.grid[0], s.grid[1], s.grid[2], i / RECORD, i % RECORD, got[i], want[i]);
                break;
            }
        }
        printf("  %s  %s: %u sizes of groups, %llu threads, %u sizes wrong. Compiled once in %.0f ms, %u registers, plain up to %u threads\n", dry ? "not run" : wrong ? "WRONG" : "ok", NAME[k], sizes,
               (unsigned long long)threads, wrong, b - a, f[0].info.work_reg_count, few);
        bad += wrong != 0;
    }
    return bad != 0;
}
