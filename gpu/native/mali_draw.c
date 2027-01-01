/* SPDX-License-Identifier: MIT */
/* Draws and render passes. Position and varyings come from the vertex function by the hardware's own way for this generation: one job shades
 * the vertices, puts them in the tiler's heap and sorts the triangles into tiles. A second kind of job then shades the tiles. */
#include "mali_jobs_private.h"

#include <math.h>
#include <string.h>

#include "pan_earlyzs.h"
#include "pan_format.h"
#include "pan_props.h"
#include "pan_shader.h"
#include "pan_util.h"
#include "panfrost/model/pan_model.h"

bool mali_pass_begin(struct mali_chain *c, struct mali_pass *p) {
    const struct mali_ptr heap = MALI_TAKE(c->pool, TILER_HEAP), at = MALI_TAKE(c->pool, TILER_CONTEXT);
    if (!heap.gpu || !at.gpu) return false;
    struct mali_tiler_heap_packed h;
    pan_pack(&h, TILER_HEAP, v) v.size = p->heap_size, v.base = v.bottom = p->heap, v.top = p->heap + p->heap_size;
    memcpy(heap.cpu, &h, sizeof(h));
    struct mali_tiler_context_packed t;
    pan_pack(&t, TILER_CONTEXT, v) {
        v.hierarchy_mask = GENX(pan_select_tiler_hierarchy_mask)(p->width, p->height, c->gpu->tiler_levels, 0, p->heap_size);
        v.fb_width = p->width, v.fb_height = p->height, v.heap = heap.gpu;
        v.sample_pattern = MALI_SAMPLE_PATTERN_SINGLE_SAMPLED;
        v.first_provoking_vertex = true; /* as Metal */
    }
    memcpy(at.cpu, &t, sizeof(t));
    p->tiler = at.gpu;
    return true;
}

static uint64_t blend(struct mali_chain *c, const struct mali_pass *p) {
    const unsigned n = MAX2(p->targets, 1);
    const struct mali_ptr at = mali_take(c->pool, n * pan_size(BLEND), pan_alignment(BLEND));
    for (unsigned i = 0; at.gpu && i < n; i++) {
        struct mali_blend_packed packed;
        const bool on = i < p->targets && p->target[i].pixels;
        const enum pipe_format format = p->target[i].texture.format;
        pan_pack(&packed, BLEND, v) {
            v.enable = on, v.internal.mode = on ? MALI_BLEND_MODE_OPAQUE : MALI_BLEND_MODE_OFF;
            if (!on) continue;
            v.srgb = util_format_is_srgb(format), v.round_to_fb_precision = true;
            v.equation.color_mask = 15;
            v.equation.rgb.a = MALI_BLEND_OPERAND_A_SRC, v.equation.rgb.b = MALI_BLEND_OPERAND_B_SRC, v.equation.rgb.c = MALI_BLEND_OPERAND_C_ZERO;
            v.equation.alpha.a = MALI_BLEND_OPERAND_A_SRC, v.equation.alpha.b = MALI_BLEND_OPERAND_B_SRC, v.equation.alpha.c = MALI_BLEND_OPERAND_C_ZERO;
            v.internal.fixed_function.num_comps = 4, v.internal.fixed_function.rt = i;
            v.internal.fixed_function.conversion.memory_format = GENX(pan_dithered_format_from_pipe_format)(format, false);
        }
        memcpy((struct mali_blend_packed *)at.cpu + i, &packed, sizeof(packed));
    }
    return at.gpu;
}

static const uint8_t MODE[] = {[MESA_PRIM_POINTS] = MALI_DRAW_MODE_POINTS, [MESA_PRIM_LINES] = MALI_DRAW_MODE_LINES, [MESA_PRIM_LINE_STRIP] = MALI_DRAW_MODE_LINE_STRIP,
                               [MESA_PRIM_TRIANGLES] = MALI_DRAW_MODE_TRIANGLES, [MESA_PRIM_TRIANGLE_STRIP] = MALI_DRAW_MODE_TRIANGLE_STRIP}; /* all that Metal has */

unsigned mali_draw(struct mali_chain *c, struct mali_pass *p, const struct mali_draw *d) {
    const struct mali_function *v = d->vertex->function, *f = d->fragment->function;
    if (!d->count || !d->instances || !d->vertex->descriptor) return MALI_NOTHING;
    const float *const view = d->viewport;
    /* pixels that are in the viewport, the scissor and the target */
    const float left = MAX2(floorf(MIN2(view[0], view[0] + view[2])), 0), top = MAX2(floorf(MIN2(view[1], view[1] + view[3])), 0);
    const uint32_t x0 = MAX2((uint32_t)left, d->scissor[0]), y0 = MAX2((uint32_t)top, d->scissor[1]);
    const uint32_t x1 = MIN3((uint32_t)MAX2(ceilf(MAX2(view[0], view[0] + view[2])), 0), d->scissor[0] + d->scissor[2], p->width);
    const uint32_t y1 = MIN3((uint32_t)MAX2(ceilf(MAX2(view[1], view[1] + view[3])), 0), d->scissor[1] + d->scissor[3], p->height);
    if (x0 >= x1 || y0 >= y1) return MALI_NOTHING;

    const float scale[3] = {view[2] / 2, -view[3] / 2, view[5] - view[4]}, offset[3] = {view[0] + view[2] / 2, view[1] + view[3] / 2, view[4]};
    uint32_t *const system = d->vertex_words + MALI_WORD_SYSTEM;
    memcpy(system + 4 * MALI_SYSTEM_VIEWPORT_SCALE, scale, 12), memcpy(system + 4 * MALI_SYSTEM_VIEWPORT_OFFSET, offset, 12);
    const uint32_t vertex[4] = {0, d->first, d->first_instance, 0}; /* the hardware's vertex numbers have 'first' in them already, instances start at 0 */
    memcpy(system + 4 * MALI_SYSTEM_VERTEX, vertex, 16), system[4 * MALI_SYSTEM_VERTICES] = d->count;

    const bool shades = d->fragment->descriptor, varying = shades && d->vertex->varying, points = d->mode == MESA_PRIM_POINTS;
    struct MALI_SHADER_ENVIRONMENT position = {0}, attributes, pixels = {0};
    const struct mali_ptr job = MALI_TAKE(c->pool, MALLOC_VERTEX_JOB), depth = MALI_TAKE(c->pool, DEPTH_STENCIL);
    const uint64_t blends = blend(c, p);
    if (!job.gpu || !depth.gpu || !blends || !mali_environment(c, &position, v, points ? d->vertex->descriptor : d->vertex->plain, d->tables, d->vertex_words, NULL)) return 0;
    if (shades && !mali_environment(c, &pixels, f, d->fragment->descriptor, d->tables, d->fragment_words, NULL)) return 0;
    attributes = position, attributes.shader = d->vertex->varying;

    struct mali_depth_stencil_packed z;
    pan_pack(&z, DEPTH_STENCIL, s) { /* no depth buffer yet: everything passes */
        s.depth_function = MALI_FUNC_ALWAYS, s.front_compare_function = s.back_compare_function = MALI_FUNC_ALWAYS;
        s.depth_source = shades ? pan_depth_source(&f->info) : MALI_DEPTH_SOURCE_FIXED_FUNCTION;
    }
    memcpy(depth.cpu, &z, sizeof(z));

    struct mali_malloc_vertex_job_packed packed;
    memset(&packed, 0, sizeof(packed));
#define SECTION(S, v_) pan_section_pack(&packed, MALLOC_VERTEX_JOB, S, v_)
    SECTION(PRIMITIVE, s) {
        s.draw_mode = MODE[d->mode];
        s.point_size_array_format = points && v->info.vs.writes_point_size ? MALI_POINT_SIZE_ARRAY_FORMAT_FP16 : MALI_POINT_SIZE_ARRAY_FORMAT_NONE;
        s.primitive_index_enable = shades && f->info.fs.reads_primitive_id;
        s.allow_rotating_primitives = false; /* only when nobody reads flat inputs: with real linking */
        s.primitive_restart = d->index != MALI_NO_INDEX; /* always on in Metal */
        s.index_type = d->index == MALI_INDEX_16 ? MALI_INDEX_TYPE_UINT16 : d->index ? MALI_INDEX_TYPE_UINT32 : MALI_INDEX_TYPE_NONE;
        s.index_count = d->count, s.base_vertex_offset = d->first, s.secondary_shader = varying;
    }
    SECTION(INSTANCE_COUNT, s) s.count = d->instances;
    SECTION(ALLOCATION, s) {
        s.vertex_packet_stride = 16 + (varying ? v->varyings.generic_size_B : 0);
        s.vertex_attribute_stride = varying ? v->varyings.generic_size_B : 0;
    }
    SECTION(TILER, s) s.address = p->tiler;
    SECTION(SCISSOR, s) s.scissor_minimum_x = x0, s.scissor_minimum_y = y0, s.scissor_maximum_x = x1 - 1, s.scissor_maximum_y = y1 - 1;
    SECTION(PRIMITIVE_SIZE, s) s.fixed_sized = 1;
    SECTION(INDICES, s) s.address = d->index ? d->indices : 0;
    SECTION(DRAW, s) {
        s.flags_0.cull_front_face = d->cull_front, s.flags_0.cull_back_face = d->cull_back, s.flags_0.front_face_ccw = d->front_counterclockwise;
        s.flags_1.sample_mask = 0xffff;
        s.vertex_array.packet = true;
        s.minimum_z = CLAMP(MIN2(view[4], view[5]), 0, 1), s.maximum_z = CLAMP(MAX2(view[4], view[5]), 0, 1);
        s.depth_stencil = depth.gpu;
        s.flags_0.overdraw_alpha0 = s.flags_0.overdraw_alpha1 = true;
        if (shades) {
            const struct pan_earlyzs_state early = pan_earlyzs_get(pan_earlyzs_analyze(&f->info, PAN_ARCH), false, false, true, PAN_EARLYZS_ZS_TILEBUF_NOT_READ);
            s.flags_0.pixel_kill_operation = early.kill, s.flags_0.zs_update_operation = early.update;
            uint32_t written = f->info.outputs_written >> FRAG_RESULT_DATA0, there = 0;
            for (unsigned i = 0; i < p->targets; i++) there |= (p->target[i].pixels != 0) << i;
            /* a pixel may make those below it superfluous only if it covers them in every target */
            s.flags_0.allow_forward_pixel_to_kill = f->info.fs.can_fpk && !(there & ~written);
            s.flags_0.allow_forward_pixel_to_be_killed = !f->info.writes_global;
            s.flags_0.evaluate_per_sample = f->info.fs.sample_shading;
            s.flags_0.shader_modifies_coverage = f->info.fs.writes_coverage || f->info.fs.can_discard;
            s.flags_1.render_target_mask = written & there;
            s.blend = blends, s.blend_count = MAX2(p->targets, 1);
            s.shader = pixels;
        } else {
            s.flags_0.pixel_kill_operation = s.flags_0.zs_update_operation = MALI_PIXEL_KILL_FORCE_EARLY;
            s.flags_0.allow_forward_pixel_to_kill = s.flags_0.allow_forward_pixel_to_be_killed = true;
        }
    }
    SECTION(POSITION, s) s = position;
    if (varying) SECTION(VARYING, s) s = attributes;
#undef SECTION
    memcpy(job.cpu, &packed, sizeof(packed));
    return mali_add(c, job, MALI_JOB_TYPE_MALLOC_VERTEX, d->after);
}

uint64_t mali_pass_end(struct mali_chain *c, struct mali_pass *p) {
    const struct pan_model *model = pan_get_model(0x90930000u, 0, c->gpu->cores, 0);
    static const unsigned char same[4] = {PIPE_SWIZZLE_X, PIPE_SWIZZLE_Y, PIPE_SWIZZLE_Z, PIPE_SWIZZLE_W};
    struct pan_image_view view[8] = {0};
    struct mali_image image[8];
    struct pan_fb_info fb = {
        .width = p->width, .height = p->height, .nr_samples = 1, .rt_count = p->targets, .first_provoking_vertex = true,
        .draw_extent = {0, 0, p->width - 1, p->height - 1}, .frame_bounding_box = {0, 0, p->width - 1, p->height - 1},
        .sample_positions = c->gpu->sample_positions,
        .tile_buf_budget = pan_query_optimal_tib_size(PAN_ARCH, model), .z_tile_buf_budget = pan_query_optimal_z_tib_size(PAN_ARCH, model),
    };
    for (unsigned i = 0; i < p->targets; i++) {
        const struct mali_target *t = &p->target[i];
        if (!t->pixels) continue;
        if (!mali_image_make(&t->texture, t->pixels, &image[i])) return 0;
        view[i] = (struct pan_image_view){.format = t->texture.format, .dim = MALI_TEXTURE_DIMENSION_2D, .first_level = t->level, .last_level = t->level,
                                          .first_layer_or_z_slice = t->layer, .last_layer_or_z_slice = t->layer, .planes = {{&image[i].image, 0}}, .nr_samples = 1};
        memcpy(view[i].swizzle, same, 4);
        fb.rts[i].view = &view[i], fb.rts[i].clear = t->clear, fb.rts[i].discard = !t->store;
        union pipe_color_union color;
        memcpy(color.f, t->color, 16);
        if (t->clear) pan_pack_color(GENX(pan_blendable_formats), fb.rts[i].clear_value, &color, t->texture.format, false);
    }
    GENX(pan_select_tile_size)(&fb);
    const unsigned rts = MAX2(p->targets, 1), size = pan_size(FRAMEBUFFER) + rts * pan_size(RENDER_TARGET);
    const struct mali_ptr at = mali_take(c->pool, size, pan_alignment(FRAMEBUFFER)), job = MALI_TAKE(c->pool, FRAGMENT_JOB);
    if (!at.gpu || !job.gpu) return 0;
    _Alignas(64) uint8_t bytes[1024] = {0};
    const struct pan_fbd_descs out = {.fbd = (void *)bytes, .rts = (void *)(bytes + pan_size(FRAMEBUFFER))};
    const struct pan_tiler_context tiler = {.valhall.desc = p->tiler};
    const struct pan_tls_info none = {0};
    const uint64_t tagged = at.gpu | GENX(pan_emit_fbd)(&fb, 0, &none, &tiler, &out);
    memcpy(at.cpu, bytes, size);
    struct mali_fragment_job_packed packed;
    memset(&packed, 0, sizeof(packed));
    GENX(pan_emit_fragment_job_payload)(&fb, tagged, &packed);
    pan_section_pack(&packed, FRAGMENT_JOB, HEADER, h) h.type = MALI_JOB_TYPE_FRAGMENT, h.index = 1;
    memcpy(job.cpu, &packed, sizeof(packed));
    return job.gpu;
}
