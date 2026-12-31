/* SPDX-License-Identifier: MIT */
/* The desktop's pictures on the Astro's panel, drawn by the GPU. The plug-in tells what WindowServer has drawn (mali_picture_commit), and
 * a thread of it waits for swaps and shows them (mali_swap_wait, mali_swap_show). The interface is that of pull request 107, for its
 * late_completion.inc. This is another implementation, for Malum's merged kernel calls and for a panel that stands on its side.
 *
 * A picture is drawn into the panel's memory with a shader that turns it by 90 degrees and fits it to the panel. The draw is queued behind everything that
 * WindowServer has committed. If anything here fails, the kernel copies the picture with the CPU (kext/astro_display.cpp). */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "compiler/nir/nir_builder.h"
#include "drm-uapi/drm_fourcc.h"
#include "frontend/winsys_handle.h"
#include "mali_gallium_present.h"
#include "mali_gallium_queue.h"
#include "malum_drm_internal.h"
#include "util/format/u_format.h"
#include "util/u_inlines.h"
#include "xf86drm.h"

#include "../../boot/picture.h"

#define PANEL_W PANEL_SHORT
#define PANEL_H PANEL_LONG
#define PICTURE_BUFFER (MALUM_MALI_BO_UNMAPPED | 1u << 4) /* kPictureFlags in kext/build.py */

int malum_drm_wrap_kernel_bo(uint32_t kernel_handle, uint64_t size_bytes, int cached);
void malum_drm_drop_unimported_token(int prime_token);

/* ---- What was committed: the last pictures of the last surfaces, newest first ---- */

#define FRAMES 4u
static struct {
    pthread_mutex_t lock;
    struct mali_frame frame[FRAMES];
    unsigned count;
} committed = {.lock = PTHREAD_MUTEX_INITIALIZER};

static bool take_locked(uint32_t surface, struct mali_frame *f) {
    for (unsigned i = 0; i < committed.count; ++i) {
        if (committed.frame[i].picture.surface_id != surface) continue;
        *f = committed.frame[i];
        memmove(&committed.frame[i], &committed.frame[i + 1u], (--committed.count - i) * sizeof(*f));
        return true;
    }
    return false;
}

/* Returns a texture that has to be released, without the lock */
static void *put_locked(const struct mali_frame *f) {
    void *old = committed.count == FRAMES ? committed.frame[--committed.count].texture : NULL;
    memmove(&committed.frame[1], &committed.frame[0], committed.count++ * sizeof(*f));
    committed.frame[0] = *f;
    return old;
}

void mali_picture_commit(const struct mali_picture *p, void *texture, void *commit, const uint32_t *failed, const struct mali_show *with) {
    struct mali_frame f = {.picture = *p, .texture = texture}, old = {0};
    (void)failed;
    memset(f.picture.source_failed, 0, sizeof(f.picture.source_failed));
    pthread_mutex_lock(&committed.lock);
    if (take_locked(p->surface_id, &old) && !old.commits[0]) f.picture.gpu_clean &= old.picture.gpu_clean; /* not shown yet: the CPU may have drawn a part of it */
    void *const dropped = put_locked(&f);
    pthread_mutex_unlock(&committed.lock);
    if (old.texture) with->release(old.texture);
    if (dropped) with->release(dropped);
    with->release(commit);
}

/* WindowServer may swap to it again */
static void give_back(struct mali_frame *f, const struct mali_show *with) {
    struct mali_frame newer;
    void *dropped = f->texture;
    f->commits[0] = f; /* only a mark: it was shown */
    pthread_mutex_lock(&committed.lock);
    if (take_locked(f->picture.surface_id, &newer))
        (void)put_locked(&newer);
    else
        dropped = put_locked(f);
    pthread_mutex_unlock(&committed.lock);
    if (dropped) with->release(dropped);
}

/* ---- Drawing ---- */

static struct {
    struct pipe_resource *plane[PICTURES];
    void *vs, *fs;
    bool refused;
} panel; /* only on the thread that has the Gallium context */

static struct pipe_resource *plane_locked(struct mali_ctx *ctx, unsigned n) {
    if (panel.plane[n]) return panel.plane[n];
    const uint64_t in[2] = {n, PICTURE_BUFFER};
    uint64_t out[3] = {0};
    uint32_t count = 3;
    if (malum_drm_call_scalar(ctx->conn, MALUM_MALI_BO_ALLOC, in, 2, out, &count)) return NULL;
    const int token = malum_drm_wrap_kernel_bo((uint32_t)out[0], out[2], 1);
    if (token < 0) return NULL;
    const struct pipe_resource wanted = {.target = PIPE_TEXTURE_2D, .format = PIPE_FORMAT_B8G8R8A8_UNORM, .width0 = PANEL_W, .height0 = PANEL_H, .depth0 = 1, .array_size = 1,
                                         .bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SCANOUT | PIPE_BIND_SHARED};
    struct winsys_handle handle = {.type = WINSYS_HANDLE_TYPE_FD, .handle = (unsigned)token, .stride = PICTURE_PITCH, .modifier = DRM_FORMAT_MOD_LINEAR};
    panel.plane[n] = ctx->screen->resource_from_handle(ctx->screen, &wanted, &handle, 0);
    if (!panel.plane[n]) malum_drm_drop_unimported_token(token);
    return panel.plane[n];
}

static void *shader_locked(struct mali_ctx *ctx, mesa_shader_stage stage) {
    nir_builder b = nir_builder_init_simple_shader(stage, ctx->screen->nir_options[stage], "astro_panel");
    if (stage == MESA_SHADER_VERTEX) { /* one triangle around the whole panel */
        nir_def *const id = nir_load_vertex_id(&b);
        nir_def *const x = nir_bcsel(&b, nir_ieq_imm(&b, id, 1), nir_imm_float(&b, 3.0f), nir_imm_float(&b, -1.0f));
        nir_def *const y = nir_bcsel(&b, nir_ieq_imm(&b, id, 2), nir_imm_float(&b, 3.0f), nir_imm_float(&b, -1.0f));
        nir_variable *const out = nir_create_variable_with_location(b.shader, nir_var_shader_out, VARYING_SLOT_POS, glsl_vec4_type());
        nir_store_var(&b, out, nir_vec4(&b, x, y, nir_imm_float(&b, 0.0f), nir_imm_float(&b, 1.0f)), 0xf);
    } else { /* macOS's top is the panel's right edge: turn() in kext/astro_display.cpp */
        nir_def *const corner = nir_load_frag_coord(&b); /* Panfrost gives whole numbers. The middle of the pixel is half a pixel further */
        nir_def *const x = nir_fadd_imm(&b, nir_channel(&b, corner, 0), 0.5), *const y = nir_fadd_imm(&b, nir_channel(&b, corner, 1), 0.5);
        nir_def *const from = nir_vec2(&b, nir_fmul_imm(&b, y, 1.0 / PANEL_H), nir_fsub(&b, nir_imm_float(&b, 1.0f), nir_fmul_imm(&b, x, 1.0 / PANEL_W)));
        nir_def *const color = nir_build_tex(&b, nir_texop_txl, .coord = from, .lod = nir_imm_float(&b, 0.0f), .texture_index = 0, .sampler_index = 0, .dim = GLSL_SAMPLER_DIM_2D, .dest_type = nir_type_float32);
        nir_variable *const out = nir_create_variable_with_location(b.shader, nir_var_shader_out, FRAG_RESULT_DATA0, glsl_vec4_type());
        nir_store_var(&b, out, nir_vector_insert_imm(&b, color, nir_imm_float(&b, 1.0f), 3), 0xf);
        BITSET_SET(b.shader->info.textures_used, 0);
        BITSET_SET(b.shader->info.samplers_used, 0);
    }
    b.shader->info.io_lowered = false;
    b.shader->info.first_ubo_is_default_ubo = true; /* there is none. Mesa asks for it */
    nir_shader_gather_info(b.shader, b.impl);
    const struct pipe_shader_state state = {.type = PIPE_SHADER_IR_NIR, .ir.nir = b.shader};
    return stage == MESA_SHADER_VERTEX ? ctx->pipe->create_vs_state(ctx->pipe, &state) : ctx->pipe->create_fs_state(ctx->pipe, &state);
}

static bool shaders_locked(struct mali_ctx *ctx) {
    if (panel.vs && panel.fs) return true;
    if (panel.refused) return false;
    panel.vs = shader_locked(ctx, MESA_SHADER_VERTEX);
    panel.fs = shader_locked(ctx, MESA_SHADER_FRAGMENT);
    if (!panel.vs || !panel.fs) return panel.refused = true, false;
    void *handles[MESA_SHADER_MESH_STAGES] = {[MESA_SHADER_VERTEX] = panel.vs, [MESA_SHADER_FRAGMENT] = panel.fs};
    ctx->pipe->link_shader(ctx->pipe, handles);
    return true;
}

static bool draw_locked(struct mali_ctx *ctx, struct pipe_resource *to, struct pipe_resource *from, enum pipe_format format, bool same_size) {
    struct pipe_context *const pipe = ctx->pipe;
    struct cso_context *const cso = ctx->cso;
    const struct pipe_sampler_view wanted = {.target = PIPE_TEXTURE_2D, .format = util_format_linear(format) /* the panel gets what is stored, also through an sRGB view */, .swizzle_r = PIPE_SWIZZLE_X, .swizzle_g = PIPE_SWIZZLE_Y, .swizzle_b = PIPE_SWIZZLE_Z,
                                             .swizzle_a = PIPE_SWIZZLE_W};
    struct pipe_sampler_view *view = pipe->create_sampler_view(pipe, from, &wanted);
    if (!view) return false;

    struct pipe_framebuffer_state fb = {.width = PANEL_W, .height = PANEL_H, .nr_cbufs = 1};
    fb.cbufs[0].texture = to;
    fb.cbufs[0].format = PIPE_FORMAT_B8G8R8A8_UNORM;
    struct pipe_blend_state blend = {0};
    blend.rt[0].colormask = PIPE_MASK_RGBA;
    const struct pipe_rasterizer_state rast = {.half_pixel_center = 1, .clip_halfz = 1, .depth_clip_near = 1, .depth_clip_far = 1, .line_width = 1.0f, .point_size = 1.0f};
    const struct pipe_depth_stencil_alpha_state dsa = {0};
    const struct pipe_viewport_state vp = {.scale = {PANEL_W / 2.0f, PANEL_H / 2.0f, 1.0f}, .translate = {PANEL_W / 2.0f, PANEL_H / 2.0f, 0.0f}};
    const struct cso_velems_state none = {0};
    /* Smoothing costs time with 16-bit colours, and changes nothing if each pixel has one of its own */
    const unsigned filter = same_size ? PIPE_TEX_FILTER_NEAREST : PIPE_TEX_FILTER_LINEAR;
    const struct pipe_sampler_state sampler = {.wrap_s = PIPE_TEX_WRAP_CLAMP_TO_EDGE, .wrap_t = PIPE_TEX_WRAP_CLAMP_TO_EDGE, .wrap_r = PIPE_TEX_WRAP_CLAMP_TO_EDGE,
                                              .min_img_filter = filter, .mag_img_filter = filter, .min_mip_filter = PIPE_TEX_MIPFILTER_NONE};
    const struct pipe_sampler_state *samplers[1] = {&sampler};

    cso_set_framebuffer(cso, &fb);
    cso_set_sample_mask(cso, ~0u);
    if (pipe->invalidate_resource) pipe->invalidate_resource(pipe, to); /* all of it is drawn: nothing to load */
    cso_set_vertex_shader_handle(cso, panel.vs);
    cso_set_fragment_shader_handle(cso, panel.fs);
    cso_set_blend(cso, &blend);
    cso_set_rasterizer(cso, &rast);
    cso_set_depth_stencil_alpha(cso, &dsa);
    cso_set_viewport(cso, &vp);
    cso_set_vertex_buffers_and_elements(cso, &none, 0, false, NULL);
    pipe->set_sampler_views(pipe, MESA_SHADER_FRAGMENT, 0, 1, 0, &view);
    cso_set_samplers(cso, MESA_SHADER_FRAGMENT, 1, samplers);

    const struct pipe_draw_info info = {.mode = MESA_PRIM_TRIANGLES, .instance_count = 1, .max_index = ~0u};
    const struct pipe_draw_start_count_bias range = {.count = 3};
    cso->draw_vbo(pipe, &info, 0, NULL, &range, 1);

    pipe->set_sampler_views(pipe, MESA_SHADER_FRAGMENT, 0, 0, 1, NULL);
    pipe_sampler_view_reference(&view, NULL);
    cso_set_vertex_shader_handle(cso, NULL);
    cso_set_fragment_shader_handle(cso, NULL);
    const struct pipe_framebuffer_state empty = {0};
    cso_set_framebuffer(cso, &empty);
    return true;
}

struct showing {
    struct mali_job job;
    struct mfcs_texture from;
    unsigned plane;
};

static int encode(void *arg) {
    struct showing *const s = arg;
    struct mali_ctx *const ctx = mali_ctx_get();
    mali_sync_add_texture(&s->job.sync, &s->from, false);
    if (!mali_queue_admit(ctx, &s->job)) return -1;
    struct pipe_resource *const to = shaders_locked(ctx) ? plane_locked(ctx, s->plane) : NULL;
    bool in_place = false;
    struct pipe_resource *from = to ? mali_wrap_texture_2d(ctx, &s->from, &in_place) : NULL;
    const bool drawn = from && in_place && draw_locked(ctx, to, from, from->format, s->from.width == PANEL_H && s->from.height == PANEL_W);
    if (drawn) mali_queue_submit(ctx, &s->job, NULL);
    else mali_queue_cancel(ctx, &s->job);
    pipe_resource_reference(&from, NULL);
    mali_ctx_unlock(ctx);
    return drawn ? 1 : -1;
}

static bool draw(uint32_t conn, const struct mali_picture *p, unsigned plane) {
    static struct showing s; /* large, and there is one thread */
    struct mali_ctx *const ctx = mali_ctx_get();
    if (plane >= PICTURES || !p->width || !p->height || !p->handle || !mali_ctx_init(conn)) return false;
    memset(&s, 0, sizeof(s));
    s.plane = plane;
    s.from = (struct mfcs_texture){.handle = p->handle, .offset = p->offset, .width = p->width, .height = p->height, .pitch = p->pitch, .pixel_format = p->pixel_format,
                                   .kind = MFCS_TEX_2D, .layers = 1, .levels = 1, .gpu_clean = p->gpu_clean, .surface_id = p->surface_id};
    mali_batch_drain();
    if (mali_gpu_call(encode, &s) != 1) return false;
    const bool ok = mali_queue_wait(ctx, &s.job);
    return mali_queue_finish(ctx, &s.job) && ok;
}

/* ---- Swaps ---- */

/* On a connection of its own (rv_show_start), and beside every other call */
int mali_swap_wait(uint32_t conn, struct mali_swap *swap, uint32_t timeout_us) {
    const uint64_t in[2] = {swap->sequence, timeout_us};
    uint64_t out[2] = {0};
    uint32_t count = 2;
    const kern_return_t error = IOConnectCallScalarMethod(conn, MALUM_MALI_WAIT_SWAP, in, 2, out, &count);
    if (error == kIOReturnTimeout) return 0;
    if (error) return -1;
    swap->sequence = out[0];
    swap->surface = (uint32_t)out[1];
    return 1;
}

int mali_swap_show(uint32_t conn, struct mali_swap *swap, const struct mali_show *with) {
    struct mali_frame f = {0};
    pthread_mutex_lock(&committed.lock);
    const bool known = take_locked(swap->surface, &f);
    pthread_mutex_unlock(&committed.lock);
    if (!known && !with->find(swap->surface, &f)) return MALI_PICTURE_UNKNOWN; /* asking for the next swap says no to this one */

    const uint64_t in[1] = {swap->sequence};
    uint64_t out[7] = {0};
    uint32_t count = 7;
    bool shown = false;
    kern_return_t error = malum_drm_call_scalar(conn, MALUM_MALI_ACQUIRE_SCANOUT, in, 1, out, &count);
    if (!error) {
        const bool drawn = draw(conn, &f.picture, (unsigned)out[0]);
        const uint64_t done[2] = {out[1], drawn};
        shown = !malum_drm_call_scalar(conn, MALUM_MALI_FINISH_SCANOUT, done, 2, NULL, NULL) && drawn;
    }
    give_back(&f, with);
    return shown ? 1 : -1;
}
