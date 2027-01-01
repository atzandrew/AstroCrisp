/* SPDX-License-Identifier: MIT */
/* Render passes: what the tiles have at the start, and where they go at the end.
 *
 * Clearing, storing, and making one sample of four are settings of the job that shades the pixels. For the rest it runs small functions, at the start
 * of a tile to load it, and at its end for a resolve that the hardware has no setting for. Their code is Mesa's (pan_fb_nir.c). */
#include "mali_jobs_private.h"

#include <stdlib.h>
#include <string.h>

#include "compiler/nir/nir_builder.h"
#include "pan_fb.h"
#include "pan_format.h"
#include "pan_nir.h"
#include "pan_props.h"
#include "pan_samples.h"
#include "pan_shader.h"
#include "pan_texture.h"
#include "panfrost/model/pan_model.h"

#define G57_GPU_ID 0x90930000u

/* ---- the small functions ---- */

struct words { struct pan_fb_bbox area; float depth; uint32_t stencil; }; /* in registers when one starts */
struct mali_frame_shader {
    struct mali_frame_shader *next;
    struct pan_fb_shader_key key;
    struct mali_function function;
    struct mali_program program;
};

static uint32_t written(const struct pan_fb_shader_key *k) { /* gl_frag_result, as bits */
    uint32_t to = 0;
    for (unsigned i = 0; i < PAN_MAX_RTS; i++) to |= pan_fb_shader_key_target_written(&k->rts[i]) ? BITFIELD_BIT(FRAG_RESULT_DATA0 + i) : 0;
    return to | (pan_fb_shader_key_target_written(&k->z) ? BITFIELD_BIT(FRAG_RESULT_DEPTH) : 0) | (pan_fb_shader_key_target_written(&k->s) ? BITFIELD_BIT(FRAG_RESULT_STENCIL) : 0);
}
static nir_def *load_word(nir_builder *b, unsigned n, unsigned bits, unsigned offset) { return nir_load_push_constant(b, n, bits, nir_imm_int(b, offset)); }
/* Its table 0 has a sampler, then a texture for each target that it writes */
static bool bind(nir_builder *b, nir_instr *instr, void *to) {
    b->cursor = nir_before_instr(instr);
    if (instr->type == nir_instr_type_tex) {
        nir_tex_instr *t = nir_instr_as_tex(instr);
        const unsigned at = util_bitcount(*(const uint32_t *)to & BITFIELD_MASK(t->texture_index));
        t->texture_index = 0;
        nir_tex_instr_add_src(t, nir_tex_src_sampler_handle, nir_imm_int(b, MALI_HANDLE(0, 0)));
        nir_tex_instr_add_src(t, nir_tex_src_texture_handle, nir_imm_int(b, MALI_HANDLE(0, 1 + at)));
        return true;
    }
    if (instr->type != nir_instr_type_intrinsic) return false;
    nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
    nir_def *v;
    switch (in->intrinsic) {
    case nir_intrinsic_load_fb_render_area_pan: v = load_word(b, 4, 16, offsetof(struct words, area)); break;
    case nir_intrinsic_load_clear_value_pan:
        v = load_word(b, 1, 32, nir_intrinsic_io_semantics(in).location == FRAG_RESULT_DEPTH ? offsetof(struct words, depth) : offsetof(struct words, stencil));
        break;
    case nir_intrinsic_load_layer_id: v = nir_imm_int(b, 0); break; /* every view has one */
    default: return false;
    }
    nir_def_replace(&in->def, v);
    return true;
}
void mali_frame_shaders_free(struct mali_frame_shaders *all) {
    for (struct mali_frame_shader *s = all->first, *next; s; s = next) next = s->next, util_dynarray_fini(&s->function.code), free(s);
    all->first = NULL;
}
static struct mali_frame_shader *frame_shader(struct mali_frame_shaders *all, const struct pan_fb_shader_key *key) {
    pthread_mutex_lock(&all->lock);
    struct mali_frame_shader *s = all->first;
    while (s && memcmp(&s->key, key, sizeof(*key))) s = s->next;
    if (!s && (s = calloc(1, sizeof(*s)))) {
        nir_shader *nir = GENX(pan_get_fb_shader)(key, pan_get_nir_shader_compiler_options(PAN_ARCH, MESA_SHADER_FRAGMENT, false));
        uint32_t to = written(key);
        NIR_PASS(_, nir, nir_shader_instructions_pass, bind, nir_metadata_control_flow, &to);
        nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
        struct pan_compile_inputs inputs = {.arch = PAN_ARCH, .model = pan_get_model(G57_GPU_ID, 0, 4, 0), .is_blit = true, .fau.reserved = sizeof(struct words) / 4};
        pan_preprocess_nir(nir, PAN_ARCH);
        pan_postprocess_nir(nir, &inputs, &s->function.info);
        util_dynarray_init(&s->function.code, NULL);
        pan_shader_compile(nir, &inputs, &s->function.code, &s->function.info);
        ralloc_free(nir);
        s->key = *key;
        if (mali_program_make(&s->program, &s->function, all->code, all->descriptors) && s->program.descriptor) s->next = all->first, all->first = s;
        else util_dynarray_fini(&s->function.code), free(s), s = NULL;
    }
    pthread_mutex_unlock(&all->lock);
    return s;
}

/* ---- the job ---- */

/* All that one job for the pixels needs */
struct frame {
    struct pan_fb_layout fb;
    struct pan_fb_load load;
    struct pan_fb_store store;
    struct pan_fb_resolve resolve;
    struct mali_image image[30];
    struct pan_image_view view[30];
    unsigned images;
};
static const struct pan_image_view *view(struct frame *f, const struct mali_texture *t, uint64_t pixels, unsigned level, unsigned layer) {
    const unsigned i = f->images++;
    return mali_image_view(t, pixels, level, layer, &f->image[i], &f->view[i]) ? &f->view[i] : NULL;
}

/* One of the small functions, as a draw without triangles */
static bool small_draw(struct mali_chain *c, const struct frame *f, const struct pan_fb_shader_key *key, const struct pan_image_view *const from[FRAG_RESULT_DATA0 + 8],
                       bool kills, struct mali_draw_packed *out) {
    const struct mali_frame_shader *s = frame_shader(c->frame, key);
    if (!s) return false;
    const uint32_t to = written(key), colours = to >> FRAG_RESULT_DATA0;
    const bool z = to & BITFIELD_BIT(FRAG_RESULT_DEPTH), stencil = to & BITFIELD_BIT(FRAG_RESULT_STENCIL);

    struct mali_texture_packed entry[1 + FRAG_RESULT_DATA0 + 8];
    memset(entry, 0, sizeof(entry));
    unsigned n = 1;
    pan_cast_and_pack(&entry[0], SAMPLER, p) p.normalized_coordinates = false, p.minify_nearest = p.magnify_nearest = true;
    u_foreach_bit(at, to) {
        struct mali_texture_packed *const e = &entry[n++];
        if (!from[at]) continue;
        struct pan_image_view v = *from[at];
        const struct mali_ptr m = mali_take(c->descriptors, GENX(pan_texture_estimate_payload_size)(&v), GENX(pan_texture_get_payload_alignment)(&v));
        if (!m.gpu) return false;
        const struct pan_ptr payload = {.cpu = m.cpu, .gpu = m.gpu};
        GENX(pan_sampled_texture_emit)(&v, e, &payload);
    }
    const struct mali_ptr entries = mali_take(c->descriptors, n * sizeof(entry[0]), 32), table = mali_take(c->descriptors, 4 * pan_size(RESOURCE), pan_alignment(RESOURCE));
    const struct mali_ptr blend = mali_take(c->descriptors, 8 * pan_size(BLEND), pan_alignment(BLEND)), test = MALI_TAKE(c->descriptors, DEPTH_STENCIL), registers = mali_take(c->descriptors, sizeof(struct words), 16);
    if (!entries.gpu || !table.gpu || !blend.gpu || !test.gpu || !registers.gpu) return false;
    memcpy(entries.cpu, entry, n * sizeof(entry[0]));
    struct mali_resource_packed r[4];
    memset(r, 0, sizeof(r));
    pan_pack(&r[0], RESOURCE, p) p.address = entries.gpu, p.size = n * sizeof(entry[0]);
    memcpy(table.cpu, r, sizeof(r));
    const struct words w = {.area = f->fb.render_area_px, .depth = f->load.z.clear.depth, .stencil = f->load.s.clear.stencil};
    memcpy(registers.cpu, &w, sizeof(w));

    for (unsigned i = 0; i < f->fb.rt_count; i++) {
        struct mali_blend_packed b;
        pan_pack(&b, BLEND, p) {
            const bool on = colours >> i & 1;
            p.enable = on, p.internal.mode = on ? MALI_BLEND_MODE_OPAQUE : MALI_BLEND_MODE_OFF;
            if (!on) continue;
            p.srgb = util_format_is_srgb(f->fb.rt_formats[i]), p.round_to_fb_precision = true;
            pan_blend_to_fixed_function_equation((struct pan_blend_equation){.color_mask = 15}, &p.equation);
            p.internal.fixed_function.num_comps = 4, p.internal.fixed_function.rt = i;
            p.internal.fixed_function.conversion.memory_format = GENX(pan_dithered_format_from_pipe_format)(f->fb.rt_formats[i], false);
        }
        memcpy((struct mali_blend_packed *)blend.cpu + i, &b, sizeof(b));
    }
    struct mali_depth_stencil_packed d;
    pan_pack(&d, DEPTH_STENCIL, p) {
        p.depth_function = MALI_FUNC_ALWAYS, p.depth_write_enable = z, p.depth_source = z ? MALI_DEPTH_SOURCE_SHADER : MALI_DEPTH_SOURCE_FIXED_FUNCTION;
        p.depth_cull_enable = false;
        p.stencil_test_enable = p.stencil_from_shader = stencil;
        p.front_compare_function = p.back_compare_function = MALI_FUNC_ALWAYS;
        p.front_stencil_fail = p.front_depth_fail = p.front_depth_pass = p.back_stencil_fail = p.back_depth_fail = p.back_depth_pass = MALI_STENCIL_OP_REPLACE;
        p.front_write_mask = p.back_write_mask = p.front_value_mask = p.back_value_mask = 255;
    }
    memcpy(test.cpu, &d, sizeof(d));

    struct MALI_SHADER_ENVIRONMENT e = {0};
    if (!(e.thread_storage = mali_storage(c, &s->function))) return false;
    e.resources = table.gpu | 4, e.shader = s->program.descriptor, e.fau = registers.gpu, e.fau_count = DIV_ROUND_UP(sizeof(struct words), 8);
    if (s->function.info.fau.count > sizeof(struct words) / 4) return false; /* constants of its own: 'promote_immediates' is off */
    pan_pack(out, DRAW, p) {
        /* a function that writes depth has to be waited for, one that does not must not wait either */
        p.flags_0.zs_update_operation = p.flags_0.pixel_kill_operation = z || stencil ? MALI_PIXEL_KILL_FORCE_LATE : MALI_PIXEL_KILL_FORCE_EARLY;
        p.flags_0.allow_forward_pixel_to_kill = kills, p.flags_0.allow_forward_pixel_to_be_killed = true;
        p.flags_0.multisample_enable = f->fb.sample_count > 1, p.flags_0.evaluate_per_sample = s->function.info.fs.sample_shading;
        p.flags_0.clean_fragment_write = true;
        p.flags_1.sample_mask = 0xffff, p.flags_1.render_target_mask = colours;
        p.maximum_z = 1, p.depth_stencil = test.gpu;
        p.blend = blend.gpu, p.blend_count = colours ? f->fb.rt_count : 0;
        p.shader = e;
    }
    return true;
}

static bool any_always(const struct frame *f, const struct pan_fb_shader_key *k) {
    for (unsigned i = 0; i < f->fb.rt_count; i++) if (pan_fb_shader_key_target_written(&k->rts[i]) && f->load.rts[i].always) return true;
    return false;
}

static bool frame_job(struct mali_chain *c, struct frame *f, uint64_t tiler, bool second) {
    const struct pan_model *model = pan_get_model(G57_GPU_ID, 0, c->gpu->cores, 0);
    struct pan_fb_layout *const fb = &f->fb;
    fb->render_area_px = fb->tiling_area_px = pan_fb_bbox_from_xywh(0, 0, fb->width_px, fb->height_px);
    fb->tile_rt_budget_B = pan_query_optimal_tib_size(PAN_ARCH, model), fb->tile_z_budget_B = pan_query_optimal_z_tib_size(PAN_ARCH, model);
    fb->rt_count = MAX2(fb->rt_count, 1); /* the hardware wants one, and it may be empty */
    GENX(pan_select_fb_tile_size)(fb);
    GENX(pan_fb_fold_resolve_into_store)(fb, &f->resolve, &f->store);

    struct pan_fb_frame_shaders shaders = {0};
    struct pan_fb_shader_key key;
    struct mali_draw_packed draws[3];
    memset(draws, 0, sizeof(draws));
    const struct pan_image_view *from[FRAG_RESULT_DATA0 + 8] = {0};
    for (unsigned i = 0; i < fb->rt_count; i++) from[FRAG_RESULT_DATA0 + i] = f->load.rts[i].iview;
    from[FRAG_RESULT_DEPTH] = f->load.z.iview, from[FRAG_RESULT_STENCIL] = f->load.s.iview;
    if (GENX(pan_fb_load_shader_key_fill)(&key, fb, &f->load, false)) {
        if (!small_draw(c, f, &key, from, true, &draws[0])) return false;
        shaders.modes[0] = any_always(f, &key) ? MALI_PRE_POST_FRAME_SHADER_MODE_ALWAYS : MALI_PRE_POST_FRAME_SHADER_MODE_INTERSECT;
    }
    if (GENX(pan_fb_load_shader_key_fill)(&key, fb, &f->load, true)) {
        if (!small_draw(c, f, &key, from, false, &draws[1])) return false;
        shaders.modes[1] = MALI_PRE_POST_FRAME_SHADER_MODE_EARLY_ZS_ALWAYS; /* a few tiles ahead, so that the first triangles need not wait */
    }
    if (GENX(pan_fb_resolve_shader_key_fill)(&key, fb, &f->resolve)) {
        memset(from, 0, sizeof(from));
        if (!small_draw(c, f, &key, from, false, &draws[2])) return false;
        shaders.modes[2] = MALI_PRE_POST_FRAME_SHADER_MODE_ALWAYS;
    }
    if (shaders.modes[0] || shaders.modes[1] || shaders.modes[2]) {
        const struct mali_ptr at = mali_take(c->descriptors, sizeof(draws), pan_alignment(DRAW));
        if (!at.gpu) return false;
        memcpy(at.cpu, draws, sizeof(draws)), shaders.dcd_pointer = at.gpu;
    }

    const bool extension = pan_fb_has_zs(fb);
    const unsigned first = pan_size(FRAMEBUFFER) + (extension ? pan_size(ZS_CRC_EXTENSION) : 0), size = first + fb->rt_count * pan_size(RENDER_TARGET);
    const struct mali_ptr at = mali_take(c->descriptors, size, pan_alignment(FRAMEBUFFER)), job = MALI_TAKE(c->pool, FRAGMENT_JOB);
    if (!at.gpu || !job.gpu) return false;
    _Alignas(64) uint8_t bytes[1024] = {0};
    const struct pan_fb_descs out = {.fbd = (void *)bytes, .zs_crc = extension ? (void *)(bytes + pan_size(FRAMEBUFFER)) : NULL, .rts = (void *)(bytes + first)};
    const struct pan_tiler_context context = {.valhall.desc = tiler};
    const struct pan_tls_info none = {0};
    const struct pan_fb_desc_info info = {
        .fb = fb, .load = &f->load, .store = &f->store, .frame_shaders = shaders, .provoking_vertex_first = true, .sprite_coord_origin_max_y = true, .tls = &none, .tiler_ctx = &context,
        .sample_pos_array_pointer = c->gpu->sample_positions + pan_sample_positions_offset(pan_sample_pattern(fb->sample_count)),
    };
    const uint64_t tagged = at.gpu | GENX(pan_emit_fb_desc)(&info, &out);
    memcpy(at.cpu, bytes, size);

    struct mali_fragment_job_packed packed;
    memset(&packed, 0, sizeof(packed));
    pan_section_pack(&packed, FRAGMENT_JOB, PAYLOAD, p) {
        p.bound_max_x = (fb->width_px - 1) >> MALI_TILE_SHIFT, p.bound_max_y = (fb->height_px - 1) >> MALI_TILE_SHIFT, p.framebuffer = tagged;
    }
    memcpy(job.cpu, &packed, sizeof(packed));
    /* the second one resolves what the first has stored */
    mali_add(c, job, MALI_JOB_TYPE_FRAGMENT, second ? 2 : 1, (const unsigned[2]){second}, false);
    return true;
}

/* ---- a pass ---- */

bool mali_pass_begin(struct mali_chain *c, struct mali_pass *p) {
    _Static_assert(pan_size(TILER_CONTEXT) <= MALI_TILER_BYTES - 64 && pan_size(TILER_HEAP) <= 64 && pan_alignment(TILER_CONTEXT) <= 64, "MALI_TILER_BYTES");
    const struct mali_ptr at = mali_take(c->pool, MALI_TILER_BYTES, 64), heap = {at.gpu + MALI_TILER_BYTES - 64, (char *)at.cpu + MALI_TILER_BYTES - 64};
    if (!at.gpu) return false;
    memset(at.cpu, 0, MALI_TILER_BYTES);
    if (!p->samples) p->samples = 1;
    memset(&p->last, 0, sizeof(p->last)), memset(&p->filler, 0, sizeof(p->filler)), p->drawn = false;
    struct mali_tiler_heap_packed h;
    pan_pack(&h, TILER_HEAP, v) v.size = p->heap.size, v.base = v.bottom = p->heap.gpu, v.top = p->heap.gpu + p->heap.size;
    memcpy(heap.cpu, &h, sizeof(h));
    struct mali_tiler_context_packed t;
    pan_pack(&t, TILER_CONTEXT, v) {
        v.hierarchy_mask = GENX(pan_select_tiler_hierarchy_mask)(p->width, p->height, c->gpu->tiler_levels, 0, p->heap.size);
        v.fb_width = p->width, v.fb_height = p->height, v.heap = heap.gpu;
        v.sample_pattern = pan_sample_pattern(p->samples);
        v.first_provoking_vertex = true; /* as Metal */
    }
    memcpy(at.cpu, &t, sizeof(t));
    p->tiler = at.gpu, p->begun = at;
    return true;
}

static enum pan_fb_msaa_copy_op one_sample(const struct mali_target *t, enum pipe_format format) {
    if (t->resolve == MALI_RESOLVE_MIN) return PAN_FB_MSAA_COPY_MIN;
    if (t->resolve == MALI_RESOLVE_MAX) return PAN_FB_MSAA_COPY_MAX;
    return util_format_is_pure_integer(format) || util_format_is_depth_or_stencil(format) ? PAN_FB_MSAA_COPY_SAMPLE_0 : PAN_FB_MSAA_COPY_AVERAGE;
}
/* 'self': the tile's own content, as where a resolve reads */
static bool attach(struct frame *f, const struct mali_target *t, enum pan_fb_resolve_op self, struct pan_fb_load_target *load, struct pan_fb_store_target *store, struct pan_fb_resolve_target *resolve) {
    const bool resolves = t->resolved && f->fb.sample_count > 1, ends = resolves && !t->store; /* with both, a job of its own comes after this one */
    if (t->clear) {
        load->in_bounds_load = load->border_load = PAN_FB_LOAD_CLEAR, load->always = t->store || ends;
        memcpy(load->clear.color.f, t->color, 16);
        if (self == PAN_FB_RESOLVE_S) load->clear.stencil = t->stencil;
    } else if (t->load) {
        *load = pan_fb_load_iview(view(f, &t->texture, t->pixels, t->level, t->layer));
        load->always = ends;
        if (!load->iview) return false;
    }
    if (t->store) *store = pan_fb_store_iview(view(f, &t->texture, t->pixels, t->level, t->layer));
    else if (ends) {
        *store = pan_fb_always_store_iview_s0(view(f, &t->resolve_texture, t->resolved, t->resolve_level, t->resolve_layer));
        resolve->in_bounds.resolve = resolve->border.resolve = self;
        resolve->in_bounds.msaa = resolve->border.msaa = one_sample(t, t->texture.format);
    }
    return (!t->store && !ends) || store->iview;
}
/* What is stored with all its samples is resolved afterwards, from memory */
static void attach_late(struct frame *f, const struct mali_target *t, struct pan_fb_load_target *load, struct pan_fb_store_target *store) {
    *load = (struct pan_fb_load_target){.in_bounds_load = PAN_FB_LOAD_IMAGE, .border_load = PAN_FB_LOAD_IMAGE, .always = true, .msaa = one_sample(t, t->texture.format),
                                        .iview = view(f, &t->texture, t->pixels, t->level, t->layer)};
    *store = pan_fb_store_iview(view(f, &t->resolve_texture, t->resolved, t->resolve_level, t->resolve_layer));
    store->always = true;
}

bool mali_pass_end(struct mali_chain *draws, struct mali_pass *p, struct mali_work *work) {
    struct mali_chain c = {.gpu = draws->gpu, .pool = draws->pool, .descriptors = draws->descriptors, .local = draws->local, .stacks = draws->stacks, .frame = draws->frame};
    struct frame f = {.fb = {.width_px = p->width, .height_px = p->height, .sample_count = p->samples, .rt_count = p->targets}};
    bool late = false, ok = true;
    for (unsigned i = 0; i < p->targets; i++) {
        const struct mali_target *t = &p->target[i];
        if (!t->pixels) continue;
        f.fb.rt_formats[i] = t->texture.format;
        ok &= attach(&f, t, PAN_FB_RESOLVE_RT(i), &f.load.rts[i], &f.store.rts[i], &f.resolve.rts[i]);
        late |= t->store && t->resolved && p->samples > 1;
    }
    if (p->depth.pixels) f.fb.z_format = p->depth.texture.format, ok &= attach(&f, &p->depth, PAN_FB_RESOLVE_Z, &f.load.z, &f.store.zs, &f.resolve.z);
    if (p->stencil.pixels) f.fb.s_format = p->stencil.texture.format, ok &= attach(&f, &p->stencil, PAN_FB_RESOLVE_S, &f.load.s, &f.store.s, &f.resolve.s);
    late |= p->samples > 1 && ((p->depth.pixels && p->depth.store && p->depth.resolved) || (p->stencil.pixels && p->stencil.store && p->stencil.resolved));
    if (!ok || !frame_job(&c, &f, p->drawn ? p->tiler : 0, false)) return false;
    *work = (struct mali_work){.first = draws->first, .fragment = c.first};
    if (draws->first) work->heap = p->heap;
    if (!late) return true;

    struct frame g = {.fb = {.width_px = p->width, .height_px = p->height, .sample_count = 1, .rt_count = p->targets}};
    for (unsigned i = 0; i < p->targets; i++)
        if (p->target[i].pixels && p->target[i].store && p->target[i].resolved)
            g.fb.rt_formats[i] = p->target[i].resolve_texture.format, attach_late(&g, &p->target[i], &g.load.rts[i], &g.store.rts[i]);
    if (p->depth.pixels && p->depth.store && p->depth.resolved) g.fb.z_format = p->depth.resolve_texture.format, attach_late(&g, &p->depth, &g.load.z, &g.store.zs);
    if (p->stencil.pixels && p->stencil.store && p->stencil.resolved) g.fb.s_format = p->stencil.resolve_texture.format, attach_late(&g, &p->stencil, &g.load.s, &g.store.s);
    return frame_job(&c, &g, 0, true); /* behind the first job, in the same chain */
}

bool mali_pass_cut(struct mali_chain *c, struct mali_pass *p, struct mali_work *work) {
    struct mali_pass part = *p;
    struct mali_target *const now[10] = {&part.depth, &part.stencil, &part.target[0], &part.target[1], &part.target[2], &part.target[3], &part.target[4], &part.target[5], &part.target[6], &part.target[7]};
    struct mali_target *const later[10] = {&p->depth, &p->stencil, &p->target[0], &p->target[1], &p->target[2], &p->target[3], &p->target[4], &p->target[5], &p->target[6], &p->target[7]};
    for (unsigned i = 0; i < 10; i++) now[i]->store = now[i]->pixels, now[i]->resolved = 0, later[i]->clear = false, later[i]->load = later[i]->pixels;
    return mali_pass_end(c, &part, work);
}
