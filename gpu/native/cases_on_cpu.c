/* SPDX-License-Identifier: MIT */
/* The kernels of ../shader-test's cases, with the native driver's pointers and handles, on this computer's CPU (Mesa's llvmpipe).
 *
 * Pointers are the CPU's own, argument buffers hold addresses and handles as on the GPU, and the table of mali_bindings.h is a constant
 * buffer. llvmpipe has no table of textures: a handle that a kernel reads from memory is compared with all that the case has.
 * This checks the translator and mali_bindings.c, and not the GPU's compiler.
 *
 * cases_on_cpu RESULTS CASE...: writes RESULTS/NAME.got for each, as run_cases does */
#include <execinfo.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define blob test_blob /* Mesa has one, too */
#include "case.h"
#undef blob
#include "mali_compile.h"

#include "compiler/nir/nir_builder.h"
#include "llvmpipe/lp_public.h"
#include "mali_gallium_ctx.h"
#include "null/null_sw_winsys.h"
#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "util/u_inlines.h"

static struct pipe_screen *screen;
struct mf_device;
const struct nir_shader_compiler_options *mf_nir_options(struct mf_device *device) { return screen->nir_options[MESA_SHADER_COMPUTE]; }

/* Texture i of the case, as a handle: one entry to sample, one to write its only level, and nothing in between two */
#define TEXTURE(i) MALI_HANDLE(MALI_TABLE_TEXTURE, MALI_EMPTY_TEXTURES + 3 * (i))
#define SAMPLER(i) MALI_HANDLE(MALI_TABLE_SAMPLER, 1 + (i))
enum { OWN = 24 }; /* the function's own samplers are after the case's */

struct handles {
    const uint32_t *table;
    unsigned textures, samplers;
};
/* A handle that the compiler can see: a constant, or a word of the table, which has its values already */
static bool known(const struct handles *h, nir_src *src, uint32_t *value) {
    if (nir_src_is_const(*src)) return *value = nir_src_as_uint(*src), true;
    nir_intrinsic_instr *in = nir_src_as_intrinsic(*src);
    if (!in || in->intrinsic != nir_intrinsic_load_push_constant) return false;
    return *value = h->table[nir_src_as_uint(in->src[0]) / 4], true;
}
static nir_def *one_tex(nir_builder *b, nir_tex_instr *t, int texture, int sampler) {
    if (texture < 0) return nir_imm_zero(b, t->def.num_components, t->def.bit_size);
    nir_tex_instr *n = nir_instr_as_tex(nir_instr_clone(b->shader, &t->instr));
    nir_builder_instr_insert(b, &n->instr); /* only then do its sources count as used */
    nir_steal_tex_src(n, nir_tex_src_texture_handle), nir_steal_tex_src(n, nir_tex_src_sampler_handle);
    n->texture_index = texture, n->sampler_index = sampler;
    n->texture_non_uniform = n->sampler_non_uniform = false;
    return &n->def;
}
static nir_def *try_sampler(nir_builder *b, const struct handles *h, nir_tex_instr *t, int texture) {
    nir_src *src = &t->src[nir_tex_instr_src_index(t, nir_tex_src_sampler_handle)].src;
    uint32_t v;
    if (!nir_tex_instr_need_sampler(t)) return one_tex(b, t, texture, 0);
    if (known(h, src, &v)) return one_tex(b, t, texture, (v & 0xffffff) ? (v & 0xffffff) - 1 : 0);
    nir_def *all = nir_imm_zero(b, t->def.num_components, t->def.bit_size);
    for (unsigned i = 0; i < h->samplers; i++) {
        nir_push_if(b, nir_ieq_imm(b, src->ssa, SAMPLER(i)));
        nir_def *a = one_tex(b, t, texture, i);
        nir_pop_if(b, NULL);
        all = nir_if_phi(b, a, all);
    }
    return all;
}
static bool resolve(nir_builder *b, nir_instr *instr, void *data) {
    const struct handles *h = data;
    b->cursor = nir_before_instr(instr);
    uint32_t v;
    if (instr->type == nir_instr_type_tex) {
        nir_tex_instr *t = nir_instr_as_tex(instr);
        const int at = nir_tex_instr_src_index(t, nir_tex_src_texture_handle);
        if (at < 0) return false;
        nir_src *src = &t->src[at].src;
        nir_def *all;
        if (known(h, src, &v)) all = try_sampler(b, h, t, v ? (int)(v - MALI_EMPTY_TEXTURES) / 3 : -1);
        else {
            all = nir_imm_zero(b, t->def.num_components, t->def.bit_size);
            for (unsigned i = 0; i < h->textures; i++) {
                nir_push_if(b, nir_ieq_imm(b, src->ssa, TEXTURE(i)));
                nir_def *a = try_sampler(b, h, t, i);
                nir_pop_if(b, NULL);
                all = nir_if_phi(b, a, all);
            }
        }
        nir_def_replace(&t->def, all);
        return true;
    }
    if (instr->type != nir_instr_type_intrinsic) return false;
    nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
    if ((in->intrinsic != nir_intrinsic_image_store && in->intrinsic != nir_intrinsic_image_size) || nir_src_is_const(in->src[0])) return false;
    const bool size = in->intrinsic == nir_intrinsic_image_size;
    nir_def *all = size ? nir_imm_zero(b, in->def.num_components, in->def.bit_size) : NULL;
    for (unsigned i = 0; i < h->textures; i++) {
        nir_push_if(b, nir_ieq_imm(b, in->src[0].ssa, TEXTURE(i) + 1));
        nir_intrinsic_instr *n = nir_instr_as_intrinsic(nir_instr_clone(b->shader, instr));
        nir_builder_instr_insert(b, &n->instr);
        b->cursor = nir_before_instr(&n->instr);
        nir_src_rewrite(&n->src[0], nir_imm_int(b, i));
        nir_intrinsic_set_access(n, 0);
        b->cursor = nir_after_instr(&n->instr);
        nir_pop_if(b, NULL);
        if (size) all = nir_if_phi(b, &n->def, all);
    }
    if (size) nir_def_replace(&in->def, all);
    else nir_instr_remove(instr);
    return true;
}
static bool table_to_ubo(nir_builder *b, nir_intrinsic_instr *in, void *data) {
    if (in->intrinsic != nir_intrinsic_load_push_constant) return false;
    b->cursor = nir_before_instr(&in->instr);
    nir_def *w = nir_load_ubo(b, in->def.num_components * in->def.bit_size / 32, 32, nir_imm_int(b, 0), in->src[0].ssa, .align_mul = 4, .range = ~0u);
    nir_def_replace(&in->def, in->def.bit_size == 64 ? nir_pack_64_2x32(b, w) : w);
    return true;
}

static void *pages(uint64_t size) {
    size = (size + 8191) & ~4095ull;
    return memset(aligned_alloc(4096, size), 0, size);
}

static int run(const struct test_case *t, const char *folder) {
    static uint32_t table[MALI_WORDS + 1];
    static struct mf_air_constants constants;
    static struct mf_air_varyings vary;
    static struct mali_function f;
    char err[1024] = "", name[256], function[256], path[600];
    snprintf(name, sizeof(name), "%.*s", (int)t->name.size, t->name.data), snprintf(function, sizeof(function), "%.*s", (int)t->function.size, t->function.data);
    if (t->stage) return puts("not a kernel"), 1;
    screen = llvmpipe_create_screen(null_sw_create());
    *(unsigned *)&screen->compute_caps.max_threads_per_block = 1024;
    struct pipe_context *pipe = screen->context_create(screen, NULL, 0);
    for (uint32_t i = 0; i < t->constants; i++) mf_air_constant_set(&constants, t->constant[i].index, t->constant[i].value, 16);

    /* what the driver does when things are bound */
    const uint64_t nothing = vary.null_address = (uintptr_t)pages(1 << 24);
    for (unsigned i = 0; i < 31; i++) memcpy(&table[MALI_WORD_BUFFER + 2 * i], &nothing, 8);
    uint8_t *buffer[MAX_ITEMS];
    struct pipe_resource *texture[MAX_ITEMS];
    struct pipe_sampler_view *views[MAX_ITEMS] = {0};
    static struct pipe_image_view images[MAX_ITEMS];
    for (uint32_t i = 0; i < t->buffers; i++) {
        memcpy(buffer[i] = pages(t->buffer[i].data.size), t->buffer[i].data.data, t->buffer[i].data.size);
        if (t->buffer[i].slot < 31) memcpy(&table[MALI_WORD_BUFFER + 2 * t->buffer[i].slot], &buffer[i], 8);
    }
    for (uint32_t i = 0; i < t->textures; i++) {
        const enum pipe_texture_target target = mali_mtl_tex_target(t->texture[i].kind);
        const uint32_t w = t->texture[i].width, h = t->texture[i].height, layers = t->texture[i].layers ? t->texture[i].layers : 1;
        const struct pipe_resource like = {.target = target, .format = t->texture[i].format == 113 ? PIPE_FORMAT_R16G16B16A16_UINT : PIPE_FORMAT_R16G16B16A16_FLOAT,
            .width0 = w, .height0 = h, .depth0 = target == PIPE_TEXTURE_3D ? layers : 1, .array_size = target == PIPE_TEXTURE_3D ? 1 : layers,
            .bind = PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_SHADER_IMAGE};
        texture[i] = screen->resource_create(screen, &like);
        if (!texture[i]) return puts("no texture"), 1;
        struct pipe_transfer *transfer;
        uint8_t *to = pipe_texture_map_3d(pipe, texture[i], 0, PIPE_MAP_WRITE, 0, 0, 0, w, h, layers, &transfer);
        for (uint32_t z = 0; z < layers; z++)
            for (uint32_t y = 0; y < h; y++) memcpy(to + z * transfer->layer_stride + y * transfer->stride, t->texture[i].data.data + 8 * w * (z * h + y), 8 * w);
        pipe->texture_unmap(pipe, transfer);
        struct pipe_sampler_view view = {.target = target, .format = like.format, .swizzle_r = 0, .swizzle_g = 1, .swizzle_b = 2, .swizzle_a = 3};
        view.u.tex.last_layer = like.array_size - 1;
        views[i] = pipe->create_sampler_view(pipe, texture[i], &view);
        images[i] = (struct pipe_image_view){.resource = texture[i], .format = like.format, .access = PIPE_IMAGE_ACCESS_READ_WRITE, .shader_access = PIPE_IMAGE_ACCESS_READ_WRITE};
        images[i].u.tex.last_layer = layers - 1;
        if (t->texture[i].slot != NO_SLOT) table[MALI_WORD_TEXTURE + t->texture[i].slot] = TEXTURE(i);
    }
    void *samplers[OWN + MF_AIR_MAX_INLINE_SAMPLERS] = {0};
    for (uint32_t i = 0; i < t->samplers; i++) {
        const uint8_t linear = (uint8_t)t->sampler[i].linear, address = (uint8_t)t->sampler[i].address;
        const struct mfcs_sampler s = {.valid = 1, .min_linear = linear, .mag_linear = linear, .addr_s = address, .addr_t = address, .addr_r = address,
                                       .normalized = (uint8_t)t->sampler[i].normalized};
        struct pipe_sampler_state state;
        mali_fill_sampler_state(&s, &state), samplers[i] = pipe->create_sampler_state(pipe, &state);
        if (t->sampler[i].slot != NO_SLOT) table[MALI_WORD_SAMPLER + t->sampler[i].slot] = SAMPLER(i);
    }
    for (unsigned i = 0; i < MF_AIR_MAX_INLINE_SAMPLERS; i++) table[MALI_WORD_SAMPLER + MF_AIR_INLINE_SAMPLER_BASE + i] = SAMPLER(OWN + i);
    for (uint32_t i = 0; i < t->entries; i++) {
        const uint32_t item = t->entry[i].item;
        const uint64_t value = t->entry[i].what == 0 ? (uintptr_t)buffer[item] : t->entry[i].what == 1 ? TEXTURE(item) : SAMPLER(item);
        memcpy(buffer[t->entry[i].buffer] + 8 * t->entry[i].id, &value, 8);
    }
    uint32_t *const parameter = table + MALI_WORD_PARAMETER;
    for (int i = 0; i < 3; i++) parameter[MF_AIR_GRID_PARAM_OFF / 4 + i] = t->grid[0] ? t->grid[i] : t->groups[i] * t->threads[i];
    for (int i = 0; i < 2; i++) parameter[MF_AIR_IB_PARAM_OFF / 4 + i] = t->imageblock[i];
    for (int i = 0; i < 3; i++) table[MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_GROUPS + i] = t->groups[i];

    struct mali_air_cs_config shape = {.bounded_grid = t->grid[0] != 0};
    memcpy(shape.local_size, t->threads, 12), memcpy(shape.imageblock, t->imageblock, 8);
    for (uint32_t i = 0; i < t->threadgroups; i++) shape.tg_len[t->threadgroup[i].slot] = t->threadgroup[i].size;
    shape.combine_threads = t->threads[0] * t->threads[1] * t->threads[2] > MALI_COMBINED_THREADS;
    nir_shader *nir = mali_to_nir(t->air.data, t->air.size, function, &constants, &vary, &shape, &f, err, sizeof(err));
    if (!nir) return puts(err), 1;
    for (unsigned i = 0; i < f.air.inline_sampler_count; i++) {
        struct mfcs_sampler s;
        struct pipe_sampler_state state;
        mali_decode_inline_sampler(f.air.inline_sampler_bits[i], &s);
        mali_fill_sampler_state(&s, &state), samplers[OWN + i] = pipe->create_sampler_state(pipe, &state);
    }
    uint32_t *more = pages(4 * f.bindings.more + 64);
    memcpy(&table[MALI_WORD_MORE], &more, 8);
    static uint32_t registers[MALI_REGISTER_WORDS];
    mali_bindings_fill(&f.bindings, table, registers, more);

    mali_bindings_lower_late(nir);
    NIR_PASS(_, nir, nir_opt_constant_folding);
    NIR_PASS(_, nir, nir_opt_copy_prop);
    /* handle + 1 + level of a texture in a slot is a sum of two known numbers */
    nir_foreach_function_impl(impl, nir) nir_foreach_block(block, impl) nir_foreach_instr_safe(instr, block) {
        if (instr->type != nir_instr_type_intrinsic) continue;
        nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
        if ((in->intrinsic != nir_intrinsic_image_store && in->intrinsic != nir_intrinsic_image_size) || nir_src_is_const(in->src[0])) continue;
        nir_alu_instr *sum = nir_src_as_alu(in->src[0]);
        uint32_t v;
        if (!sum || sum->op != nir_op_iadd || !nir_src_is_const(sum->src[1].src) || !known(&(struct handles){.table = table}, &sum->src[0].src, &v)) continue;
        nir_builder b = nir_builder_at(nir_before_instr(instr));
        const uint32_t handle = v + nir_src_as_uint(sum->src[1].src) - MALI_EMPTY_TEXTURES;
        if (!v || handle % 3 != 1) { /* nil, or a level that isn't there */
            if (in->intrinsic == nir_intrinsic_image_size) nir_def_replace(&in->def, nir_imm_zero(&b, in->def.num_components, 32));
            else nir_instr_remove(instr);
        } else nir_src_rewrite(&in->src[0], nir_imm_int(&b, handle / 3));
    }
    struct handles h = {table, t->textures, t->samplers};
    NIR_PASS(_, nir, nir_shader_instructions_pass, resolve, nir_metadata_none, &h);
    NIR_PASS(_, nir, nir_shader_intrinsics_pass, table_to_ubo, nir_metadata_control_flow, NULL);
    NIR_PASS(_, nir, nir_opt_dce);
    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
    nir->info.num_ubos = 1, nir->info.num_ssbos = 0, nir->info.num_images = t->textures;
    const struct nir_lower_compute_system_values_options none = {0};
    NIR_PASS(_, nir, nir_lower_compute_system_values, &none);
    if (getenv("PRINT_NIR")) nir_print_shader(nir, stderr);
    screen->finalize_nir(screen, nir, true);
    BITSET_ZERO(nir->info.images_used), BITSET_ZERO(nir->info.textures_used), BITSET_ZERO(nir->info.samplers_used);
    for (unsigned i = 0; i < t->textures; i++) BITSET_SET(nir->info.images_used, i), BITSET_SET(nir->info.textures_used, i);
    for (unsigned i = 0; i < OWN + f.air.inline_sampler_count; i++) BITSET_SET(nir->info.samplers_used, i);

    const struct pipe_compute_state state = {.ir_type = PIPE_SHADER_IR_NIR, .prog = nir, .static_shared_mem = nir->info.shared_size};
    struct pipe_grid_info grid = {.work_dim = 3};
    for (int i = 0; i < 3; i++) grid.block[i] = nir->info.workgroup_size[i], grid.grid[i] = t->groups[i];
    void *cs = pipe->create_compute_state(pipe, &state);
    if (!cs) return puts("llvmpipe has no code for it"), 1;
    const struct pipe_resource like = {.target = PIPE_BUFFER, .format = PIPE_FORMAT_R8_UNORM, .width0 = sizeof(table), .height0 = 1, .depth0 = 1, .array_size = 1, .bind = PIPE_BIND_CONSTANT_BUFFER};
    void *memory = pages(sizeof(table));
    memcpy(memory, table, sizeof(table));
    const struct pipe_constant_buffer cb = {.buffer = screen->resource_from_user_memory(screen, &like, memory), .buffer_size = 4 * MALI_WORDS};
    pipe->bind_compute_state(pipe, cs);
    pipe->set_constant_buffer(pipe, MESA_SHADER_COMPUTE, 0, &cb);
    pipe->set_sampler_views(pipe, MESA_SHADER_COMPUTE, 0, t->textures, 0, views);
    pipe->bind_sampler_states(pipe, MESA_SHADER_COMPUTE, 0, OWN + f.air.inline_sampler_count, samplers);
    pipe->set_shader_images(pipe, MESA_SHADER_COMPUTE, 0, t->textures, 0, images);
    pipe->launch_grid(pipe, &grid);
    struct pipe_fence_handle *fence = NULL;
    pipe->flush(pipe, &fence, 0);
    if (fence) screen->fence_finish(screen, NULL, fence, OS_TIMEOUT_INFINITE);

    snprintf(path, sizeof(path), "%s/%s.got", folder, name);
    FILE *out = fopen(path, "wb");
    if (!out) return perror(path), 1;
    for (uint32_t i = 0; i < t->buffers; i++)
        if (t->buffer[i].out) case_out(out, buffer[i], t->buffer[i].data.size);
    for (uint32_t i = 0; i < t->textures; i++) {
        if (!t->texture[i].out) continue;
        const uint32_t w = t->texture[i].width, hh = t->texture[i].height, layers = t->texture[i].layers ? t->texture[i].layers : 1;
        uint8_t *tight = malloc(8 * w * hh * layers);
        struct pipe_transfer *transfer;
        const uint8_t *from = pipe_texture_map_3d(pipe, texture[i], 0, PIPE_MAP_READ, 0, 0, 0, w, hh, layers, &transfer);
        for (uint32_t z = 0; z < layers; z++)
            for (uint32_t y = 0; y < hh; y++) memcpy(tight + 8 * w * (z * hh + y), from + z * transfer->layer_stride + y * transfer->stride, 8 * w);
        pipe->texture_unmap(pipe, transfer);
        case_out(out, tight, 8 * w * hh * layers), free(tight);
    }
    fclose(out);
    printf("ran, %u words + %u\n", f.bindings.registers, f.bindings.more);
    return 0;
}

static void where(int number, siginfo_t *info, void *context) {
    void *frames[40];
    fprintf(stderr, "signal %d at %p\n", number, info->si_addr);
    backtrace_symbols_fd(frames, backtrace(frames, 40), 2);
    _exit(1);
}

int main(int argc, char **argv) {
    sigaction(SIGSEGV, &(struct sigaction){.sa_sigaction = where, .sa_flags = SA_SIGINFO}, NULL);
    if (argc < 3) return 2;
    mkdir(argv[1], 0755);
    glsl_type_singleton_init_or_ref();
    int bad = 0;
    for (int i = 2; i < argc; i++) {
        static struct test_case t;
        size_t size;
        uint8_t *data = case_file(argv[i], &size);
        case_read(data, &t);
        printf("%.*s: ", (int)t.name.size, t.name.data), fflush(stdout);
        const pid_t pid = fork();
        if (!pid) { alarm(40); const int r = run(&t, argv[1]); fflush(stdout); _exit(r); }
        int status;
        waitpid(pid, &status, 0);
        if (WIFSIGNALED(status)) printf("died of signal %d\n", WTERMSIG(status));
        bad += status != 0, free(data);
        fflush(stdout);
    }
    printf("%d cases, %d did not run\n", argc - 2, bad);
    return 0;
}
