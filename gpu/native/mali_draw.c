/* SPDX-License-Identifier: MIT */
/* Pipelines and draws. Position and varyings come from the vertex function by the hardware's own way for this generation: one job shades the
 * vertices, puts them in the tiler's heap and sorts the triangles into tiles. What the pixels get is the work of a second kind of job (mali_pass.c). */
#include "mali_jobs_private.h"
#include "mali_recorder.h"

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
    struct mali_attribute_packed packed[31];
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
    p->reorders = p->kills && !f->fs.writes_coverage && !f->fs.can_discard;
    return true;
}

bool mali_pipeline_fit(struct mali_pipeline *p, uint32_t there, struct mali_pool *descriptors) {
    const struct mali_ptr at = mali_take(descriptors, sizeof(p->blend_word), pan_alignment(BLEND));
    if (!at.gpu) return false;
    u_foreach_bit(i, p->written & ~there) {
        struct mali_blend_packed off;
        pan_pack(&off, BLEND, c) c.internal.mode = MALI_BLEND_MODE_OFF;
        memcpy(p->blend_word[i], &off, sizeof(off));
    }
    for (unsigned i = 0; i < 8; i++) if (there >> i & 1 && !p->format[i]) p->kills = p->reorders = false; /* that target keeps what the pixels below have drawn */
    p->written &= there, p->constant &= there;
    memcpy(at.cpu, p->blend_word, sizeof(p->blend_word));
    return p->blend = at.gpu, true;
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

/* The tables of a vertex function that has attributes: the device's textures and samplers, the pipeline's attributes, and this draw's buffers. 'fill': the first
 * instance is not known yet */
static uint64_t fetch(struct mali_chain *c, const struct mali_pipeline *p, const struct mali_draw *d, struct mali_fill_draw *fill) {
    struct mali_resource_packed table[4];
    struct mali_buffer_packed buffer[31];
    struct mali_fill_buffer list[31];
    unsigned n = 0;
    for (unsigned i = 0; i < p->buffers && fill; i++) n += p->layout[i].step == MALI_STEP_INSTANCE;
    const unsigned size = p->buffers * sizeof(buffer[0]);
    const struct mali_ptr at = mali_take(c->descriptors, sizeof(table), pan_alignment(RESOURCE));
    const struct mali_ptr buffers = size ? mali_take(n ? c->pool : c->descriptors, size, pan_alignment(BUFFER)) : at;
    if (!at.gpu || !buffers.gpu) return 0;
    memset(table, 0, sizeof(table));
    memcpy(table, d->tables->entry, sizeof(d->tables->entry));
    pan_pack(&table[MALI_TABLE_ATTRIBUTE], RESOURCE, r) r.address = p->attribute, r.size = p->attributes * (uint64_t)pan_size(ATTRIBUTE);
    if (size) pan_pack(&table[MALI_TABLE_VERTEX_BUFFER], RESOURCE, r) r.address = buffers.gpu, r.size = size;
    n = 0;
    for (unsigned i = 0; i < p->buffers; i++) {
        uint64_t address, skip = 0;
        memcpy(&address, &d->vertex_words[MALI_WORD_BUFFER + 2 * p->buffer[i]], 8);
        uint32_t bytes = !address || address >> 63 ? 0 : d->vertex_size ? d->vertex_size[p->buffer[i]] : UINT32_MAX;
        if (p->layout[i].step == MALI_STEP_INSTANCE) {
            if (fill) list[n++] = (struct mali_fill_buffer){buffers.gpu + i * sizeof(buffer[0]), address, bytes, p->layout[i].stride};
            else skip = (uint64_t)d->first_instance * p->layout[i].stride; /* the hardware counts instances from 0 */
        }
        bytes = bytes == UINT32_MAX ? bytes : skip < bytes ? bytes - (uint32_t)skip : 0;
        pan_pack(&buffer[i], BUFFER, b) b.address = bytes ? address + skip : 0, b.size = bytes;
    }
    memcpy(at.cpu, table, sizeof(table));
    if (size) memcpy(buffers.cpu, buffer, size);
    if (n) {
        const struct mali_ptr all = mali_take(c->descriptors, n * sizeof(list[0]), 8);
        if (!all.gpu) return 0;
        memcpy(all.cpu, list, n * sizeof(list[0])), fill->instanced = all.gpu, fill->buffers = n;
    }
    return at.gpu | 4;
}

static const uint8_t MODE[] = {[MESA_PRIM_POINTS] = MALI_DRAW_MODE_POINTS, [MESA_PRIM_LINES] = MALI_DRAW_MODE_LINES, [MESA_PRIM_LINE_STRIP] = MALI_DRAW_MODE_LINE_STRIP,
                               [MESA_PRIM_TRIANGLES] = MALI_DRAW_MODE_TRIANGLES, [MESA_PRIM_TRIANGLE_STRIP] = MALI_DRAW_MODE_TRIANGLE_STRIP}; /* all that Metal has */

/* 'fill': the sizes are not known yet. It gets what there is to fill in */
static unsigned draw(struct mali_chain *c, struct mali_pass *p, const struct mali_draw *d, struct mali_fill_draw *fill) {
    const struct mali_pipeline *const pipe = d->pipeline;
    const struct mali_function *const v = pipe->vertex.function, *f = pipe->shades ? pipe->fragment.function : NULL;
    if ((!fill && (!d->count || !d->instances)) || !pipe->vertex.descriptor) return MALI_NOTHING;
    const float *const view = d->viewport;
    /* pixels that are in the viewport, the scissor and the target */
    const float left = MAX2(floorf(MIN2(view[0], view[0] + view[2])), 0), top = MAX2(floorf(MIN2(view[1], view[1] + view[3])), 0);
    uint32_t x0 = MAX2((uint32_t)left, d->scissor[0]), y0 = MAX2((uint32_t)top, d->scissor[1]);
    uint32_t x1 = MIN3((uint32_t)MAX2(ceilf(MAX2(view[0], view[0] + view[2])), 0), d->scissor[0] + d->scissor[2], p->width);
    uint32_t y1 = MIN3((uint32_t)MAX2(ceilf(MAX2(view[1], view[1] + view[3])), 0), d->scissor[1] + d->scissor[3], p->height);
    const bool seen = x0 < x1 && y0 < y1 && !d->discard;
    if (!seen && !v->info.writes_global) return MALI_NOTHING;
    if (!seen) x0 = y0 = 0, x1 = y1 = 1, f = NULL; /* only for what the vertex function writes: no sample is covered. The hardware refuses this job without a tiler */

    const float scale[3] = {view[2] / 2, -view[3] / 2, view[5] - view[4]}, offset[3] = {view[0] + view[2] / 2, view[1] + view[3] / 2, view[4]};
    uint32_t *const system = d->vertex_words + MALI_WORD_SYSTEM;
    memcpy(system + 4 * MALI_SYSTEM_VIEWPORT_SCALE, scale, 12), memcpy(system + 4 * MALI_SYSTEM_VIEWPORT_OFFSET, offset, 12);
    const uint32_t vertex[4] = {0, d->first, d->first_instance, 0}; /* the hardware's vertex numbers have 'first' in them already, instances start at 0 */
    memcpy(system + 4 * MALI_SYSTEM_VERTEX, vertex, 16), system[4 * MALI_SYSTEM_VERTICES] = d->index ? MALI_ALL_VERTICES : d->count;
    const struct mali_depth *const test = d->depth && seen ? d->depth : &NO_TEST;

    const bool varying = f && pipe->vertex.varying, points = d->mode == MESA_PRIM_POINTS, solid = d->mode == MESA_PRIM_TRIANGLES || d->mode == MESA_PRIM_TRIANGLE_STRIP;
    struct MALI_SHADER_ENVIRONMENT position = {0}, attributes, pixels = {0};
    const struct mali_ptr job = MALI_TAKE(c->pool, MALLOC_VERTEX_JOB);
    const uint64_t depth = depth_test(c, p, d, test, f ? &f->info : NULL);
    if (!job.gpu || !depth || !mali_environment(c, &position, v, points ? pipe->vertex.descriptor : pipe->vertex.plain, d->tables, d->vertex_words, NULL, fill)) return 0;
    if (pipe->attributes && !(position.resources = fetch(c, pipe, d, fill))) return 0;
    uint64_t blend = 0;
    if (f) {
        uint32_t *const own = d->fragment_words + MALI_WORD_SYSTEM;
        const uint64_t positions = c->gpu->sample_positions + pan_sample_positions_offset(pan_sample_pattern(pipe->samples));
        memcpy(own + 4 * MALI_SYSTEM_BLEND_CONSTANT, d->blend_constant, 16);
        memcpy(own + 4 * MALI_SYSTEM_SAMPLES, &positions, 8), own[4 * MALI_SYSTEM_SAMPLES + 2] = pipe->samples > 1;
        if (f->info.fs.outputs_read)
            memcpy(own + 4 * MALI_SYSTEM_CONVERSION_16, pipe->conversion[0], 32), memcpy(own + 4 * MALI_SYSTEM_CONVERSION_32, pipe->conversion[1], 32);
        if (!(blend = blending(c, pipe, d->blend_constant)) || !mali_environment(c, &pixels, f, pipe->fragment.descriptor, d->tables, d->fragment_words, NULL, false)) return 0;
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
        s.index_count = fill ? 0 : d->count, s.base_vertex_offset = (int32_t)d->first /* in Metal it can be negative */, s.secondary_shader = varying;
    }
    SECTION(INSTANCE_COUNT, s) s.count = fill ? 0 : d->instances;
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
        s.flags_0.occlusion_query = !seen ? MALI_OCCLUSION_MODE_DISABLED : d->counts == MALI_COUNT_SAMPLES ? MALI_OCCLUSION_MODE_COUNTER : d->counts ? MALI_OCCLUSION_MODE_PREDICATE : MALI_OCCLUSION_MODE_DISABLED;
        s.occlusion = d->counts && seen ? d->counter : 0;
        s.flags_1.sample_mask = seen ? 0xffff : 0;
        s.vertex_array.packet = true;
        s.minimum_z = CLAMP(MIN2(view[4], view[5]), 0, 1), s.maximum_z = CLAMP(MAX2(view[4], view[5]), 0, 1);
        s.depth_stencil = depth;
        s.flags_0.overdraw_alpha0 = s.flags_0.overdraw_alpha1 = true;
        if (f) {
            const bool passes = test->compare == 7 && !test->stencil, writes = test->write || test->stencil || d->counts;
            const struct pan_earlyzs_state early = pan_earlyzs_get(pipe->early, writes, pipe->alpha_to_coverage, passes, PAN_EARLYZS_ZS_TILEBUF_NOT_READ);
            s.flags_0.pixel_kill_operation = early.kill, s.flags_0.zs_update_operation = early.update;
            s.flags_0.allow_forward_pixel_to_kill = pipe->kills, s.flags_0.allow_forward_pixel_to_be_killed = !f->info.writes_global;
            /* whichever of two triangles comes first, the nearer one stays */
            s.flags_0.allow_primitive_reorder = solid && pipe->reorders && test->write && test->compare != 7 && !test->stencil && !d->counts &&
                                                early.kill == MALI_PIXEL_KILL_FORCE_EARLY && early.update == MALI_PIXEL_KILL_FORCE_EARLY;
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
    mali_add(c, job, MALI_JOB_TYPE_MALLOC_VERTEX, d->number, d->after, false);
    if (!fill) return MALI_ADDED;
    fill->arguments = d->indirect, fill->job = job.gpu, fill->registers = position.fau, fill->indices = d->indices, fill->index_shift = d->index;
    fill->header = d->number << 16 | MALI_JOB_TYPE_MALLOC_VERTEX << 1, fill->nothing = d->number << 16 | MALI_JOB_TYPE_NULL << 1;
    memset(fill->place, 255, sizeof(fill->place));
    for (unsigned i = 0; i < v->bindings.registers; i++) {
        const unsigned at = v->bindings.in_register[i] - (MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_VERTEX);
        if (at == 1 || at == 2) fill->place[at - 1] = i;
        if (at == 4 * (MALI_SYSTEM_VERTICES - MALI_SYSTEM_VERTEX)) fill->place[2] = i;
    }
    return MALI_ADDED;
}
unsigned mali_draw(struct mali_chain *c, struct mali_pass *p, const struct mali_draw *d) { return draw(c, p, d, NULL); }

/* ---- draws as Metal has them ---- */

uint64_t mali_draw_estimate(const struct mali_draw *d) {
    const struct mali_pipeline *const p = d->pipeline;
    const uint32_t stride = 16 + (p->shades && p->vertex.varying ? p->vertex.function->varyings.generic_size_B : 0);
    const uint64_t vertices = d->indirect ? 0 : (uint64_t)d->count * (d->lines ? 6 : 1);
    return vertices > UINT32_MAX || d->instances > UINT32_MAX / stride ? UINT64_MAX / 2 : MIN2(vertices * ((uint64_t)d->instances * stride), UINT64_MAX / 2);
}

/* A place in the list of a job that fills in draws. It comes before the first of them, and goes over more of them as long as nothing has to wait in between */
static struct mali_fill_draw *filler(struct mali_recorder *r, struct mali_pass *p, const struct mali_draw *d) {
    enum { FIRST = 16, MOST = 1024 };
    if (!p->filler.job.gpu || p->filler.used == p->filler.room || p->filler.after != r->barrier) {
        uint32_t words[MALI_WORDS + 1] = {0};
        struct mali_compute_job job;
        p->filler.room = p->filler.job.gpu ? MIN2(4 * p->filler.room, MOST) : FIRST, p->filler.used = 0, p->filler.after = r->barrier, p->filler.number = r->number++;
        if (!d->helper || !(p->filler.list = mali_take(r->chain.descriptors, p->filler.room * sizeof(struct mali_fill_draw), 64)).gpu) return NULL;
        memcpy(&words[MALI_WORD_BUFFER], &p->filler.list.gpu, 8);
        if (mali_dispatch_job(&r->chain, &(struct mali_dispatch){.program = d->helper, .tables = d->tables, .words = words, .groups = {1, 1, 1}, .number = p->filler.number,
                                                                  .after = {r->barrier}, .fills_next = true}, false, &job) != MALI_ADDED) return NULL;
        p->filler.job = job.job;
    }
    /* as many groups as there are draws by now. The step stays 1 */
    ((uint32_t *)p->filler.job.cpu)[pan_section_offset(COMPUTE_JOB, PAYLOAD) / 4 + 2] = p->filler.used + 1;
    return (struct mali_fill_draw *)p->filler.list.cpu + p->filler.used++;
}

/* Jobs that write the indices of all edges. 'd' becomes a draw of lines that waits for 'number' */
static bool edges(struct mali_recorder *r, struct mali_draw *d, struct mali_ptr *fill) {
    struct mali_fill_edges e = {.from = d->indices, .bits = d->index == MALI_INDEX_16 ? 16 : d->index ? 32 : 0, .strip = d->mode == MESA_PRIM_TRIANGLE_STRIP, .count = d->count, .most = d->count};
    if (d->indirect) e.most = d->index ? d->most : MALI_MOST_EDGE_VERTICES;
    const uint32_t threads = e.strip ? e.most - MIN2(e.most, 2) : DIV_ROUND_UP(e.most, 3) /* a restart can move the last one there */, blocks = DIV_ROUND_UP(e.most, MALI_EDGE_BLOCK);
    const uint64_t size = MAX2(threads, 1) * UINT64_C(24);
    const bool list = e.bits && !e.strip && !d->indirect;
    if (!d->edges || size > UINT32_MAX - 4096) return false;
    const struct mali_ptr to = mali_take(r->chain.local, size, 64), restarts = list ? mali_take(r->chain.local, 4 * blocks, 64) : to;
    *fill = mali_take(r->chain.descriptors, sizeof(e), 64);
    if (!to.gpu || !restarts.gpu || !fill->gpu) return false;
    e.to = to.gpu, e.restarts = restarts.gpu;
    memcpy(fill->cpu, &e, sizeof(e));
    uint32_t words[MALI_WORDS + 1] = {0};
    memcpy(&words[MALI_WORD_BUFFER], &fill->gpu, 8);
    unsigned after = r->barrier;
    for (unsigned k = d->indirect ? MALI_EDGES_INDIRECT : list ? MALI_EDGES_RESTARTS : MALI_EDGES_SIMPLE, last = d->indirect ? k : list ? MALI_EDGES_LIST : k; k <= last; k++) {
        /* the last group has threads that are too many: the kernels look at 'count' themselves */
        const uint32_t n = k == MALI_EDGES_RESTARTS ? blocks : k == MALI_EDGES_BEFORE || k == MALI_EDGES_INDIRECT ? 1 : threads;
        if (mali_dispatch(&r->chain, &(struct mali_dispatch){.program = d->edges[k], .tables = d->tables, .words = words, .groups = {DIV_ROUND_UP(n, d->edges[k]->function->group[0]), 1, 1},
                                                              .number = r->number, .after = {after}, .fills_next = d->indirect != 0}) != MALI_ADDED) return false;
        after = r->number++;
    }
    d->mode = MESA_PRIM_LINES, d->index = MALI_INDEX_32, d->indices = to.gpu, d->count = threads * 6, d->after[0] = after;
    return true;
}

/* Jobs that note which vertices a draw with indices has. 'given' is the draw before edges() */
static bool note_drawn(struct mali_recorder *r, const struct mali_draw *given, struct mali_draw *d, uint32_t system[4]) {
    struct mali_drawn n = {.from = given->indices, .arguments = given->indirect, .bits = given->index == MALI_INDEX_16 ? 16 : given->index ? 32 : 0, .indexed = given->index != MALI_NO_INDEX, .count = given->count};
    if (given->indirect) n.count = given->index ? given->most : MALI_MOST_EDGE_VERTICES;
    if (!given->edges || n.count > 1u << 28) return false;
    const unsigned log = util_logbase2_ceil(MAX2(2 * n.count, 64));
    const struct mali_ptr table = mali_take(r->chain.local, UINT64_C(4) << log, 64), at = mali_take(r->chain.descriptors, sizeof(n), 64);
    if (!table.gpu || !at.gpu) return false;
    n.table = table.gpu, n.shift = 32 - log;
    memcpy(at.cpu, &n, sizeof(n));
    uint32_t words[MALI_WORDS + 1] = {0};
    memcpy(&words[MALI_WORD_BUFFER], &at.gpu, 8);
    for (unsigned k = MALI_DRAWN_CLEAR; k <= MALI_DRAWN_MARK; k++) {
        const uint32_t threads = k == MALI_DRAWN_CLEAR ? 1u << (log - 2) : MAX2(n.count, 1);
        const struct mali_program *const p = given->edges[k];
        const unsigned number = r->number++;
        if (mali_dispatch(&r->chain, &(struct mali_dispatch){.program = p, .tables = given->tables, .words = words, .groups = {DIV_ROUND_UP(threads, p->function->group[0]), 1, 1},
                                                              .number = number, .after = {d->after[0], d->after[1]}}) != MALI_ADDED) return false;
        d->after[0] = number, d->after[1] = 0;
    }
    memcpy(system, &table.gpu, 8), system[2] = n.shift, system[3] = 1;
    return true;
}

bool mali_record_draw(struct mali_recorder *r, struct mali_pass *p, const struct mali_draw *given) {
    struct mali_draw d = *given;
    if (r->failed || r->full) return false;
    const bool solid = d.mode == MESA_PRIM_TRIANGLES || d.mode == MESA_PRIM_TRIANGLE_STRIP, writes = d.pipeline->vertex.function->info.writes_global;
    d.lines &= solid;
    if (!d.indirect && (!d.instances || d.count < (solid ? 3 : 1))) return true;
    const uint64_t more = mali_draw_estimate(&d);
    const bool numbers = d.indirect || d.lines || writes;
    uint32_t *const drawn = d.vertex_words + MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_DRAWN;
    memset(drawn, 0, 16);
    if (r->chain.jobs >= MALI_CHAIN_JOBS || (p->drawn && r->geometry + more > p->heap.size) || (numbers && r->number + MALI_DRAW_NUMBERS > r->number_end)) return r->full = true, false;

    struct mali_fill_draw *to = NULL, fill = {0};
    struct mali_ptr one = {0};
    d.after[0] = r->barrier, d.after[1] = 0;
    if (d.lines) {
        if (!edges(r, &d, &one)) return r->failed = true, false;
        to = one.cpu;
    } else if (d.indirect) {
        if (!(to = filler(r, p, &d))) return r->failed = true, false;
        d.after[0] = p->filler.number, d.after[1] = r->barrier;
    }
    if (writes && d.index && !note_drawn(r, given, &d, drawn)) return r->failed = true, false;
    d.number = writes ? r->number++ : 0;
    /* the job before may begin before the helper has ended, and must not let the GPU read this one yet (Suppress Prefetch) */
    if (d.indirect) r->chain.last[4] |= 1u << 11;
    const unsigned done = draw(&r->chain, p, &d, d.indirect ? &fill : NULL);
    if (done == MALI_NO_MEMORY) return r->failed = true, false;
    if (d.indirect) memcpy(to, &fill, sizeof(fill)); /* zeros, if there is nothing to draw */
    if (done == MALI_NOTHING) return true;
    r->geometry += more;
    if (writes && !r->open) r->open = d.number;
    return true;
}
