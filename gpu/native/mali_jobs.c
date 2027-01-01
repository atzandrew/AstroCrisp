/* SPDX-License-Identifier: MIT */
/* The formats are Mesa's (src/panfrost/genxml/v9.xml) and so is the code that packs textures (src/panfrost/lib). */
#include "mali_jobs_private.h"

#include <math.h>
#include <string.h>

#include "drm-uapi/drm_fourcc.h"
#include "pan_encoder.h"
#include "pan_format.h"
#include "pan_mod.h"
#include "pan_shader.h"
#include "pan_texture.h"
#include "util/half_float.h"

enum { ENTRY = 32, MOST_LOCAL = 16 << 20 };

struct mali_ptr mali_take(struct mali_pool *p, uint32_t size, uint32_t align) {
    uint32_t skip = -(uint32_t)p->at.gpu & (align - 1);
    if (!p->at.gpu || (uint64_t)skip + size > p->left) {
        p->at = p->more(p->context, size, &p->left), skip = 0;
        if (!p->at.gpu) return p->left = 0, p->at;
    }
    const struct mali_ptr r = {p->at.gpu + skip, p->at.cpu ? (uint8_t *)p->at.cpu + skip : NULL};
    p->at.gpu = r.gpu + size, p->at.cpu = r.cpu ? (uint8_t *)r.cpu + size : NULL, p->left -= skip + size;
    return r;
}

/* ---- tables ---- */

bool mali_tables_make(struct mali_tables *t, struct mali_pool *descriptors, struct mali_ptr texture, uint32_t textures, struct mali_ptr sampler, uint32_t samplers) {
    *t = (struct mali_tables){.texture = texture, .sampler = sampler, .textures = textures, .samplers = samplers};
    const struct mali_ptr p = mali_take(descriptors, 4 * pan_size(RESOURCE), pan_alignment(RESOURCE));
    if (!p.gpu) return false;
    struct mali_resource_packed *r = p.cpu;
    memset(r, 0, 4 * sizeof(*r)); /* the hardware counts tables in fours */
    pan_pack(&r[MALI_TABLE_TEXTURE], RESOURCE, c) c.address = texture.gpu, c.size = (uint64_t)ENTRY * textures;
    pan_pack(&r[MALI_TABLE_SAMPLER], RESOURCE, c) c.address = sampler.gpu, c.size = (uint64_t)ENTRY * samplers;
    memcpy(t->entry, r, sizeof(t->entry));
    t->gpu = p.gpu | 4;
    return true;
}

bool mali_image_make(const struct mali_texture *t, uint64_t pixels, struct mali_image *i) {
    memset(i, 0, sizeof(*i));
    const uint64_t modifier = t->tiled ? DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED : DRM_FORMAT_MOD_LINEAR;
    i->image = (struct pan_image){
        .props = {.modifier = modifier, .format = t->format, .extent_px = {t->width, t->height, t->depth}, .nr_samples = t->samples, .dim = t->dimension,
                  .nr_slices = t->levels, .array_size = t->layers},
        .mod_handler = pan_mod_get_handler(PAN_ARCH, modifier),
        .planes = {&i->plane},
    };
    const struct pan_image_layout_constraints given = {.wsi_row_pitch_B = t->row_bytes};
    if (!i->image.mod_handler || !pan_image_layout_init(PAN_ARCH, &i->image, 0, t->row_bytes ? &given : NULL)) return false;
    i->plane.base = pixels;
    return true;
}
bool mali_image_view(const struct mali_texture *t, uint64_t pixels, unsigned level, unsigned layer, struct mali_image *i, struct pan_image_view *view) {
    *view = (struct pan_image_view){
        .format = t->format, .dim = MALI_TEXTURE_DIMENSION_2D, .first_level = level, .last_level = level, .first_layer_or_z_slice = layer, .last_layer_or_z_slice = layer,
        .swizzle = {PIPE_SWIZZLE_X, PIPE_SWIZZLE_Y, PIPE_SWIZZLE_Z, PIPE_SWIZZLE_W}, .planes = {{&i->image, 0}}, .nr_samples = t->samples,
    };
    return mali_image_make(t, pixels, i);
}
uint64_t mali_texture_layout(const struct mali_texture *t, struct mali_place level[16]) {
    struct mali_image i;
    if (t->levels > 16 || !mali_image_make(t, 0, &i)) return 0;
    for (unsigned n = 0; n < t->levels; n++) {
        const struct pan_image_slice_layout *s = &i.plane.layout.slices[n];
        level[n] = (struct mali_place){s->offset_B, t->dimension == MALI_TEXTURE_DIMENSION_3D ? s->tiled_or_linear.surface_stride_B : i.plane.layout.array_stride_B,
                                       s->tiled_or_linear.row_stride_B};
    }
    return i.plane.layout.data_size_B;
}

uint32_t mali_texture_describe(const struct mali_tables *tables, struct mali_pool *descriptors, const struct mali_texture *t, uint64_t pixels, uint32_t index) {
    struct mali_image i;
    if (index < MALI_EMPTY_TEXTURES || (uint64_t)index + 1 + t->levels > tables->textures || !mali_image_make(t, pixels, &i)) return 0;
    struct mali_texture_packed *entry = (struct mali_texture_packed *)tables->texture.cpu + index;
    struct pan_image_view view = {
        .format = t->format, .dim = t->dimension, .last_level = t->levels - 1, .last_layer_or_z_slice = t->dimension == MALI_TEXTURE_DIMENSION_3D ? t->depth - 1 : t->layers - 1,
        .swizzle = {PIPE_SWIZZLE_X, PIPE_SWIZZLE_Y, PIPE_SWIZZLE_Z, PIPE_SWIZZLE_W}, .planes = {{&i.image, 0}}, .nr_samples = t->samples,
    };
    for (unsigned n = 0; n <= t->levels; n++) {
        if (n) { /* one level, to write. A cube's sides are layers there */
            view.first_level = view.last_level = n - 1;
            if (t->dimension == MALI_TEXTURE_DIMENSION_CUBE) view.dim = MALI_TEXTURE_DIMENSION_2D;
            if (t->dimension == MALI_TEXTURE_DIMENSION_3D) view.last_layer_or_z_slice = u_minify(t->depth, n - 1) - 1;
        }
        const struct mali_ptr at = mali_take(descriptors, GENX(pan_texture_estimate_payload_size)(&view), GENX(pan_texture_get_payload_alignment)(&view));
        if (!at.gpu) return 0;
        const struct pan_ptr payload = {.cpu = at.cpu, .gpu = at.gpu};
        struct mali_texture_packed packed;
        (n ? GENX(pan_storage_texture_emit) : GENX(pan_sampled_texture_emit))(&view, &packed, &payload);
        entry[n] = packed;
        if (n && util_format_is_compressed(t->format)) memset(&entry[n], 0, sizeof(entry[n]));
    }
    return MALI_HANDLE(MALI_TABLE_TEXTURE, index);
}

/* The bits are Apple's, as Malum's mfcs reads them */
struct mali_sampler mali_sampler_inline(uint64_t bits) {
    enum { EDGE, MIRROR_EDGE, REPEAT, MIRROR_REPEAT, ZERO, BORDER };
    static const uint8_t address[8] = {ZERO, EDGE, REPEAT, MIRROR_REPEAT, BORDER, MIRROR_EDGE, EDGE, EDGE}, compare[16] = {0, 1, 3, 4, 6, 2, 5, 7};
    return (struct mali_sampler){
        .address = {address[bits & 7], address[bits >> 3 & 7], address[bits >> 6 & 7]}, .mag_linear = bits >> 9 & 1, .min_linear = bits >> 11 & 1, .mip = bits >> 13 & 3,
        .normalized = !(bits >> 15 & 1), .compare = compare[bits >> 16 & 15], .anisotropy = (bits >> 20 & 15) + 1, .border = bits >> 56 & 3,
        .lod_min = _mesa_half_to_float((uint16_t)(bits >> 24)), .lod_max = _mesa_half_to_float((uint16_t)(bits >> 40)),
    };
}
uint32_t mali_sampler_describe(const struct mali_tables *tables, const struct mali_sampler *s, uint32_t index) {
    static const uint8_t wrap[] = {MALI_WRAP_MODE_CLAMP_TO_EDGE, MALI_WRAP_MODE_MIRRORED_CLAMP_TO_EDGE, MALI_WRAP_MODE_REPEAT, MALI_WRAP_MODE_MIRRORED_REPEAT,
                                   MALI_WRAP_MODE_CLAMP_TO_BORDER, MALI_WRAP_MODE_CLAMP_TO_BORDER};
    if (index >= tables->samplers) return 0;
    const bool zero = s->address[0] == 4 || s->address[1] == 4 || s->address[2] == 4;
    struct mali_sampler_packed packed;
    pan_pack(&packed, SAMPLER, c) {
        c.wrap_mode_s = wrap[s->address[0] % 6], c.wrap_mode_t = wrap[s->address[1] % 6], c.wrap_mode_r = wrap[s->address[2] % 6];
        c.minify_nearest = !s->min_linear, c.magnify_nearest = !s->mag_linear;
        c.round_to_nearest_even = s->min_linear || s->mag_linear; /* else it takes the texel that the coordinate is in */
        c.normalized_coordinates = s->normalized;
        c.mipmap_mode = s->mip == 0 ? MALI_MIPMAP_MODE_NONE : s->mip == 1 ? MALI_MIPMAP_MODE_NEAREST : s->anisotropy > 1 ? MALI_MIPMAP_MODE_PERFORMANCE_TRILINEAR : MALI_MIPMAP_MODE_TRILINEAR;
        c.minimum_lod = CLAMP(s->lod_min, 0.0f, 31.0f), c.maximum_lod = s->lod_max < 31.0f ? MAX2(s->lod_max, 0.0f) : 31.0f;
        c.compare_function = pan_flip_compare_func((enum mali_func)s->compare); /* the numbers are Metal's, too; the hardware has the sides the other way round */
        if (s->anisotropy > 1) c.maximum_anisotropy = s->anisotropy, c.lod_algorithm = MALI_LOD_ALGORITHM_ANISOTROPIC;
        const float colour = !zero && s->border == 2, alpha = !zero && s->border;
        c.border_color_r = c.border_color_g = c.border_color_b = fui(colour), c.border_color_a = fui(alpha);
    }
    ((struct mali_sampler_packed *)tables->sampler.cpu)[index] = packed;
    return MALI_HANDLE(MALI_TABLE_SAMPLER, index);
}

/* ---- programs ---- */

static uint64_t describe(struct mali_pool *descriptors, const struct pan_shader_info *info, uint64_t binary, unsigned registers, uint64_t preload, enum mali_warp_limit warp) {
    const struct mali_ptr at = MALI_TAKE(descriptors, SHADER_PROGRAM);
    if (!at.gpu) return 0;
    struct mali_shader_program_packed packed;
    pan_pack(&packed, SHADER_PROGRAM, c) {
        c.stage = pan_shader_stage(info);
        if (info->stage == MESA_SHADER_VERTEX) c.vertex_warp_limit = warp;
        if (info->stage == MESA_SHADER_FRAGMENT) c.fragment_coverage_bitmask_type = MALI_COVERAGE_BITMASK_TYPE_GL, c.requires_helper_threads = info->contains_barrier;
        c.register_allocation = pan_register_allocation(registers);
        c.binary = binary;
        c.preload.r48_r63 = preload >> 48;
        c.flush_to_zero_mode = !info->ftz_fp32 ? MALI_FLUSH_TO_ZERO_MODE_PRESERVE_SUBNORMALS : info->ftz_fp16 ? MALI_FLUSH_TO_ZERO_MODE_ALWAYS : MALI_FLUSH_TO_ZERO_MODE_DX11;
    }
    memcpy(at.cpu, &packed, sizeof(packed));
    return at.gpu;
}
bool mali_program_make(struct mali_program *p, const struct mali_function *f, struct mali_pool *code, struct mali_pool *descriptors) {
    const struct pan_shader_info *const i = &f->info;
    *p = (struct mali_program){.function = f};
    if (!f->code.size) return true;
    const struct mali_ptr binary = mali_take(code, f->code.size, 128);
    if (!binary.gpu) return false;
    memcpy(binary.cpu, f->code.data, f->code.size);
    p->descriptor = describe(descriptors, i, binary.gpu, i->work_reg_count, i->preload, MALI_WARP_LIMIT_HALF);
    if (i->stage != MESA_SHADER_VERTEX) return p->descriptor;
    p->plain = describe(descriptors, i, binary.gpu + i->vs.no_psiz_offset, i->work_reg_count, i->preload, MALI_WARP_LIMIT_HALF);
    if (i->vs.secondary_enable && !(p->varying = describe(descriptors, i, binary.gpu + i->vs.secondary_offset, i->vs.secondary_work_reg_count, i->vs.secondary_preload, MALI_WARP_LIMIT_FULL)))
        return false;
    return p->descriptor && p->plain;
}

/* The registers that the hardware loads: what is bound, then the constants that the compiler put there */
static uint64_t registers(struct mali_pool *descriptors, const struct mali_function *f, uint32_t *table, unsigned *count) {
    const struct mali_bindings *b = &f->bindings;
    const unsigned words = f->info.fau.count;
    uint32_t value[PAN_MAX_PUSH] = {0}, more[ARRAY_SIZE(b->in_memory)];
    struct mali_ptr memory = {0};
    if (b->more && !(memory = mali_take(descriptors, 4 * b->more, 64)).gpu) return 0;
    memcpy(&table[MALI_WORD_MORE], &memory.gpu, 8);
    mali_bindings_fill(b, table, value, more);
    if (b->more) memcpy(memory.cpu, more, 4 * b->more);
    pan_fau_foreach_imm(&f->info.fau, i) value[i] = f->info.fau.words[i].constant;
    *count = DIV_ROUND_UP(words, 2);
    if (!words) return 64; /* nobody reads it, but 0 means that there was no memory */
    const struct mali_ptr at = mali_take(descriptors, 8 * *count, 16);
    if (at.gpu) memcpy(at.cpu, value, 8 * *count);
    return at.gpu;
}

/* ---- jobs ---- */

uint64_t mali_stacks_size(const struct mali_gpu *gpu, uint32_t bytes) { return pan_get_total_stack_size(bytes, gpu->stacks, gpu->core_range); }

static uint64_t storage(struct mali_chain *c, const struct mali_function *f, const uint32_t groups[3]) {
    struct pan_tls_info info = {0};
    const bool stack = f->info.tls_size, own = groups && f->info.wls_size;
    if (!own && c->storage[stack] && f->info.tls_size <= c->stacks.bytes) return c->storage[stack];
    if (f->info.tls_size) {
        if (f->info.tls_size > c->stacks.bytes) return 0;
        info.tls.ptr = c->stacks.gpu, info.tls.size = c->stacks.bytes;
    }
    if (own) {
        /* Every core has room for a number of groups at a time. With less room than groups, the others wait */
        const uint32_t size = pan_wls_adjust_size(f->info.wls_size), threads = f->group[0] * f->group[1] * f->group[2];
        const uint64_t most = (uint64_t)util_next_power_of_two(groups[0]) * util_next_power_of_two(groups[1]) * util_next_power_of_two(groups[2]);
        uint32_t n = util_next_power_of_two(DIV_ROUND_UP(c->gpu->threads / c->gpu->tasks, threads) * c->gpu->tasks);
        n = MIN2(n, most);
        while (n > 1 && (uint64_t)size * n * c->gpu->core_range > MOST_LOCAL) n /= 2;
        const struct mali_ptr at = mali_take(c->local, size * n * c->gpu->core_range, 4096);
        if (!at.gpu) return 0;
        info.wls.ptr = at.gpu, info.wls.size = size, info.wls.instances = n;
    }
    const struct mali_ptr at = mali_take(c->descriptors, pan_size(LOCAL_STORAGE), pan_alignment(LOCAL_STORAGE));
    if (!at.gpu) return 0;
    struct mali_local_storage_packed packed;
    GENX(pan_emit_tls)(&info, &packed);
    memcpy(at.cpu, &packed, sizeof(packed));
    if (!own) c->storage[stack] = at.gpu;
    return at.gpu;
}

uint64_t mali_storage(struct mali_chain *c, const struct mali_function *f) { return storage(c, f, NULL); }

bool mali_environment(struct mali_chain *c, struct MALI_SHADER_ENVIRONMENT *e, const struct mali_function *f, uint64_t descriptor, const struct mali_tables *tables,
                      uint32_t *words, const uint32_t groups[3]) {
    unsigned count;
    const uint64_t fau = registers(c->descriptors, f, words, &count), local = storage(c, f, groups);
    if (!fau || !local) return false;
    e->resources = tables->gpu, e->shader = descriptor, e->thread_storage = local, e->fau = count ? fau : 0, e->fau_count = count;
    return true;
}

/* Puts the job at the end of the chain. It starts when those it waits for are done, whatever their order in the chain. The numbers of jobs
 * end at 65,535: those after that have none, and nobody can wait for them */
unsigned mali_add(struct mali_chain *c, struct mali_ptr job, enum mali_job_type type, const unsigned after[2], bool fills_next) {
    struct mali_job_header_packed packed;
    pan_pack(&packed, JOB_HEADER, h) {
        h.type = type, h.index = ++c->jobs <= UINT16_MAX ? c->jobs : 0, h.suppress_prefetch = fills_next;
        h.dependency_1 = after[0] == MALI_NOTHING ? 0 : after[0], h.dependency_2 = after[1] == MALI_NOTHING ? 0 : after[1];
    }
    memcpy(job.cpu, &packed, sizeof(packed));
    if (c->last) c->last[6] = (uint32_t)job.gpu, c->last[7] = job.gpu >> 32; /* the word 'Next' */
    else c->first = job.gpu;
    c->last = job.cpu;
    return c->jobs;
}

/* The job manager cuts a dispatch into tasks of 'step' groups along an axis, and one task runs on one core. So the cut goes along an axis
 * that has something to cut. A task fills a core, but no core gets more than its share (../shader-check/mesa-tasks.patch) */
static uint32_t split(const struct mali_gpu *gpu, const struct mali_function *f, const uint32_t groups[3], enum mali_task_axis *axis) {
    const uint64_t total = (uint64_t)groups[0] * groups[1] * groups[2];
    const uint32_t fit = MIN3(gpu->group_threads, gpu->threads, gpu->registers / (f->info.work_reg_count <= 32 ? 32 : 64)) / (f->group[0] * f->group[1] * f->group[2]);
    uint64_t n = MAX2(MIN2(fit, DIV_ROUND_UP(total, gpu->cores)), 1);
    unsigned a = 0;
    while (a < 2 && n > groups[a]) n = MAX2(n / groups[a], 1), a++;
    *axis = a;
    return MIN3(n, groups[a], (1 << 14) - 1); /* never 0, which would hang the GPU */
}

unsigned mali_dispatch(struct mali_chain *c, const struct mali_dispatch *d) {
    const struct mali_function *f = d->program->function;
    if (!d->program->descriptor || !d->groups[0] || !d->groups[1] || !d->groups[2]) return MALI_NOTHING;
    struct MALI_SHADER_ENVIRONMENT e = {0};
    const struct mali_ptr job = MALI_TAKE(c->pool, COMPUTE_JOB);
    if (!job.gpu || !mali_environment(c, &e, f, d->program->descriptor, d->tables, d->words, d->groups)) return 0;
    struct mali_compute_job_packed packed;
    memset(&packed, 0, sizeof(packed));
    pan_section_pack(&packed, COMPUTE_JOB, PAYLOAD, p) {
        p.workgroup_size_x = f->group[0], p.workgroup_size_y = f->group[1], p.workgroup_size_z = f->group[2];
        p.workgroup_count_x = d->groups[0], p.workgroup_count_y = d->groups[1], p.workgroup_count_z = d->groups[2];
        p.allow_merging_workgroups = f->info.cs.allow_merging_workgroups;
        p.task_increment = split(c->gpu, f, d->groups, &p.task_axis);
        p.compute = e;
    }
    memcpy(job.cpu, &packed, sizeof(packed));
    return mali_add(c, job, MALI_JOB_TYPE_COMPUTE, d->after, d->fills_next);
}

void mali_words_grid(uint32_t *words, const uint32_t groups[3], const uint32_t group[3], const uint32_t *grid) {
    for (int i = 0; i < 3; i++) {
        words[MALI_WORD_SYSTEM + 4 * MALI_SYSTEM_GROUPS + i] = groups[i];
        words[MALI_WORD_PARAMETER + MF_AIR_GRID_PARAM_OFF / 4 + i] = grid ? grid[i] : groups[i] * group[i];
    }
}
