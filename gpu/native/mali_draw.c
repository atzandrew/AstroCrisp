/* SPDX-License-Identifier: MIT */
/* Pipelines and draws. Position and varyings come from the vertex function by the hardware's own way for this generation: one job shades the
 * vertices, puts them in the tiler's heap and sorts the triangles into tiles. What the pixels get is the work of a second kind of job (mali_pass.c). */
#include "mali_jobs_private.h"

#include <math.h>
#include <string.h>

#include "pan_encoder.h"
#include "pan_format.h"
#include "pan_samples.h"
#include "pan_shader.h"
#include "pan_util.h"

/* ---- pipelines ---- */

static bool attributes(struct mali_pipeline *p, const struct mali_pipeline_info *info, struct mali_pool *descriptors) {
    const uint32_t used = info->vertex->air.vertex_input_mask;
    if (!(p->attributes = util_last_bit(used))) return true;
    const struct mali_ptr at = mali_take(descriptors, p->attributes * pan_size(ATTRIBUTE), pan_alignment(ATTRIBUTE));
    if (!at.gpu) return false;
    struct mali_attribute_packed packed[16];
    memset(packed, 0, sizeof(packed));
    u_foreach_bit(i, used) {
        const struct mali_attribute *const a = &info->attribute[i];
        if (!a->format) continue; /* reads as 0 */
        const struct mali_layout *const l = &info->layout[a->buffer];
        unsigned b = 0;
        while (b < p->buffers && p->buffer[b] != a->buffer) b++;
        if (b == p->buffers) p->buffer[b] = a->buffer, p->layout[b] = *l, p->buffers++;
        pan_pack(&packed[i], ATTRIBUTE, c) {
            c.table = MALI_TABLE_VERTEX_BUFFER, c.buffer_index = b;
            c.format = GENX(pan_format_from_pipe_format)(a->format)->hw, c.offset = a->offset;
            c.attribute_type = MALI_ATTRIBUTE_TYPE_1D, c.frequency = MALI_ATTRIBUTE_FREQUENCY_VERTEX;
            c.stride = l->step == MALI_STEP_CONSTANT ? 0 : l->stride;
            c.offset_enable = l->step == MALI_STEP_VERTEX;
            if (l->step != MALI_STEP_INSTANCE) continue;
            c.frequency = MALI_ATTRIBUTE_FREQUENCY_INSTANCE;
            const uint32_t rate = MAX2(l->rate, 1);
            if (util_is_power_of_two_nonzero(rate)) c.attribute_type = MALI_ATTRIBUTE_TYPE_1D_POT_DIVISOR, c.divisor_r = util_logbase2(rate);
            else c.attribute_type = MALI_ATTRIBUTE_TYPE_1D_NPOT_DIVISOR, c.divisor_d = pan_compute_npot_divisor(rate, &c.divisor_r, &c.divisor_e);
        }
    }
    memcpy(at.cpu, packed, p->attributes * sizeof(*packed));
    p->attribute = at.gpu;
    return true;
}

bool mali_pipeline_make(struct mali_pipeline *p, const struct mali_pipeline_info *info, struct mali_pool *code, struct mali_pool *descriptors) {
    const struct pan_shader_info *const f = &info->fragment->info;
    memset(p, 0, sizeof(*p));
    if (!mali_program_make(&p->vertex, info->vertex, code, descriptors) || !mali_program_make(&p->fragment, info->fragment, code, descriptors)) return false;
    if (!attributes(p, info, descriptors)) return false;
    p->samples = MAX2(info->fixed->samples, 1);

    const struct mali_ptr at = mali_take(descriptors, sizeof(p->blend_word), pan_alignment(BLEND));
    if (!at.gpu) return false;
    const uint32_t writes = p->fragment.descriptor ? (uint32_t)(f->outputs_written >> FRAG_RESULT_DATA0) & 255 : 0;
    uint32_t there = 0, all = 0; /* 'all': written whatever was there before */
    for (unsigned i = 0; i < 8; i++) {
        const enum pipe_format format = info->fixed->format[i];
        p->format[i] = format, there |= (format != 0) << i;
        struct pan_blend_equation e = {0};
        if (format) e = mali_blend_equation(info->fixed, i);
        const bool on = format && writes >> i & 1 && e.color_mask, in_code = on && mali_blends_in_code(format, e);
        if (in_code) e = (struct pan_blend_equation){.is_float = e.is_float, .color_mask = 15}; /* it writes the result */
        const bool opaque = pan_blend_is_opaque(e);
        p->written |= on << i, all |= (on && opaque && !in_code) << i;
        struct mali_blend_packed packed;
        pan_pack(&packed, BLEND, c) {
            c.enable = on, c.internal.mode = !on ? MALI_BLEND_MODE_OFF : opaque ? MALI_BLEND_MODE_OPAQUE : MALI_BLEND_MODE_FIXED_FUNCTION;
            if (!on) continue;
            c.srgb = util_format_is_srgb(format), c.round_to_fb_precision = true;
            c.load_destination = pan_blend_reads_dest(e);
            pan_blend_to_fixed_function_equation(e, &c.equation);
            c.internal.fixed_function.num_comps = 4, c.internal.fixed_function.rt = i;
            c.internal.fixed_function.conversion.memory_format = GENX(pan_dithered_format_from_pipe_format)(format, false);
        }
        if (on && pan_blend_constant_mask(e)) p->constant |= 1u << i;
        memcpy(p->blend_word[i], &packed, sizeof(packed));
        for (unsigned k = 0; k < 2 && format; k++) p->conversion[k][i] = GENX(pan_blend_get_internal_desc)(format, i, k ? 32 : 16, false) >> 32;
    }
    memcpy(at.cpu, p->blend_word, sizeof(p->blend_word));
    p->blend = at.gpu;

    p->rotates = true;
    if (!p->fragment.descriptor) return true;
    p->alpha_to_coverage = info->fixed->alpha_to_coverage && !mali_covers_in_code(info->fixed);
    p->shades = p->written || p->alpha_to_coverage || f->fs.sidefx || f->writes_global || f->fs.can_discard || f->fs.writes_depth || f->fs.writes_stencil || f->fs.writes_coverage;
    p->early = pan_earlyzs_analyze(f, PAN_ARCH);
    /* a pixel makes those below it superfluous only if it covers them in every target */
    p->kills = f->fs.can_fpk && !(there & ~all) && !p->alpha_to_coverage;
    p->rotates = !f->bifrost.uses_flat_shading;
    return true;
}

/* ---- what a draw brings with it ---- */

static uint64_t blending(struct mali_chain *c, const struct mali_pipeline *p, const float constant[4]) {
    if (!p->constant) return p->blend;
    const struct mali_ptr at = mali_take(c->descriptors, sizeof(p->blend_word), pan_alignment(BLEND));
    if (!at.gpu) return 0;
    uint32_t word[8][4];
    memcpy(word, p->blend_word, sizeof(word));
    u_foreach_bit(i, p->constant) word[i][0] |= (uint32_t)pan_pack_blend_constant(p->format[i], CLAMP(constant[3], 0, 1)) << 16;
    memcpy(at.cpu, word, sizeof(word));
    return at.gpu;
}

static const struct mali_depth NO_TEST = {.compare = 7, .front = {.compare = 7}, .back = {.compare = 7}};

static enum mali_stencil_op stencil_op(uint8_t metal) {
    static const uint8_t op[8] = {MALI_STENCIL_OP_KEEP, MALI_STENCIL_OP_ZERO, MALI_STENCIL_OP_REPLACE, MALI_STENCIL_OP_INCR_SAT, MALI_STENCIL_OP_DECR_SAT,
                                  MALI_STENCIL_OP_INVERT, MALI_STENCIL_OP_INCR_WRAP, MALI_STENCIL_OP_DECR_WRAP};
    return op[metal & 7];
}
static uint64_t depth_test(struct mali_chain *c, struct mali_pass *pass, const struct mali_draw *d, const struct mali_depth *z, const struct pan_shader_info *f) {
    struct mali_depth_key key;
    memset(&key, 0, sizeof(key));
    key.depth = z, key.clamp = d->clamp_depth, memcpy(key.reference, d->reference, 2);
    key.bias[0] = d->bias, key.bias[1] = d->bias_slope, key.bias[2] = d->bias_clamp;
    key.source = (f ? pan_depth_source(f) : MALI_DEPTH_SOURCE_FIXED_FUNCTION) | (f && f->fs.writes_stencil) << 4;
    if (pass->last.depth && !memcmp(&key, &pass->last.key, sizeof(key))) return pass->last.depth;
    const struct mali_ptr at = MALI_TAKE(c->descriptors, DEPTH_STENCIL);
    if (!at.gpu) return 0;
    struct mali_depth_stencil_packed packed;
    pan_pack(&packed, DEPTH_STENCIL, s) {
        s.depth_function = (enum mali_func)z->compare, s.depth_write_enable = z->write; /* the numbers are the same */
        s.depth_source = key.source & 15, s.stencil_from_shader = key.source >> 4;
        s.depth_cull_enable = !d->clamp_depth, s.depth_clamp_mode = d->clamp_depth ? MALI_DEPTH_CLAMP_MODE_BOUNDS : MALI_DEPTH_CLAMP_MODE_0_1;
        s.depth_bias_enable = d->bias || d->bias_slope;
        /* in steps of the format. For one without a fraction the hardware counts in halves */
        s.depth_units = d->bias * (pass->depth.pixels && !util_format_is_float(pass->depth.texture.format) ? 2 : 1);
        s.depth_factor = d->bias_slope, s.depth_bias_clamp = d->bias_clamp;
        s.stencil_test_enable = z->stencil;
        s.front_compare_function = (enum mali_func)z->front.compare, s.back_compare_function = (enum mali_func)z->back.compare;
        s.front_stencil_fail = stencil_op(z->front.fail), s.front_depth_fail = stencil_op(z->front.depth_fail), s.front_depth_pass = stencil_op(z->front.pass);
        s.back_stencil_fail = stencil_op(z->back.fail), s.back_depth_fail = stencil_op(z->back.depth_fail), s.back_depth_pass = stencil_op(z->back.pass);
        s.front_value_mask = z->front.read, s.back_value_mask = z->back.read, s.front_write_mask = z->front.write, s.back_write_mask = z->back.write;
        s.front_reference_value = d->reference[0], s.back_reference_value = d->reference[1];
    }
    memcpy(at.cpu, &packed, sizeof(packed));
    pass->last.key = key;
    return pass->last.depth = at.gpu;
}

/* The tables of a vertex function that has attributes: the device's textures and samplers, the pipeline's attributes, and this draw's buffers */
static uint64_t fetch(struct mali_chain *c, const struct mali_pipeline *p, const struct mali_draw *d) {
    struct { struct mali_resource_packed table[4]; struct mali_buffer_packed buffer[16]; } all;
    const unsigned size = sizeof(all.table) + p->buffers * sizeof(all.buffer[0]);
    const struct mali_ptr at = mali_take(c->descriptors, size, pan_alignment(RESOURCE));
    if (!at.gpu) return 0;
    memset(all.table, 0, sizeof(all.table));
    memcpy(all.table, d->tables->entry, sizeof(d->tables->entry));
    pan_pack(&all.table[MALI_TABLE_ATTRIBUTE], RESOURCE, r) r.address = p->attribute, r.size = p->attributes * (uint64_t)pan_size(ATTRIBUTE);
    if (p->buffers) pan_pack(&all.table[MALI_TABLE_VERTEX_BUFFER], RESOURCE, r) r.address = at.gpu + sizeof(all.table), r.size = p->buffers * (uint64_t)pan_size(BUFFER);
    for (unsigned i = 0; i < p->buffers; i++) {
        uint64_t address, skip = 0;
        memcpy(&address, &d->vertex_words[MALI_WORD_BUFFER + 2 * p->buffer[i]], 8);
        uint32_t bytes = !address || address >> 63 ? 0 : d->vertex_size ? d->vertex_size[p->buffer[i]] : UINT32_MAX;
        if (p->layout[i].step == MALI_STEP_INSTANCE) skip = (uint64_t)d->first_instance * p->layout[i].stride; /* the hardware counts instances from 0 */
        bytes = bytes == UINT32_MAX ? bytes : skip < bytes ? bytes - (uint32_t)skip : 0;
        pan_pack(&all.buffer[i], BUFFER, b) b.address = bytes ? address + skip : 0, b.size = bytes;
    }
    memcpy(at.cpu, &all, size);
    return at.gpu | 4;
}

static const uint8_t MODE[] = {[MESA_PRIM_POINTS] = MALI_DRAW_MODE_POINTS, [MESA_PRIM_LINES] = MALI_DRAW_MODE_LINES, [MESA_PRIM_LINE_STRIP] = MALI_DRAW_MODE_LINE_STRIP,
                               [MESA_PRIM_TRIANGLES] = MALI_DRAW_MODE_TRIANGLES, [MESA_PRIM_TRIANGLE_STRIP] = MALI_DRAW_MODE_TRIANGLE_STRIP}; /* all that Metal has */

unsigned mali_draw(struct mali_chain *c, struct mali_pass *p, const struct mali_draw *d) {
    const struct mali_pipeline *const pipe = d->pipeline;
    const struct mali_function *const v = pipe->vertex.function, *const f = pipe->shades ? pipe->fragment.function : NULL;
    if (!d->count || !d->instances || !pipe->vertex.descriptor) return MALI_NOTHING;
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
    const struct mali_depth *const test = d->depth ? d->depth : &NO_TEST;

    const bool varying = f && pipe->vertex.varying, points = d->mode == MESA_PRIM_POINTS, solid = d->mode == MESA_PRIM_TRIANGLES || d->mode == MESA_PRIM_TRIANGLE_STRIP;
    struct MALI_SHADER_ENVIRONMENT position = {0}, attributes, pixels = {0};
    const struct mali_ptr job = MALI_TAKE(c->pool, MALLOC_VERTEX_JOB);
    const uint64_t depth = depth_test(c, p, d, test, f ? &f->info : NULL);
    if (!job.gpu || !depth || !mali_environment(c, &position, v, points ? pipe->vertex.descriptor : pipe->vertex.plain, d->tables, d->vertex_words, NULL)) return 0;
    if (pipe->attributes && !(position.resources = fetch(c, pipe, d))) return 0;
    uint64_t blend = 0;
    if (f) {
        uint32_t *const own = d->fragment_words + MALI_WORD_SYSTEM;
        const uint64_t positions = c->gpu->sample_positions + pan_sample_positions_offset(pan_sample_pattern(pipe->samples));
        memcpy(own + 4 * MALI_SYSTEM_BLEND_CONSTANT, d->blend_constant, 16);
        memcpy(own + 4 * MALI_SYSTEM_SAMPLES, &positions, 8), own[4 * MALI_SYSTEM_SAMPLES + 2] = pipe->samples > 1;
        if (f->info.fs.outputs_read)
            memcpy(own + 4 * MALI_SYSTEM_CONVERSION_16, pipe->conversion[0], 32), memcpy(own + 4 * MALI_SYSTEM_CONVERSION_32, pipe->conversion[1], 32);
        if (!(blend = blending(c, pipe, d->blend_constant)) || !mali_environment(c, &pixels, f, pipe->fragment.descriptor, d->tables, d->fragment_words, NULL)) return 0;
    }
    attributes = position, attributes.shader = pipe->vertex.varying;

    struct mali_malloc_vertex_job_packed packed;
    memset(&packed, 0, sizeof(packed));
#define SECTION(S, v_) pan_section_pack(&packed, MALLOC_VERTEX_JOB, S, v_)
    SECTION(PRIMITIVE, s) {
        s.draw_mode = MODE[d->mode];
        s.point_size_array_format = points && v->info.vs.writes_point_size ? MALI_POINT_SIZE_ARRAY_FORMAT_FP16 : MALI_POINT_SIZE_ARRAY_FORMAT_NONE;
        s.primitive_index_enable = f && f->info.fs.reads_primitive_id;
        s.allow_rotating_primitives = solid && pipe->rotates;
        s.low_depth_cull = s.high_depth_cull = !d->clamp_depth;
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
        s.flags_0.cull_front_face = solid && d->cull_front, s.flags_0.cull_back_face = solid && d->cull_back, s.flags_0.front_face_ccw = d->front_counterclockwise;
        s.flags_0.multisample_enable = pipe->samples > 1;
        s.flags_0.occlusion_query = d->counts == MALI_COUNT_SAMPLES ? MALI_OCCLUSION_MODE_COUNTER : d->counts ? MALI_OCCLUSION_MODE_PREDICATE : MALI_OCCLUSION_MODE_DISABLED;
        s.occlusion = d->counts ? d->counter : 0;
        s.flags_1.sample_mask = 0xffff;
        s.vertex_array.packet = true;
        s.minimum_z = CLAMP(MIN2(view[4], view[5]), 0, 1), s.maximum_z = CLAMP(MAX2(view[4], view[5]), 0, 1);
        s.depth_stencil = depth;
        s.flags_0.overdraw_alpha0 = s.flags_0.overdraw_alpha1 = true;
        if (f) {
            const bool passes = test->compare == 7 && !test->stencil, writes = test->write || test->stencil || d->counts;
            const struct pan_earlyzs_state early = pan_earlyzs_get(pipe->early, writes, pipe->alpha_to_coverage, passes, PAN_EARLYZS_ZS_TILEBUF_NOT_READ);
            s.flags_0.pixel_kill_operation = early.kill, s.flags_0.zs_update_operation = early.update;
            s.flags_0.allow_forward_pixel_to_kill = pipe->kills, s.flags_0.allow_forward_pixel_to_be_killed = !f->info.writes_global;
            s.flags_0.evaluate_per_sample = f->info.fs.sample_shading && pipe->samples > 1;
            s.flags_0.shader_modifies_coverage = f->info.fs.writes_coverage || f->info.fs.can_discard || pipe->alpha_to_coverage;
            s.flags_0.alpha_to_coverage = pipe->alpha_to_coverage;
            s.flags_1.render_target_mask = pipe->written;
            s.blend = blend, s.blend_count = MAX2(p->targets, 1);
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
    p->drawn = true;
    return mali_add(c, job, MALI_JOB_TYPE_MALLOC_VERTEX, d->after, false);
}
