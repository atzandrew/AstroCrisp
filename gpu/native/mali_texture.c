/* SPDX-License-Identifier: MIT */
/* Textures, samplers and their tables. The formats and the code that packs textures are Mesa's (src/panfrost/genxml/v9.xml, src/panfrost/lib). */
#include "mali_jobs_private.h"

#include <math.h>
#include <string.h>

#include "drm-uapi/drm_fourcc.h"
#include "pan_encoder.h"
#include "pan_format.h"
#include "pan_mod.h"
#include "pan_texture.h"
#include "pan_tiling.h"
#include "util/half_float.h"

enum { ENTRY = 32 };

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
void mali_sampler_entry(const struct mali_sampler *s, void *entry) {
    static const uint8_t wrap[] = {MALI_WRAP_MODE_CLAMP_TO_EDGE, MALI_WRAP_MODE_MIRRORED_CLAMP_TO_EDGE, MALI_WRAP_MODE_REPEAT, MALI_WRAP_MODE_MIRRORED_REPEAT,
                                   MALI_WRAP_MODE_CLAMP_TO_BORDER, MALI_WRAP_MODE_CLAMP_TO_BORDER};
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
    memcpy(entry, &packed, sizeof(packed)); /* in one go: a table is write-combined */
}
uint32_t mali_sampler_describe(const struct mali_tables *tables, const struct mali_sampler *s, uint32_t index) {
    if (index >= tables->samplers) return 0;
    mali_sampler_entry(s, (uint8_t *)tables->sampler.cpu + ENTRY * (size_t)index);
    return MALI_HANDLE(MALI_TABLE_SAMPLER, index);
}

/* ---- views ---- */

/* All that Mesa would only assert. Planes for one level: a level of a 3D texture has one for all its slices, the hardware counts the rest itself */
static uint32_t planes(const struct mali_texture *t, const struct mali_view *v, bool writes) {
    const bool solid = t->dimension == MALI_TEXTURE_DIMENSION_3D;
    if (!t->width || !t->height || !t->depth || !t->layers || !t->samples || !t->levels || t->levels > 16 || !v->levels || !v->layers) return 0;
    if (t->width > 65536 || t->height > 65536 || t->depth > 65536 || t->layers > 65536 || (solid ? t->layers : t->depth) != 1 || (t->samples > 1 && t->levels > 1)) return 0;
    if (t->format >= PIPE_FORMAT_COUNT || v->format >= PIPE_FORMAT_COUNT || !t->format || !v->format) return 0;
    if (v->first_level >= t->levels || v->levels > t->levels - v->first_level) return 0;
    if (solid ? v->first_layer || v->layers != 1 : v->first_layer >= t->layers || v->layers > t->layers - v->first_layer) return 0;
    if (solid != (v->dimension == MALI_TEXTURE_DIMENSION_3D) || (t->dimension == MALI_TEXTURE_DIMENSION_1D) != (v->dimension == MALI_TEXTURE_DIMENSION_1D)) return 0;
    if (v->dimension == MALI_TEXTURE_DIMENSION_CUBE && (v->layers % 6 || t->width != t->height || t->samples > 1)) return 0;
    if (!GENX(pan_format_from_pipe_format)(v->format)->hw || !GENX(pan_format_from_pipe_format)(t->format)->hw) return 0;
    /* A compressed texture lies in tiles of another shape than all others, so nothing else can look at it */
    if (util_format_get_blocksize(v->format) != util_format_get_blocksize(t->format) || util_format_get_blockwidth(v->format) != util_format_get_blockwidth(t->format) ||
        util_format_get_blockheight(v->format) != util_format_get_blockheight(t->format) || util_format_is_compressed(v->format) != util_format_is_compressed(t->format)) return 0;
    if (writes && (util_format_is_compressed(v->format) || util_format_is_depth_or_stencil(v->format))) return 0;
    if (v->texels && (t->dimension != MALI_TEXTURE_DIMENSION_2D || t->tiled || v->texels > (uint64_t)t->width * t->height)) return 0;
    return v->layers;
}
uint32_t mali_view_size(const struct mali_texture *t, const struct mali_view *v, bool writes) {
    return planes(t, v, writes) * v->levels * (writes ? 2 : 1) * pan_size(NULL_PLANE);
}
bool mali_view_describe(const struct mali_texture *t, const struct mali_view *v, bool writes, uint64_t pixels, struct mali_ptr parts, void *entry) {
    struct mali_image i;
    const uint32_t n = planes(t, v, writes);
    if (!n || !mali_image_make(t, pixels, &i)) return false;
    const bool solid = t->dimension == MALI_TEXTURE_DIMENSION_3D;
    struct pan_image_view view = {
        .format = v->format, .dim = v->dimension, .first_level = v->first_level, .last_level = v->first_level + v->levels - 1, .first_layer_or_z_slice = v->first_layer,
        .last_layer_or_z_slice = solid ? t->depth - 1 : v->first_layer + v->layers - 1, .swizzle = {v->swizzle[0], v->swizzle[1], v->swizzle[2], v->swizzle[3]},
        .planes = {{&i.image, 0}}, .nr_samples = t->samples, .min_lod = v->min_lod,
    };
    const uint32_t bytes = n * pan_size(NULL_PLANE);
    struct pan_ptr at = {.cpu = parts.cpu, .gpu = parts.gpu};
    struct mali_texture_packed packed;
    GENX(pan_sampled_texture_emit)(&view, &packed, &at);
    memcpy(entry, &packed, sizeof(packed));
    at.cpu = (uint8_t *)at.cpu + bytes * v->levels, at.gpu += bytes * v->levels;
    for (uint32_t l = 0; writes && l < v->levels; l++, at.cpu = (uint8_t *)at.cpu + bytes, at.gpu += bytes) {
        view.first_level = view.last_level = v->first_level + l;
        if (v->dimension == MALI_TEXTURE_DIMENSION_CUBE) view.dim = MALI_TEXTURE_DIMENSION_2D; /* a side is a layer there */
        if (solid) view.last_layer_or_z_slice = u_minify(t->depth, v->first_level + l) - 1;
        GENX(pan_storage_texture_emit)(&view, &packed, &at);
        memcpy((uint8_t *)entry + ENTRY * (1 + l), &packed, sizeof(packed));
    }
    return true;
}

/* ---- the CPU's copies ---- */

static void copy(const struct mali_texture *t, const struct mali_cpu_copy *c, bool store) {
    struct mali_place at[16];
    if (t->samples > 1 || c->level >= t->levels || !c->width || !c->height || !mali_texture_layout(t, at)) return;
    const enum pipe_format f = t->format;
    const uint32_t bw = util_format_get_blockwidth(f), bh = util_format_get_blockheight(f), size = util_format_get_blocksize(f);
    const uint32_t columns = DIV_ROUND_UP(c->width, bw), lines = DIV_ROUND_UP(c->height, bh), row = at[c->level].row_bytes;
    uint8_t *const pixels = (uint8_t *)c->pixels + at[c->level].offset + c->layer * at[c->level].layer_bytes, *const rows = c->rows;
    if (!t->tiled) {
        for (uint32_t y = 0; y < lines; y++) {
            uint8_t *const p = pixels + (uint64_t)row * (c->y / bh + y) + (uint64_t)size * (c->x / bw), *const r = rows + (uint64_t)c->row_bytes * y;
            store ? memcpy(p, r, (size_t)size * columns) : memcpy(r, p, (size_t)size * columns);
        }
        return;
    }
    if (!(((uintptr_t)rows | c->row_bytes) & (size - 1))) {
        if (store) pan_store_tiled_image(pixels, rows, c->x, c->y, columns * bw, lines * bh, row, c->row_bytes, f, PAN_INTERLEAVE_NONE);
        else pan_load_tiled_image(rows, pixels, c->x, c->y, columns * bw, lines * bh, c->row_bytes, row, f, PAN_INTERLEAVE_NONE);
        return;
    }
    /* Mesa counts on rows where each pixel is aligned, and a program's may lie anywhere */
    enum { SIDE = 32 };
    _Alignas(16) uint8_t part[SIDE * SIDE * 16];
    for (uint32_t y = 0; y < lines; y += SIDE)
        for (uint32_t x = 0; x < columns; x += SIDE) {
            const uint32_t w = MIN2(SIDE, columns - x), h = MIN2(SIDE, lines - y), px = c->x + x * bw, py = c->y + y * bh;
            uint8_t *const r = rows + (uint64_t)c->row_bytes * y + (uint64_t)size * x;
            for (uint32_t n = 0; store && n < h; n++) memcpy(part + n * SIDE * size, r + (uint64_t)c->row_bytes * n, (size_t)size * w);
            if (store) pan_store_tiled_image(pixels, part, px, py, w * bw, h * bh, row, SIDE * size, f, PAN_INTERLEAVE_NONE);
            else pan_load_tiled_image(part, pixels, px, py, w * bw, h * bh, SIDE * size, row, f, PAN_INTERLEAVE_NONE);
            for (uint32_t n = 0; !store && n < h; n++) memcpy(r + (uint64_t)c->row_bytes * n, part + n * SIDE * size, (size_t)size * w);
        }
}
void mali_texture_read(const struct mali_texture *t, const struct mali_cpu_copy *c) { copy(t, c, false); }
void mali_texture_write(const struct mali_texture *t, const struct mali_cpu_copy *c) { copy(t, c, true); }
