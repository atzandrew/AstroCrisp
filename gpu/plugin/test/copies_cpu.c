/* SPDX-License-Identifier: MIT */
/* ../../native/mali_blit.c with its real kernels, on this computer's CPU (Mesa's llvmpipe), for the cases of copies_cases.h. The addresses of the "GPU" are the
 * CPU's own. Jobs that no barrier separates run last first, so a barrier too few shows. One too many is counted.
 * copies_cpu [ROUNDS [SEED]] */
#include "copies_cases.h"

#include "compiler/nir/nir_builder.h"
#include "llvmpipe/lp_public.h"
#include "null/null_sw_winsys.h"
#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "util/u_inlines.h"

static struct pipe_screen *screen;
static struct pipe_context *pipe_;
struct mf_device;
const struct nir_shader_compiler_options *mf_nir_options(struct mf_device *device) { return screen->nir_options[MESA_SHADER_COMPUTE]; }

/* ---- the recorder: jobs wait here until a barrier ---- */

struct kernel { struct mali_blit_kernel key; void *cs; struct mali_bindings bindings; };
static struct kernel kernels[4096];
static unsigned kernel_count, jobs, compiled;
struct view { struct mali_texture texture; struct mali_view view; uint64_t pixels; };
static struct view views[256];
static unsigned view_count;
struct job { const struct kernel *k; uint32_t groups[3]; uint32_t words[MALI_WORDS + 1]; };
static struct job *waiting;
static unsigned wait_count;

static bool table_to_ubo(nir_builder *b, nir_intrinsic_instr *in, void *data) {
    if (in->intrinsic != nir_intrinsic_load_push_constant) return false;
    b->cursor = nir_before_instr(&in->instr);
    nir_def *w = nir_load_ubo(b, in->def.num_components * in->def.bit_size / 32, 32, nir_imm_int(b, 0), in->src[0].ssa, .align_mul = 4, .range = ~0u);
    nir_def_replace(&in->def, in->def.bit_size == 64 ? nir_pack_64_2x32(b, w) : w);
    return true;
}
static bool first_texture(nir_builder *b, nir_tex_instr *t, void *data) { /* there is only one, so its handle needs no look */
    nir_steal_tex_src(t, nir_tex_src_texture_handle), nir_steal_tex_src(t, nir_tex_src_sampler_handle);
    return t->texture_index = t->sampler_index = 0, true;
}
static const struct mali_program *kernel(void *context, const struct mali_blit_kernel *key) {
    for (unsigned i = 0; i < kernel_count; i++)
        if (!memcmp(&kernels[i].key, key, sizeof(*key))) return (const struct mali_program *)&kernels[i];
    struct kernel *const k = &kernels[kernel_count++];
    k->key = *key, compiled++;
    nir_shader *nir = mali_blit_nir(key);
    char err[256];
    if (!mali_bindings_lower(nir, &k->bindings, err, sizeof(err))) return puts(err), NULL;
    mali_bindings_lower_late(nir);
    NIR_PASS(_, nir, nir_shader_tex_pass, first_texture, nir_metadata_control_flow, NULL);
    NIR_PASS(_, nir, nir_shader_intrinsics_pass, table_to_ubo, nir_metadata_control_flow, NULL);
    NIR_PASS(_, nir, nir_opt_dce);
    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
    nir->info.num_ubos = 1, nir->info.num_ssbos = 0, nir->info.num_textures = key->what == MALI_BLIT_MIPMAP;
    if (getenv("PRINT_NIR")) nir_print_shader(nir, stderr);
    screen->finalize_nir(screen, nir, true);
    if (key->what == MALI_BLIT_MIPMAP) BITSET_SET(nir->info.textures_used, 0), BITSET_SET(nir->info.samplers_used, 0);
    struct pipe_compute_state s = {.ir_type = PIPE_SHADER_IR_NIR, .prog = nir};
    if (!(k->cs = pipe_->create_compute_state(pipe_, &s))) return puts("llvmpipe has no code for it"), NULL;
    return (const struct mali_program *)k;
}
static uint32_t view(void *context, const struct mali_texture *t, const struct mali_view *v, uint64_t pixels) {
    views[view_count] = (struct view){*t, *v, pixels};
    return MALI_EMPTY_TEXTURES + view_count++;
}

static struct pipe_resource *as_texture(const struct view *v, unsigned level, struct pipe_sampler_view **seen) { /* what the descriptor shows, as it is now */
    const struct mali_texture *t = &v->texture;
    const bool volume = v->view.dimension == MALI_TEXTURE_DIMENSION_3D;
    const unsigned w = less(t->width, v->view.first_level), h = less(t->height, v->view.first_level), d = volume ? less(t->depth, v->view.first_level) : 1;
    const struct pipe_resource like = {.target = volume ? PIPE_TEXTURE_3D : PIPE_TEXTURE_2D_ARRAY, .format = v->view.format, .width0 = w, .height0 = h, .depth0 = d,
                                       .array_size = volume ? 1 : v->view.layers, .last_level = v->view.levels - 1, .bind = PIPE_BIND_SAMPLER_VIEW};
    struct pipe_resource *r = screen->resource_create(screen, &like);
    if (!r) puts("no texture"), exit(1);
    const unsigned lw = less(w, level), lh = less(h, level), ld = volume ? less(d, level) : v->view.layers;
    struct pipe_transfer *transfer;
    uint8_t *to = pipe_texture_map_3d(pipe_, r, level, PIPE_MAP_WRITE, 0, 0, 0, lw, lh, ld, &transfer);
    for (unsigned z = 0; z < ld; z++)
        move_rows(t, (uint8_t *)(uintptr_t)v->pixels, v->view.first_level + level, v->view.first_layer + z, 0, 0, 0, lw, lh, to + z * transfer->layer_stride, transfer->stride, false);
    pipe_->texture_unmap(pipe_, transfer);
    struct pipe_sampler_view view = {.target = like.target, .format = like.format, .swizzle_r = 0, .swizzle_g = 1, .swizzle_b = 2, .swizzle_a = 3};
    view.u.tex.last_layer = volume ? 0 : like.array_size - 1, view.u.tex.last_level = like.last_level;
    *seen = pipe_->create_sampler_view(pipe_, r, &view);
    return r;
}
static void launch(const struct job *j) {
    struct pipe_resource *texture = NULL;
    struct pipe_sampler_view *seen = NULL;
    static void *sampler;
    if (!sampler) sampler = pipe_->create_sampler_state(pipe_, &(struct pipe_sampler_state){.max_lod = 15});
    if (j->k->key.what == MALI_BLIT_MIPMAP) texture = as_texture(&views[j->words[MALI_WORD_TEXTURE] - MALI_EMPTY_TEXTURES], j->words[MALI_WORD_BUFFER + 2 * 4], &seen);
    static uint32_t table[MALI_WORDS] __attribute__((aligned(4096)));
    memcpy(table, j->words, sizeof(table));
    const struct pipe_resource like = {.target = PIPE_BUFFER, .format = PIPE_FORMAT_R8_UNORM, .width0 = sizeof(table), .height0 = 1, .depth0 = 1, .array_size = 1, .bind = PIPE_BIND_CONSTANT_BUFFER};
    struct pipe_constant_buffer cb = {.buffer = screen->resource_from_user_memory(screen, &like, table), .buffer_size = sizeof(table)};
    struct pipe_grid_info grid = {.work_dim = 3};
    uint32_t group[3];
    mali_blit_group(&j->k->key, group);
    for (int i = 0; i < 3; i++) grid.block[i] = group[i], grid.grid[i] = j->groups[i];
    pipe_->bind_compute_state(pipe_, j->k->cs);
    pipe_->set_constant_buffer(pipe_, MESA_SHADER_COMPUTE, 0, &cb);
    if (seen) pipe_->set_sampler_views(pipe_, MESA_SHADER_COMPUTE, 0, 1, 0, &seen), pipe_->bind_sampler_states(pipe_, MESA_SHADER_COMPUTE, 0, 1, &sampler);
    pipe_->launch_grid(pipe_, &grid);
    struct pipe_fence_handle *fence = NULL;
    pipe_->flush(pipe_, &fence, 0);
    if (fence) screen->fence_finish(screen, NULL, fence, OS_TIMEOUT_INFINITE), screen->fence_reference(screen, &fence, NULL);
    if (seen) {
        struct pipe_sampler_view *none = NULL;
        pipe_->set_sampler_views(pipe_, MESA_SHADER_COMPUTE, 0, 1, 0, &none);
        pipe_sampler_view_reference(&seen, NULL), pipe_resource_reference(&texture, NULL);
    }
    pipe_resource_reference(&cb.buffer, NULL);
}
static void run_waiting(void) {
    while (wait_count) launch(&waiting[--wait_count]);
}
bool mali_record_compute(struct mali_recorder *r, const struct mali_compute *d) {
    if (wait_count == most_jobs) return r->full = true, false;
    struct job *const j = &waiting[wait_count++];
    j->k = (const struct kernel *)d->program, memcpy(j->groups, d->groups, 12), memcpy(j->words, d->words, sizeof(j->words));
    return jobs++, true;
}
void mali_recorder_barrier(struct mali_recorder *r) { barriers++, run_waiting(); }

static struct mali_recorder recorder;
static void finish(void) { run_waiting(), view_count = 0, recorder = (struct mali_recorder){0}, mali_blit_next(&blit, &recorder); }

int main(int argc, char **argv) {
    const unsigned rounds = argc > 1 ? (unsigned)atoi(argv[1]) : 20;
    state = argc > 2 ? strtoull(argv[2], NULL, 0) : 1;
    setvbuf(stdout, NULL, _IOLBF, 0);
    glsl_type_singleton_init_or_ref();
    screen = llvmpipe_create_screen(null_sw_create()), pipe_ = screen->context_create(screen, NULL, 0);
    real = aligned_alloc(4096, ARENA), model = aligned_alloc(4096, ARENA), waiting = malloc(MOST_JOBS * sizeof(*waiting));
    real_gpu = (uintptr_t)real, counts = true;
    blit = (struct mali_blit){.kernel = kernel, .view = view}, mali_blit_next(&blit, &recorder);
    all_cases(rounds);
    printf("%u cases, %u kernels, %u jobs, mipmaps at most %.3f steps off: %u wrong\n", cases, compiled, jobs, worst, bad);
    return bad != 0;
}
