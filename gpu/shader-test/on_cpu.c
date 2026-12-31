/* The same code as on the Astro, but with Mesa's llvmpipe in the place of its Panfrost driver, so that cases run on any computer. This
 * checks the translator, the combining of threads and the render code, not Panfrost's compiler and not the GPU. */
#define _GNU_SOURCE
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "compiler/nir/nir_builder.h"
#include "drm-uapi/drm.h"
#include "frontend/winsys_handle.h"
#include "llvmpipe/lp_public.h"
#include "null/null_sw_winsys.h"
#include "panfrost_bo.h"
#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"

static struct { void *memory; uint64_t size; } bos[256];
static uint32_t count = 1;

uint32_t bo_new(uint64_t size, void **memory) {
    if (count == 256) return 0;
    size = (size + 4095) & ~4095ull;
    *memory = bos[count].memory = aligned_alloc(4096, size), bos[count].size = size;
    memset(*memory, 0, size);
    return count++;
}

/* Buffers are used in place. For textures the render code has a way with copies, which it takes when an import fails. */
static struct pipe_resource *from_handle(struct pipe_screen *screen, const struct pipe_resource *like, struct winsys_handle *handle, unsigned usage) {
    (void)usage;
    return like->target == PIPE_BUFFER ? screen->resource_from_user_memory(screen, like, bos[handle->handle].memory) : NULL;
}
/* As many threads in a group as a G57 has room for in a kernel with many registers */
static void state_info(struct pipe_context *context, void *state, struct pipe_compute_state_object_info *info) {
    (void)context, (void)state;
    info->max_threads = 256, info->preferred_simd_size = 16, info->simd_sizes = 16, info->private_memory = 0;
}
/* llvmpipe takes no constants from the program's memory. The copies stay until the end: a case is small. */
static void (*set_constants)(struct pipe_context *, mesa_shader_stage, unsigned, const struct pipe_constant_buffer *);
static void constants(struct pipe_context *c, mesa_shader_stage stage, unsigned index, const struct pipe_constant_buffer *b) {
    struct pipe_constant_buffer own;
    if (b && b->user_buffer) {
        const struct pipe_resource like = {.target = PIPE_BUFFER, .format = PIPE_FORMAT_R8_UNORM, .width0 = b->buffer_size + 64, .height0 = 1, .depth0 = 1,
                                           .array_size = 1, .bind = PIPE_BIND_CONSTANT_BUFFER};
        void *memory = aligned_alloc(4096, (b->buffer_size + 64 + 4095) & ~4095u);
        memcpy(memory, (const char *)b->user_buffer + b->buffer_offset, b->buffer_size);
        own = (struct pipe_constant_buffer){.buffer = c->screen->resource_from_user_memory(c->screen, &like, memory), .buffer_size = (b->buffer_size + 15) & ~15u};
        b = &own;
    } else if (b) {
        own = *b, own.buffer_size = (b->buffer_size + 15) & ~15u, b = &own; /* the GPU too counts in 16 bytes; llvmpipe in 4 */
    }
    set_constants(c, stage, index, b);
}
/* What Panfrost's Gallium driver does to a shader itself, and llvmpipe expects to be done */
static bool position(nir_builder *b, nir_intrinsic_instr *in, void *data) { /* an input for llvmpipe, a system value for Panfrost */
    if (in->intrinsic != nir_intrinsic_load_frag_coord) return false;
    nir_variable **var = data;
    if (!*var) *var = nir_create_variable_with_location(b->shader, nir_var_shader_in, VARYING_SLOT_POS, glsl_vec4_type());
    b->cursor = nir_before_instr(&in->instr);
    nir_def_replace(&in->def, nir_load_var(b, *var));
    return true;
}
static void lower(struct pipe_screen *screen, nir_shader *nir) {
    if (nir->info.stage == MESA_SHADER_COMPUTE) {
        const struct nir_lower_compute_system_values_options none = {0};
        NIR_PASS(_, nir, nir_lower_compute_system_values, &none);
    } else if (!nir->info.io_lowered) {
        nir_variable *var = NULL;
        if (nir->info.stage == MESA_SHADER_FRAGMENT) {
            nir->info.fs.pixel_center_integer = true; /* as Panfrost gives it: the shader has got the way to the middle */
            NIR_PASS(_, nir, nir_shader_intrinsics_pass, position, nir_metadata_control_flow, &var);
            nir_assign_io_var_locations(nir, nir_var_shader_in);
        } else nir_assign_io_var_locations(nir, nir_var_shader_out);
    }
    if (getenv("PRINT_NIR")) nir_print_shader(nir, stderr);
    screen->finalize_nir(screen, nir, true);
    if (getenv("PRINT_NIR")) nir_print_shader(nir, stderr);
    BITSET_ZERO(nir->info.images_used), BITSET_ZERO(nir->info.textures_used), BITSET_ZERO(nir->info.samplers_used);
    for (unsigned i = 0; i < nir->info.num_images; i++) BITSET_SET(nir->info.images_used, i);
    nir_foreach_function_impl(impl, nir) nir_foreach_block(block, impl) nir_foreach_instr(instr, block) {
        if (instr->type != nir_instr_type_tex) continue;
        BITSET_SET(nir->info.textures_used, nir_instr_as_tex(instr)->texture_index);
        BITSET_SET(nir->info.samplers_used, nir_instr_as_tex(instr)->sampler_index);
    }
}
static void *(*make_fs)(struct pipe_context *, const struct pipe_shader_state *), *(*make_vs)(struct pipe_context *, const struct pipe_shader_state *);
static void *(*make_cs)(struct pipe_context *, const struct pipe_compute_state *);
static void *fs(struct pipe_context *c, const struct pipe_shader_state *s) { return lower(c->screen, s->ir.nir), make_fs(c, s); }
static void *vs(struct pipe_context *c, const struct pipe_shader_state *s) { return lower(c->screen, s->ir.nir), make_vs(c, s); }
static void *cs(struct pipe_context *c, const struct pipe_compute_state *s) { return lower(c->screen, (nir_shader *)s->prog), make_cs(c, s); }
static struct pipe_context *(*make_context)(struct pipe_screen *, void *, unsigned);
static void link_nothing(struct pipe_context *c, void **states) { (void)c, (void)states; }
static struct pipe_context *context(struct pipe_screen *screen, void *data, unsigned flags) {
    struct pipe_context *c = make_context(screen, data, flags);
    if (c && !c->link_shader) c->link_shader = link_nothing;
    if (c) c->get_compute_state_info = state_info, set_constants = c->set_constant_buffer, c->set_constant_buffer = constants,
                 make_fs = c->create_fs_state, c->create_fs_state = fs, make_vs = c->create_vs_state, c->create_vs_state = vs,
                 make_cs = c->create_compute_state, c->create_compute_state = cs;
    return c;
}
struct pipe_screen *panfrost_drm_screen_create(int fd, const struct pipe_screen_config *config) {
    (void)fd, (void)config;
    struct pipe_screen *s = llvmpipe_create_screen(null_sw_create());
    if (!s) return NULL;
    make_context = s->context_create;
    s->context_create = context, s->resource_from_handle = from_handle;
    *(unsigned *)&s->compute_caps.max_threads_per_block = 256;
    return s;
}
/* The translator asks for the compiler's options before anything else */
struct mf_device;
const struct nir_shader_compiler_options *mf_nir_options(struct mf_device *device) {
    (void)device;
    static struct pipe_screen *screen;
    if (!screen) screen = llvmpipe_create_screen(null_sw_create());
    return screen->nir_options[MESA_SHADER_COMPUTE];
}
void panfrost_context_reinit(void *context) { (void)context; }

int malum_drm_open(void) { return 1000; }
int malum_drm_open_conn(uint32_t connection) { (void)connection; return 1000; }
int malum_drm_wrap_kernel_bo(uint32_t handle, uint64_t bytes, int cached) {
    (void)cached;
    return handle && handle < count && bytes <= bos[handle].size ? (int)handle : -1;
}
void malum_drm_forget_kernel_bo(uint32_t handle) { (void)handle; }
void malum_drm_drop_unimported_token(int token) { (void)token; }
int malum_drm_bo_sync(uint32_t handle, uint64_t offset, uint64_t length, uint32_t operation) { (void)handle, (void)offset, (void)length, (void)operation; return 0; }
int malum_drm_surface_writing(uint32_t surface, int step) { (void)surface, (void)step; return 0; }
int malum_drm_surfaces_wait(const uint32_t *surfaces, unsigned n, unsigned us) { (void)surfaces, (void)n, (void)us; return 0; }
int malum_drm_check_submission(int fence_ok) { return fence_ok ? 0 : -5; }
int malum_drm_clear_loss(void) { return 0; }
int malum_drm_submission_failed(void) { return 0; }
int malum_drm_idle(void) { return 0; }
int malum_drm_syncobj_lost(uint32_t handle) { (void)handle; return 0; }
