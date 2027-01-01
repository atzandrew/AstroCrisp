/* Compiles every function of an Apple .metallib for the Mali-G57 (Valhall v9), without a GPU.
 *
 * AIR -> NIR: Project Malum's translator and Mali preparation. NIR -> G57 code: Mesa's Panfrost compiler, with the
 * same steps as its Gallium driver (pan_shader.c, panfrost_create_shader_state and panfrost_shader_compile).
 * Each function runs in a process of its own, so a crash or a hang counts as one failure.
 *
 * Output, tab separated: result, stage, function, detail. "ok" means that machine code came out, not that it is right.
 *
 * Function constants: none has a value, unless -c N is given. N = 1 gives each the value 1 (true); a larger N gives
 * each 0 or 1, by a fixed rule that differs with N. Not every such set is one that macOS uses.
 *
 * -g N: kernels run in groups of N x N threads. With more than 256 the threads are combined (combine_threads.c). -b N is the same with a grid that
 * does not end where a group does. (The native driver makes one kernel for all sizes; there both only say how many threads it has to allow.) -n TEXT: only functions with TEXT in their names.
 *
 * Usage: g57_shader_check [-c N] [-g N | -b N] [-n TEXT] FILE.metallib... */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "air2nir.h"
#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "mali_air_nir.h"
#include "mfcs.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/model/pan_model.h"
#include "util/u_dynarray.h"
#ifdef NATIVE /* the native driver's compiler instead (../native/build.sh) */
#include "mali_compile.h"
#endif

#define ARCH 9
#define G57_GPU_ID 0x90930000u /* as Linux reads it on MT8192 */
#define SECONDS 60

/* From the Gallium driver's pan_context.h, which needs too much of the driver to include. */
bool panfrost_nir_lower_res_indices(nir_shader *shader, unsigned arch);
struct sysvals { unsigned words[1024]; }; /* larger than struct panfrost_sysvals */
bool panfrost_nir_lower_sysvals(nir_shader *shader, unsigned arch, struct sysvals *sysvals);
#define SYSVAL_UBO 1 /* PAN_UBO_SYSVALS */

static uint32_t constant_set, group;
static bool bounded;
static const char *only;

static uint64_t u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint32_t u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }

static unsigned slots(const struct glsl_type *type, bool bindless) {
    (void)bindless;
    return glsl_count_attribute_slots(type, false);
}

static void say(int fd, const char *result, const char *detail) {
    char line[1200];
    int n = snprintf(line, sizeof(line), "%s\t%s", result, detail);
    for (int i = 0; i < n && i < (int)sizeof(line); i++)
        if (line[i] == '\n') line[i] = ' ';
    if (n > 0 && write(fd, line, n < (int)sizeof(line) ? n : (int)sizeof(line) - 1) < 0) _exit(3);
}

static void compile(int fd, const uint8_t *bitcode, size_t size, const char *name, int stage) {
    static struct mf_air_info info;
    static struct mf_air_varyings varyings;
    static struct mf_air_constants constants;
    for (uint32_t i = 0; constant_set && i < MF_AIR_MAX_FUNCTION_CONSTANTS; i++) {
        uint32_t h = (constant_set * 0x9e3779b1u) ^ (i * 0x85ebca77u);
        h = (h ^ h >> 15) * 0xc2b2ae3du;
        const uint8_t value[MF_AIR_FC_BYTES] = {constant_set == 1 ? 1 : (h ^ h >> 16) & 1};
        mf_air_constant_set(&constants, i, value, sizeof(value));
    }
    char err[1024] = "";
    glsl_type_singleton_init_or_ref();
#ifdef NATIVE
    static struct mali_function f;
    static struct mali_function large[2];
    const struct mali_source source = {bitcode, size, name, &constants};
    unsigned functions;
    uint16_t most, plain;
    if (stage == 2 ? !mali_compile_kernel(&source, NULL, group * group, NULL, large, &functions, &most, &plain, err, sizeof(err))
                   : !mali_compile(&source, NULL, &f, err, sizeof(err))) { say(fd, "refused", err); return; }
    if (stage == 2) f = large[functions - 1];
    char text[200];
    snprintf(text, sizeof(text), "%u bytes, %u registers, %u bytes of stack, %u words + %u in memory, %u fau", f.code.size, f.info.work_reg_count, f.info.tls_size,
             f.bindings.registers, f.bindings.more, f.info.fau.count);
    say(fd, "ok", text);
    return;
#endif

    nir_shader *nir = mf_air_to_nir(NULL, bitcode, size, name, &constants, &varyings, &info, err, sizeof(err));
    if (!nir) { say(fd, "translate", err); return; }

    struct mali_air_cs_config cs = {.local_size = {8, 8, 1}};
    if (nir->info.workgroup_size[0] && !nir->info.workgroup_size_variable)
        for (int i = 0; i < 3; i++) cs.local_size[i] = nir->info.workgroup_size[i];
    for (int i = 0; i < 31; i++)
        if (info.tg_buffer_mask >> i & 1) cs.tg_len[i] = info.tg_buffer_size[i] ? info.tg_buffer_size[i] : 256;
    cs.imageblock[0] = cs.imageblock[1] = 32;
    cs.imageblock_base = info.imageblock_shared_base;
    cs.imageblock_pixel_bytes = info.imageblock_pixel_bytes;
    const bool compute = nir->info.stage == MESA_SHADER_COMPUTE;
    if (group && compute) cs.local_size[0] = cs.local_size[1] = group, cs.local_size[2] = 1, cs.combine_threads = group * group > MALI_COMBINED_THREADS, cs.bounded_grid = bounded;
    struct mali_air_binding_map map;
    if (!mali_air_prepare_nir(nir, compute ? &cs : NULL, &map, err, sizeof(err))) { say(fd, "prepare", err); return; }

    const struct pan_model *model = pan_get_model(G57_GPU_ID, 0, 4, 0);
    if (!model) { say(fd, "setup", "Mesa does not know the G57"); return; }
    struct pan_compile_inputs inputs = {.arch = ARCH, .model = model};
    struct pan_varying_layout layout = {0};
    struct pan_shader_info out = {0};

    pan_preprocess_nir(nir, ARCH);
    if (!compute && !nir->info.io_lowered) {
        NIR_PASS(_, nir, nir_lower_indirect_derefs_to_if_else_trees, nir_var_shader_in | nir_var_shader_out, UINT32_MAX);
        NIR_PASS(_, nir, nir_lower_io, nir_var_shader_in | nir_var_shader_out, slots,
                 nir_lower_io_use_interpolated_input_intrinsics);
        NIR_PASS(_, nir, nir_opt_constant_folding);
    }
    if (nir->info.stage == MESA_SHADER_VERTEX) {
        pan_varying_collect_formats(&layout, nir, ARCH);
        pan_build_varying_layout_compact(&layout, nir, ARCH);
        inputs.varying_layout = &layout;
    }
    NIR_PASS(_, nir, panfrost_nir_lower_res_indices, ARCH);
    pan_postprocess_nir(nir, &inputs, &out);
    if (nir->info.stage == MESA_SHADER_VERTEX)
        NIR_PASS(_, nir, nir_inline_sysval, nir_intrinsic_load_noperspective_varyings_pan, 0);
    static struct sysvals sysvals;
    NIR_PASS(_, nir, panfrost_nir_lower_sysvals, ARCH, &sysvals);
    inputs.fau.pushable_ubos = 1u << 0 | 1u << SYSVAL_UBO;
    inputs.fau.promote_immediates = true;
    inputs.robust_descriptors = true;

    struct util_dynarray code;
    util_dynarray_init(&code, NULL);
    pan_shader_compile(nir, &inputs, &code, &out);
    char detail[200];
    uint32_t hash = 2166136261u; /* FNV-1a, to see whether a change of the translator changes this code */
    for (uint32_t i = 0; i < code.size; i++) hash = (hash ^ ((const uint8_t *)code.data)[i]) * 16777619u;
    snprintf(detail, sizeof(detail), "%u bytes, %u registers, %u bytes of stack, code %08x", code.size, out.work_reg_count, out.tls_size, hash);
    say(fd, code.size ? "ok" : "empty", detail);
}

static bool check(const uint8_t *bitcode, size_t size, const char *name, int type) {
    static const char *const stages[] = {"vertex", "fragment", "kernel"};
    const char *stage = type >= 0 && type < 3 ? stages[type] : "other";
    if (type > 2) { printf("skip\t%s\t%s\tnot an entry point (type %d)\n", stage, name, type); return true; }
    int ends[2];
    if (pipe(ends)) { perror("pipe"); exit(2); }
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); exit(2); }
    if (!pid) {
        close(ends[0]);
        alarm(SECONDS);
        compile(ends[1], bitcode, size, name, type);
        _exit(0);
    }
    close(ends[1]);
    char line[1400];
    size_t have = 0;
    for (ssize_t n; have < sizeof(line) - 1 && (n = read(ends[0], line + have, sizeof(line) - 1 - have)) > 0;) have += n;
    line[have] = 0;
    close(ends[0]);
    int status;
    waitpid(pid, &status, 0);
    char *detail = strchr(line, '\t');
    if (WIFSIGNALED(status)) {
        printf("%s\t%s\t%s\tsignal %d\n", WTERMSIG(status) == SIGALRM ? "timeout" : "crash", stage, name, WTERMSIG(status));
        return false;
    }
    if (!detail) { printf("crash\t%s\t%s\tno result, exit %d\n", stage, name, WEXITSTATUS(status)); return false; }
    *detail++ = 0;
    printf("%s\t%s\t%s\t%s\n", line, stage, name, detail);
    return !strcmp(line, "ok");
}

/* The function table: a count, then for each function its size and tags (NAME, TYPE, OFFT, ...) up to ENDT. */
static int library(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return 2; }
    fseek(f, 0, SEEK_END);
    const uint64_t file_size = ftell(f);
    rewind(f);
    uint8_t *data = malloc(file_size);
    if (!data || fread(data, 1, file_size, f) != file_size) { perror(path); return 2; }
    fclose(f);
    /* A library for several GPUs is a big-endian fat file; its AIR part has CPU type 0x01000017. */
    uint8_t *const whole = data;
    uint64_t size = file_size;
    if (size > 8 && !memcmp(data, "\xca\xfe\xba\xbe", 4)) {
        const uint32_t parts = __builtin_bswap32(u32(data + 4));
        for (uint32_t i = 0; i < parts && 28 + 20ull * i <= file_size; i++) {
            const uint8_t *part = whole + 8 + 20 * i;
            const uint64_t from = __builtin_bswap32(u32(part + 8)), length = __builtin_bswap32(u32(part + 12));
            if (__builtin_bswap32(u32(part)) != 0x01000017 || from > file_size || length > file_size - from) continue;
            data = whole + from;
            size = length;
            break;
        }
    }
    if (size > 4 && (!memcmp(data, "BC\xc0\xde", 4) || !memcmp(data, "\xde\xc0\x17\x0b", 4))) { /* one function's AIR, in a file with its name */
        char name[1024];
        const char *file = strrchr(path, '/');
        snprintf(name, sizeof(name), "%s", file ? file + 1 : path);
        if (strrchr(name, '.')) *strrchr(name, '.') = 0;
        const bool good = check(data, size, name, 2);
        free(whole);
        return good ? 0 : 1;
    }
    if (size < 88 || memcmp(data, "MTLB", 4)) { fprintf(stderr, "%s: not a metallib\n", path); return 2; }
    const uint64_t table = u64(data + 0x18), code = u64(data + 0x48), code_size = u64(data + 0x50);
    if (table > size - 4 || code > size || code_size > size - code) { fprintf(stderr, "%s: damaged\n", path); return 2; }
    const uint32_t count = u32(data + table);
    unsigned good = 0, bad = 0;
    for (uint64_t i = 0, at = table + 4; i < count; i++) {
        if (at + 4 > size) { fprintf(stderr, "%s: damaged function table\n", path); return 2; }
        const uint64_t end = at + u32(data + at);
        if (end <= at + 4 || end > size) { fprintf(stderr, "%s: damaged function table\n", path); return 2; }
        char name[1024] = "?";
        int type = -1;
        uint64_t offset = 0, length = 0;
        for (uint64_t p = at + 4; p + 6 <= end && memcmp(data + p, "ENDT", 4);) {
            const uint16_t n = u16(data + p + 4);
            const uint8_t *value = data + p + 6;
            if (p + 6 + n > end) break;
            if (!memcmp(data + p, "NAME", 4)) snprintf(name, sizeof(name), "%.*s", (int)n, (const char *)value);
            else if (!memcmp(data + p, "TYPE", 4) && n) type = value[0];
            else if (!memcmp(data + p, "OFFT", 4) && n >= 24) offset = u64(value + 16);
            else if (!memcmp(data + p, "MDSZ", 4) && n >= 8) length = u64(value);
            p += 6 + n;
        }
        at = end;
        if (only && !strstr(name, only)) continue;
        if (offset > code_size || !length || length > code_size - offset) {
            printf("damaged\t?\t%s\tno bitcode\n", name);
            bad++;
        } else if (check(data + code + offset, length, name, type)) good++;
        else bad++;
    }
    fprintf(stderr, "%s: %u functions, %u failed\n", path, good + bad, bad);
    free(whole);
    return bad ? 1 : 0;
}

int main(int argc, char **argv) {
    int worst = argc < 2 ? 2 : 0;
    int first = 1;
    for (; argc > first + 2 && argv[first][0] == '-'; first += 2) {
        const char *value = argv[first + 1];
        if (argv[first][1] == 'c') constant_set = strtoul(value, NULL, 0);
        if (argv[first][1] == 'g' || argv[first][1] == 'b') group = strtoul(value, NULL, 0), bounded = argv[first][1] == 'b';
        if (argv[first][1] == 'n') only = value;
    }
    for (int i = first; i < argc; i++) {
        const int result = library(argv[i]);
        if (result > worst) worst = result;
    }
    return worst;
}
