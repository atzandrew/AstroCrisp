/* SPDX-License-Identifier: MIT */
/* Does the GPU see textures as ../mali_formats.c and ../mali_texture.c say? Every format read, filtered, written by a kernel and drawn to; views of parts, with other formats,
 * types and swizzles; texture buffers; the last entry of a table of which only the beginning has memory. Every texel is compared with what Mesa's formats make of the bytes.
 * At the end questions whose answers decide what the driver may offer: they are no mistakes, whatever comes out.
 *
 * native_textures FOLDER [PART]: where place.air and paint.air are, as for native_states. PART: read, write, draw, views, buffers, last, questions.
 * PLANT=1 to 7 makes a mistake that has to be found: 1 to 5 on the GPU, 6 and 7 without one, too (NO_GPU=1). */
#include "screen.h"

#include "compiler/nir/nir_builder.h"
#include "job_check.h"
#include "mali_builtin.h"

enum { D1 = MALI_TEXTURE_DIMENSION_1D, D2 = MALI_TEXTURE_DIMENSION_2D, D3 = MALI_TEXTURE_DIMENSION_3D, CUBE = MALI_TEXTURE_DIMENSION_CUBE };
enum { PIECE = 2048, NAMED = 1 << 20, MOST = 1 << 16 }; /* entries with memory, entries that the table says it has, threads in a job */
typedef union { float f[4]; uint32_t u[4]; } value;
struct at { union { int32_t i[3]; float f[3]; }; float lod; }; /* where a thread reads or writes. For texels the level is a whole number, too */
static struct mali_ptr entries, texels;
static uint32_t next = MALI_EMPTY_TEXTURES, nearest, linear;
static unsigned plant, lines;
static uint64_t state = 1;

static uint32_t some(uint32_t n) { return state = state * 6364136223846793005ull + 1442695040888963407ull, (uint32_t)((state >> 33) % n); }
static float part(void) { return some(1 << 20) / (float)((1 << 20) - 1); }

/* ---- results ---- */

struct report { char name[120], where[200]; unsigned wrong, all; float worst; };
static void compare(struct report *r, const value *got, const value *want, bool whole, float limit, unsigned channels, const char *place, unsigned number) {
    bool off = false;
    for (unsigned c = 0; c < channels; c++) {
        if (whole) { off |= got->u[c] != want->u[c]; continue; }
        const float d = fabsf(got->f[c] - want->f[c]) / fmaxf(1, fabsf(want->f[c]));
        if (!(d <= limit)) off = true;
        if (!(d <= r->worst)) r->worst = isnan(d) ? 1e9f : d;
    }
    r->all++;
    if (off && !r->wrong++) {
        if (whole) snprintf(r->where, sizeof(r->where), ": %s %u is %#x %#x %#x %#x, not %#x %#x %#x %#x", place, number, got->u[0], got->u[1], got->u[2], got->u[3], want->u[0], want->u[1], want->u[2], want->u[3]);
        else snprintf(r->where, sizeof(r->where), ": %s %u is %g %g %g %g, not %g %g %g %g", place, number, got->f[0], got->f[1], got->f[2], got->f[3], want->f[0], want->f[1], want->f[2], want->f[3]);
    }
}
static bool question;
static void tell(const struct report *r) {
    lines++;
    if (dry) return;
    printf("  %s %-58s %u of %u wrong, worst off by %.6f%s\n", question ? (r->wrong ? "no    " : "yes   ") : r->wrong ? "WRONG " : "ok    ", r->name, r->wrong, r->all, r->worst, r->where);
    if (!question && (r->wrong || !r->all)) bad = 1;
    fflush(stdout);
}
#define REPORT(...) ({ struct report r_ = {0}; snprintf(r_.name, sizeof(r_.name), __VA_ARGS__); r_; })

/* ---- kernels: each thread has a place in buffer 1, and writes to buffer 0 or takes from buffer 2 ---- */

enum what { FETCH, SAMPLE, STORE, SIZE };
struct key { uint8_t what, dimension, array, type; }; /* type: 0 floats, 1 and 2 whole numbers without and with a sign */
static nir_def *buffer(nir_builder *b, unsigned n) { return nir_load_push_constant(b, 1, 64, nir_imm_int(b, 0), .base = 8 * n, .range = 8); }
static const struct mali_program *kernel(struct key k) {
    static struct { struct key key; struct mali_function function; struct mali_program program; } all[64];
    static unsigned count;
    for (unsigned i = 0; i < count; i++) if (!memcmp(&all[i].key, &k, sizeof(k))) return &all[i].program;
    nir_builder start = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, mf_nir_options(NULL), "texture"), *const b = &start;
    b->shader->info.workgroup_size[0] = 64, b->shader->info.workgroup_size[1] = b->shader->info.workgroup_size[2] = 1;
    static const enum glsl_sampler_dim DIM[] = {[D1] = GLSL_SAMPLER_DIM_1D, [D2] = GLSL_SAMPLER_DIM_2D, [D3] = GLSL_SAMPLER_DIM_3D, [CUBE] = GLSL_SAMPLER_DIM_CUBE};
    static const nir_alu_type TYPE[] = {nir_type_float32, nir_type_uint32, nir_type_int32};
    nir_def *const offset = nir_u2u64(b, nir_imul_imm(b, nir_channel(b, nir_load_global_invocation_id(b, 32), 0), 16));
    nir_def *const at = nir_load_global(b, 4, 32, nir_iadd(b, buffer(b, 1), offset), .align_mul = 16), *const level = nir_channel(b, at, 3);
    const unsigned axes = (k.dimension == D1 ? 1 : k.dimension == D2 ? 2 : 3) + k.array;
    nir_def *v, *const place = nir_trim_vector(b, at, MIN2(axes, 3));
    if (k.what == STORE) {
        v = nir_load_global(b, 4, 32, nir_iadd(b, buffer(b, 2), offset), .align_mul = 16);
        nir_image_store(b, nir_imm_int(b, 0), nir_pad_vector_imm_int(b, place, 0, 4), nir_undef(b, 1, 32), v, nir_f2i32(b, level), .image_dim = DIM[k.dimension], .image_array = k.array,
                        .access = ACCESS_NON_READABLE, .src_type = TYPE[k.type]);
    } else {
        if (k.what == FETCH) v = nir_txf(b, place, .lod = nir_f2i32(b, level), .texture_index = 0, .dim = DIM[k.dimension], .is_array = k.array, .dest_type = TYPE[k.type]);
        else if (k.what == SAMPLE) v = nir_build_tex(b, nir_texop_txl, .coord = k.dimension == CUBE && k.array ? nir_pad_vector_imm_int(b, place, 0, 4) : place, .lod = level, .texture_index = 0, .sampler_index = 0,
                                                     .dim = DIM[k.dimension], .is_array = k.array, .dest_type = TYPE[k.type]);
        else v = nir_pad_vector_imm_int(b, nir_txs(b, .lod = nir_f2i32(b, level), .texture_index = 0, .dim = DIM[k.dimension], .is_array = k.array, .dest_type = nir_type_int32), 0, 4);
        nir_store_global(b, v, nir_iadd(b, buffer(b, 0), offset), .align_mul = 16);
    }
    nir_shader *const nir = b->shader;
    const struct nir_lower_compute_system_values_options none = {0};
    NIR_PASS(_, nir, nir_lower_compute_system_values, &none);
    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
    char err[512] = "";
    if (count == ARRAY_SIZE(all)) DIE("too many kernels");
    all[count].key = k;
    if (!mali_builtin_compile(nir, &all[count].function, err, sizeof(err))) DIE("kernel %u for dimension %u: %s", k.what, k.dimension, err);
    NEED(mali_program_make(&all[count].program, &all[count].function, &code, &descriptors));
    return &all[count++].program;
}
/* What each of 'n' places gives, or NULL without a GPU. 'values': what is stored there */
static const value *run(struct key k, uint32_t handle, uint32_t sampler, const struct at *places, unsigned n, const value *values, struct report *r) {
    static uint32_t words[MALI_WORDS + 1];
    static struct memory from, to, in;
    if (!from.size) NEED((from = gpu_memory(16 * MOST, 0)).at.gpu && (to = gpu_memory(16 * MOST, 0)).at.gpu && (in = gpu_memory(16 * MOST, 0)).at.gpu);
    const unsigned all = ALIGN_POT(n, 64);
    if (!n || all > MOST) DIE("%u threads", n);
    memcpy(from.at.cpu, places, sizeof(*places) * n), memset(to.at.cpu, 0xee, 16 * all);
    if (values) memcpy(in.at.cpu, values, 16 * n);
    for (unsigned i = n; i < all; i++) { /* the rest of the last group does what the last thread does */
        ((struct at *)from.at.cpu)[i] = places[n - 1];
        if (values) ((value *)in.at.cpu)[i] = values[n - 1];
    }
    memset(words, 0, sizeof(words));
    for (unsigned i = 0; i < 31; i++) set_buffer(words, i, MALI_NULL_ADDRESS);
    set_buffer(words, 0, to.at.gpu), set_buffer(words, 1, from.at.gpu), set_buffer(words, 2, in.at.gpu);
    words[MALI_WORD_TEXTURE] = handle, words[MALI_WORD_SAMPLER] = sampler;
    chain = (struct mali_chain){.gpu = &gpu, .pool = &pool, .descriptors = &descriptors, .local = &local, .frame = &frame};
    const uint32_t groups[3] = {all / 64, 1, 1}, group[3] = {64, 1, 1};
    mali_words_grid(words, groups, group, NULL);
    struct mali_dispatch d = {.program = kernel(k), .tables = &tables, .words = words, .groups = {all / 64, 1, 1}};
    NEED(mali_dispatch(&chain, &d) == MALI_ADDED);
    const char *const fault = gpu_run(&(struct mali_work){.first = chain.first}, 5000);
    if (fault) { printf("  %s %s: %s\n", question ? "no    " : "WRONG ", r->name, fault), fflush(stdout), bad |= !question; return NULL; }
    return dry ? NULL : to.at.cpu;
}

/* ---- textures, with all their texels beside them as rows without gaps ---- */

struct image { struct mali_texture t; struct mali_place place[16]; struct memory memory; uint8_t *raw[16]; };
static unsigned least(unsigned n, unsigned level) { return MAX2(n >> level, 1); }
static unsigned columns(const struct image *i, unsigned l) { return DIV_ROUND_UP(least(i->t.width, l), util_format_get_blockwidth(i->t.format)); }
static unsigned rows(const struct image *i, unsigned l) { return DIV_ROUND_UP(least(i->t.height, l), util_format_get_blockheight(i->t.format)); }
static unsigned slices(const struct image *i, unsigned l) { return i->t.dimension == D3 ? least(i->t.depth, l) : i->t.layers; }
static size_t picture_bytes(const struct image *i, unsigned l) { return (size_t)columns(i, l) * rows(i, l) * util_format_get_blocksize(i->t.format); }
static unsigned type_of(enum pipe_format f) { return util_format_is_pure_uint(f) || f == PIPE_FORMAT_S8_UINT ? 1 : util_format_is_pure_sint(f) ? 2 : 0; }

static bool is_shared(enum pipe_format f) { return f == PIPE_FORMAT_R8G8_R8B8_UNORM || f == PIPE_FORMAT_G8R8_B8R8_UNORM; }
static void random_value(enum pipe_format f, value *v) {
    const struct util_format_description *const d = util_format_description(f);
    for (unsigned c = 0; c < 4; c++) {
        const unsigned s = d->swizzle[c], bits = s < 4 ? d->channel[s].size : 8;
        const uint32_t any = some(1u << 31) << 1 ^ some(1u << 31);
        if (type_of(f) == 1) v->u[c] = bits > 31 ? any : any & ((1u << bits) - 1);
        else if (type_of(f) == 2) v->u[c] = bits > 31 ? any : (uint32_t)((int32_t)(any << (32 - bits)) >> (32 - bits));
        else v->f[c] = util_format_is_snorm(f) ? 2 * part() - 1 : f == PIPE_FORMAT_R11G11B10_FLOAT || f == PIPE_FORMAT_R9G9B9E5_FLOAT ? 8 * part() : util_format_is_float(f) ? 16 * part() - 8 : part();
    }
}
/* A block of one colour, and which one that is */
static void random_block(enum pipe_format f, uint8_t *to) {
    const unsigned size = util_format_get_blocksize(f);
    const struct util_format_description *const d = util_format_description(f);
    memset(to, 0, size);
    if (d->layout == UTIL_FORMAT_LAYOUT_ASTC) { /* a "void extent": four numbers of 16 bits */
        static const uint8_t head[8] = {0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
        memcpy(to, head, 8);
        for (unsigned i = 8; i < 16; i++) to[i] = (uint8_t)some(256);
        return;
    }
    const bool r11 = f == PIPE_FORMAT_ETC2_R11_UNORM || f == PIPE_FORMAT_ETC2_R11_SNORM || f == PIPE_FORMAT_ETC2_RG11_UNORM || f == PIPE_FORMAT_ETC2_RG11_SNORM;
    for (unsigned half = 0; half < size / 8; half++) {
        uint8_t *const b = to + 8 * half;
        if (r11 || (size == 16 && !half)) { /* a base, 1 times the fifth step of the first table, for all: + 2 */
            static const uint8_t fifth[6] = {0x92, 0x49, 0x24, 0x92, 0x49, 0x24};
            b[0] = (uint8_t)(util_format_is_snorm(f) ? (int)some(201) - 100 : (int)some(240)), b[1] = 1 << 4, memcpy(b + 2, fifth, 6);
        } else { /* both halves the same colour of 5 bits, and the small step up of the first table, for all: + 2 */
            for (unsigned c = 0; c < 3; c++) b[c] = (uint8_t)(some(31) << 3);
            b[3] = 2;
        }
    }
}
static float srgb(float v) { return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f); }
static value block_value(enum pipe_format f, const uint8_t *b) {
    const struct util_format_description *const d = util_format_description(f);
    value v = {{0, 0, 0, 1}};
    if (d->layout == UTIL_FORMAT_LAYOUT_ASTC) for (unsigned c = 0; c < 4; c++) v.f[c] = (b[8 + 2 * c] | b[9 + 2 * c] << 8) / 65535.f;
    else if (f == PIPE_FORMAT_ETC2_R11_UNORM || f == PIPE_FORMAT_ETC2_RG11_UNORM) for (unsigned c = 0; c < util_format_get_blocksize(f) / 8; c++) v.f[c] = (b[8 * c] * 8 + 4 + 2 * 8) / 2047.f;
    else if (f == PIPE_FORMAT_ETC2_R11_SNORM || f == PIPE_FORMAT_ETC2_RG11_SNORM) for (unsigned c = 0; c < util_format_get_blocksize(f) / 8; c++) v.f[c] = ((int8_t)b[8 * c] * 8 + 2 * 8) / 1023.f;
    else {
        if (util_format_get_blocksize(f) == 16) v.f[3] = (b[0] + 2) / 255.f, b += 8;
        for (unsigned c = 0; c < 3; c++) v.f[c] = MIN2((b[c] >> 3) * 8 + (b[c] >> 5) + 2, 255) / 255.f;
    }
    /* as sRGB, ASTC has only the upper 8 bits of each channel, and of alpha too */
    if (util_format_is_srgb(f) && d->layout == UTIL_FORMAT_LAYOUT_ASTC) for (unsigned c = 0; c < 4; c++) v.f[c] = (float)b[9 + 2 * c] / 255;
    for (unsigned c = 0; c < 3 && util_format_is_srgb(f); c++) v.f[c] = srgb(v.f[c]);
    return v;
}
/* What a texel is for a shader */
static value texel(const struct image *i, enum pipe_format seen, unsigned l, unsigned slice, unsigned x, unsigned y) {
    const unsigned size = util_format_get_blocksize(i->t.format), bw = util_format_get_blockwidth(i->t.format), bh = util_format_get_blockheight(i->t.format);
    const uint8_t *const raw = i->raw[l] + slice * picture_bytes(i, l) + ((size_t)(y / bh) * columns(i, l) + x / bw) * size;
    value v = {{0, 0, 0, 1}};
    if (is_shared(seen)) { /* y u y v, or u y v y */
        const unsigned first = seen == PIPE_FORMAT_G8R8_B8R8_UNORM;
        return (value){{raw[first + 2 * (x % 2)] / 255.f, raw[1 - first] / 255.f, raw[3 - first] / 255.f, 1}};
    }
    if (util_format_is_compressed(seen)) return block_value(seen, raw);
    if (seen == PIPE_FORMAT_Z32_FLOAT) memcpy(v.f, raw, 4);
    else if (seen == PIPE_FORMAT_Z16_UNORM) v.f[0] = (raw[0] | raw[1] << 8) / 65535.f;
    else if (seen == PIPE_FORMAT_S8_UINT) v.u[0] = raw[0], v.u[3] = 1;
    else util_format_unpack_rgba(seen, &v, raw, 1);
    return v;
}
static void picture_copy(const struct image *i, unsigned l, unsigned slice, uint8_t *raw, bool store) {
    const struct mali_cpu_copy c = {.level = l, .layer = slice, .width = least(i->t.width, l), .height = least(i->t.height, l), .row_bytes = columns(i, l) * util_format_get_blocksize(i->t.format),
                                    .rows = raw, .pixels = i->memory.at.cpu};
    store ? mali_texture_write(&i->t, &c) : mali_texture_read(&i->t, &c);
}
static struct image image_make(struct mali_texture t) {
    struct image i = {.t = t};
    if (!t.depth) i.t.depth = 1;
    if (!t.layers) i.t.layers = 1;
    if (!t.levels) i.t.levels = 1;
    i.t.samples = 1;
    const uint64_t bytes = mali_texture_layout(&i.t, i.place);
    if (!bytes) DIE("%s has no layout", util_format_name(t.format));
    NEED((i.memory = gpu_memory(bytes, 0)).at.gpu);
    const unsigned size = util_format_get_blocksize(t.format);
    for (unsigned l = 0; l < i.t.levels; l++) {
        const size_t each = picture_bytes(&i, l), n = each * slices(&i, l);
        i.raw[l] = malloc(n);
        for (size_t at = 0; at < n; at += size) {
            value v;
            uint8_t *const p = i.raw[l] + at;
            if (is_shared(t.format)) { for (unsigned k = 0; k < size; k++) p[k] = (uint8_t)some(256); continue; }
            if (util_format_is_compressed(t.format)) { random_block(t.format, p); continue; }
            if (t.format == PIPE_FORMAT_Z32_FLOAT) { const float z = part(); memcpy(p, &z, 4); continue; }
            if (util_format_is_depth_or_stencil(t.format)) { for (unsigned k = 0; k < size; k++) p[k] = (uint8_t)some(256); continue; }
            random_value(t.format, &v), util_format_pack_rgba(t.format, p, &v, 1);
        }
        for (unsigned s = 0; s < slices(&i, l); s++) picture_copy(&i, l, s, i.raw[l] + s * each, true);
    }
    return i;
}
static void image_free(struct image *i) { for (unsigned l = 0; l < i->t.levels; l++) free(i->raw[l]); } /* the kernel's memory stays until the end */
/* After a write: everything as in 'raw', to the last byte, or nearly for what a shader has rounded */
static void image_look(const struct image *i, struct report *r, float limit) {
    for (unsigned l = 0; l < i->t.levels; l++) for (unsigned s = 0; s < slices(i, l); s++) {
        struct image now = *i;
        now.raw[l] = malloc(picture_bytes(i, l) * slices(i, l));
        picture_copy(i, l, s, now.raw[l] + s * picture_bytes(i, l), false);
        for (unsigned y = 0; y < least(i->t.height, l); y++) for (unsigned x = 0; x < least(i->t.width, l); x++) {
            const value got = texel(&now, i->t.format, l, s, x, y), want = texel(i, i->t.format, l, s, x, y);
            char place[40];
            snprintf(place, sizeof(place), "level %u, slice %u, y %u, x", l, s, y);
            compare(r, &got, &want, type_of(i->t.format), limit, 4, place, x);
        }
        free(now.raw[l]);
    }
}

/* ---- entries ---- */

static const uint8_t PLAIN[4] = {PIPE_SWIZZLE_X, PIPE_SWIZZLE_Y, PIPE_SWIZZLE_Z, PIPE_SWIZZLE_W};
static struct mali_view whole(const struct mali_texture *t) {
    struct mali_view v = {.format = t->format, .dimension = t->dimension, .levels = t->levels, .layers = t->layers};
    return memcpy(v.swizzle, PLAIN, 4), v;
}
static uint32_t describe_at(uint32_t index, const struct image *i, const struct mali_view *v, bool writes) {
    const uint32_t size = mali_view_size(&i->t, v, writes), count = 1 + (writes ? v->levels : 0);
    const struct mali_ptr parts = size ? mali_take(&descriptors, size, 64) : (struct mali_ptr){0};
    if (index + count > PIECE) DIE("the table is full");
    if (!parts.gpu || !mali_view_describe(&i->t, v, writes, i->memory.at.gpu + (plant == 7 ? 1ull << 30 : 0), parts, (uint8_t *)entries.cpu + MALI_ENTRY * index)) DIE("no view of %s as %s", util_format_name(i->t.format), util_format_name(v->format));
    if (plant == 6) memset((uint8_t *)entries.cpu + MALI_ENTRY * index, 0xff, MALI_ENTRY); /* nonsense in the table */
    return MALI_HANDLE(MALI_TABLE_TEXTURE, index);
}
/* Nothing runs any more when a test begins, so all of them use the same entries */
static uint32_t describe(const struct image *i, const struct mali_view *v, bool writes) {
    const uint32_t count = 1 + (writes ? v->levels : 0);
    if (next + count > PIECE - 64) next = MALI_EMPTY_TEXTURES;
    next += count;
    return describe_at(next - count, i, v, writes);
}
static value swizzled(const value *v, const uint8_t s[4], bool is_whole) {
    value to;
    for (unsigned c = 0; c < 4; c++) {
        if (s[c] < 4) to.u[c] = v->u[s[c]];
        else if (is_whole) to.u[c] = s[c] == PIPE_SWIZZLE_1;
        else to.f[c] = s[c] == PIPE_SWIZZLE_1;
    }
    return to;
}
static unsigned channels(enum pipe_format f) { return util_format_is_depth_or_stencil(f) ? 1 : 4; } /* of a depth, Metal only says what the first is */
static float limit_of(enum pipe_format f) { return util_format_is_srgb(f) ? .003f : util_format_is_compressed(f) ? .004f : 2e-5f; }

static struct at place[MOST];
static value want[MOST];
/* Every texel of a view. 2D arrays, 2D, 3D and 1D */
static void fetch_all(const struct image *i, const struct mali_view *v, bool array, const char *name) {
    const unsigned type = type_of(v->format);
    struct report r = REPORT("%s", name);
    unsigned n = 0;
    for (unsigned l = 0; l < v->levels; l++) {
        const unsigned level = v->first_level + l;
        for (unsigned s = 0; s < (v->dimension == D3 ? slices(i, level) : v->layers); s++) for (unsigned y = 0; y < least(i->t.height, level); y++) for (unsigned x = 0; x < least(i->t.width, level); x++) {
            if (n == MOST) DIE("%s: too large", name);
            place[n] = (struct at){.i = {(int)x, (int)(v->dimension == D1 ? s : y), (int)s}, .lod = (float)l};
            const value t = texel(i, v->format, level, v->first_layer + s, x, y);
            want[n++] = swizzled(&t, v->swizzle, type);
        }
    }
    struct mali_view seen = *v;
    if (plant == 1) seen.swizzle[0] = v->swizzle[1], seen.swizzle[1] = v->swizzle[0];
    const value *const got = run((struct key){FETCH, v->dimension, array, (uint8_t)type}, describe(i, &seen, false), 0, place, n, NULL, &r);
    for (unsigned k = 0; got && k < n; k++) compare(&r, &got[k], &want[k], type, limit_of(v->format), channels(v->format), "texel", k);
    if (got || dry) tell(&r);
}

/* ---- the tests ---- */

static const char *name_of(uint32_t metal) { static char s[80]; return snprintf(s, sizeof(s), "%u %s", metal, util_format_short_name(mali_format_of(metal)->pipe)), s; }
#define EACH_FORMAT(f, bit) for (uint32_t metal = 1; metal < 700; metal++) for (const struct mali_format_info *f = mali_format_of(metal); f && f->can & (bit); f = NULL)

static void filter(const struct image *i, uint32_t metal, unsigned layer) {
    /* in the corner of four texels, all count the same */
    struct report r = REPORT("%s, between four texels", name_of(metal));
    const unsigned l = i->t.levels > 1, w = least(i->t.width, l), h = least(i->t.height, l);
    const struct mali_view v = whole(&i->t);
    unsigned n = 0;
    for (unsigned y = 0; y + 1 < h; y++) for (unsigned x = 0; x + 1 < w; x++) {
        value sum = {{0}};
        for (unsigned k = 0; k < 4; k++) { const value t = texel(i, i->t.format, l, layer, x + k % 2, y + k / 2); for (unsigned c = 0; c < 4; c++) sum.f[c] += t.f[c] / 4; }
        place[n] = (struct at){.f = {(x + 1.f) / w, (y + 1.f) / h, (float)layer}, .lod = (float)l}, want[n++] = sum;
    }
    const value *const got = run((struct key){SAMPLE, D2, true, 0}, describe(i, &v, false), linear, place, n, NULL, &r);
    for (unsigned k = 0; got && k < n; k++) compare(&r, &got[k], &want[k], false, .01f, channels(i->t.format), "corner", k);
    if (got || dry) tell(&r);
}
static void part_read(void) {
    EACH_FORMAT(f, MALI_CAN_SAMPLE) {
        if (metal == 260) continue; /* its depth is 252, its stencil 253 */
        struct image i = image_make((struct mali_texture){.format = f->pipe, .dimension = D2, .tiled = true, .width = 45, .height = 26, .layers = 2, .levels = 3});
        struct mali_view v = whole(&i.t);
        memcpy(v.swizzle, f->swizzle, 4);
        fetch_all(&i, &v, true, name_of(metal));
        if (f->can & MALI_CAN_FILTER) filter(&i, metal, 1);
        image_free(&i);
        if (f->compressed) continue;
        i = image_make((struct mali_texture){.format = f->pipe, .dimension = D2, .width = 45, .height = 26, .row_bytes = ALIGN_POT(45 * f->block_bytes, 64) + 64});
        v = whole(&i.t);
        char name[100];
        snprintf(name, sizeof(name), "%s, in rows", name_of(metal)), fetch_all(&i, &v, false, name), image_free(&i);
    }
}

/* One level and slice of a texture, by a kernel; the others stay as they are */
static void store(struct image *i, const struct mali_view *v, unsigned level, unsigned slice, bool array, const char *name, float limit) {
    static value values[MOST];
    struct report r = REPORT("%s", name);
    const unsigned type = type_of(v->format), l = v->first_level + level, s = v->first_layer + slice, size = util_format_get_blocksize(v->format);
    unsigned n = 0;
    for (unsigned y = 0; y < least(i->t.height, l); y++) for (unsigned x = 0; x < least(i->t.width, l); x++) {
        uint8_t *const raw = i->raw[l] + s * picture_bytes(i, l) + ((size_t)y * columns(i, l) + x) * size;
        random_value(v->format, &values[n]), util_format_pack_rgba(v->format, raw, &values[n], 1), util_format_unpack_rgba(v->format, &values[n], raw, 1); /* what the format can hold */
        place[n++] = (struct at){.i = {(int)x, (int)(v->dimension == D1 ? slice : y), (int)slice}, .lod = (float)(plant == 2 ? 0 : level)};
    }
    const value *const ran = run((struct key){STORE, v->dimension, array, (uint8_t)type}, describe(i, v, true), 0, place, n, values, &r);
    if (ran) image_look(i, &r, limit);
    if (ran || dry) tell(&r);
}
static void part_write(void) {
    EACH_FORMAT(f, MALI_CAN_WRITE) {
        struct image i = image_make((struct mali_texture){.format = f->pipe, .dimension = D2, .tiled = true, .width = 45, .height = 26, .layers = 3, .levels = 3});
        struct mali_view v = whole(&i.t);
        store(&i, &v, 1, 2, true, name_of(metal), 2e-5f), image_free(&i);
    }
    static const struct { uint8_t dimension; bool tiled; unsigned width, height, depth, layers; const char *name; } shapes[] = {
        {D1, false, 77, 1, 1, 1, "1D"}, {D1, false, 77, 1, 1, 3, "1D array"}, {D3, true, 33, 18, 9, 1, "3D"}, {D2, false, 45, 26, 1, 1, "2D in rows"}, {CUBE, true, 24, 24, 1, 12, "cubes"}};
    for (unsigned k = 0; k < ARRAY_SIZE(shapes); k++) {
        struct image i = image_make((struct mali_texture){.format = PIPE_FORMAT_R8G8B8A8_UNORM, .dimension = shapes[k].dimension, .tiled = shapes[k].tiled, .width = shapes[k].width, .height = shapes[k].height,
                                                          .depth = shapes[k].depth, .layers = shapes[k].layers, .levels = shapes[k].tiled ? 3 : 1});
        struct mali_view v = whole(&i.t);
        if (v.dimension == CUBE) v.dimension = D2; /* to write, sides are layers */
        store(&i, &v, i.t.levels - 1, shapes[k].layers - 1 + (shapes[k].depth > 1), shapes[k].layers > 1, shapes[k].name, 2e-5f), image_free(&i);
    }
}

static const char *folder;
/* Clears a level and layer and draws a triangle there. The rest of the texture stays as it is */
static void draw(uint32_t metal, enum pipe_format format, float limit) {
    enum { LEVEL = 1, LAYER = 2 };
    struct image i = image_make((struct mali_texture){.format = format, .dimension = D2, .tiled = true, .width = 90, .height = 58, .layers = 3, .levels = 3});
    const unsigned w = 45, h = 29, type = type_of(format), size = util_format_get_blocksize(format);
    struct report r = REPORT("%u %s%s", metal, util_format_short_name(format), type ? ", cleared" : "");
    value back, paint = {{.75f, .25f, 1, format == PIPE_FORMAT_B5G5R5A1_UNORM ? .75f : .5f /* for one bit it would be right in the middle */}};
    uint8_t cleared[16], painted[16];
    random_value(format, &back), util_format_pack_rgba(format, cleared, &back, 1);
    if (!type) util_format_pack_rgba(format, painted, &paint, 1);
    struct mali_pass p = {.width = w, .height = h, .samples = 1, .targets = 1, .target = {{.texture = i.t, .pixels = i.memory.at.gpu, .level = LEVEL, .layer = plant == 3 ? 0 : LAYER, .clear = true, .store = true}}};
    memcpy(p.target[0].color, &back, 16);
    pass_start(&p);
    static const float t[3][2] = {{3.3f, 2.2f}, {41.1f, 7.7f}, {14.4f, 27.6f}};
    if (!type) {
        struct mali_source v = source(folder, "place"), f = source(folder, "paint");
        struct mali_fixed fixed = {.samples = 1, .format = {format}, .blend = {{.color_mask = 15}}};
        struct mali_function *const made = calloc(2, sizeof(*made));
        struct mali_pipeline *const line = calloc(1, sizeof(*line));
        char err[1024] = "";
        if (!mali_compile_pair(&v, &f, &fixed, 0, &made[0], &made[1], err, sizeof(err))) DIE("%s: %s", r.name, err);
        NEED(mali_pipeline_make(line, &(struct mali_pipeline_info){.vertex = &made[0], .fragment = &made[1], .fixed = &fixed}, &code, &descriptors));
        float corner[3][4];
        for (unsigned k = 0; k < 3; k++) corner[k][0] = t[k][0] / w * 2 - 1, corner[k][1] = 1 - t[k][1] / h * 2, corner[k][2] = .5f, corner[k][3] = 1;
        static uint32_t words[2][MALI_WORDS + 1];
        memset(words, 0, sizeof(words));
        for (unsigned k = 0; k < 2; k++) for (unsigned n = 0; n < 31; n++) set_buffer(words[k], n, MALI_NULL_ADDRESS);
        set_buffer(words[0], 0, copied(corner, sizeof(corner)).gpu), set_buffer(words[1], 0, copied(&paint, sizeof(paint)).gpu);
        NEED(mali_draw(&chain, &pass, &(struct mali_draw){.pipeline = line, .tables = &tables, .vertex_words = words[0], .fragment_words = words[1], .mode = MESA_PRIM_TRIANGLES, .count = 3, .instances = 1,
                                                          .viewport = {0, 0, w, h, 0, 1}, .scissor = {0, 0, w, h}}));
    }
    for (unsigned y = 0; y < h; y++) for (unsigned x = 0; x < w; x++) {
        int sign = 0;
        for (unsigned k = 0; k < 3; k++) { const float *a = t[k], *b = t[(k + 1) % 3]; sign += (b[0] - a[0]) * (y + .5f - a[1]) - (b[1] - a[1]) * (x + .5f - a[0]) > 0 ? 1 : -1; }
        memcpy(i.raw[LEVEL] + LAYER * picture_bytes(&i, LEVEL) + (y * w + x) * size, !type && abs(sign) == 3 ? painted : cleared, size);
    }
    const char *const fault = pass_run();
    if (fault) printf("  %s %s: %s\n", question ? "no    " : "WRONG ", r.name, fault), bad |= !question;
    else {
        if (!dry) image_look(&i, &r, limit);
        tell(&r);
    }
    image_free(&i);
}
/* One step of the format up or down: what the hardware rounds is its own affair */
static float step_of(enum pipe_format f) {
    const struct util_format_description *const d = util_format_description(f);
    unsigned bits = 32;
    for (unsigned c = 0; c < d->nr_channels; c++) if (d->channel[c].type != UTIL_FORMAT_TYPE_VOID && d->channel[c].size) bits = MIN2(bits, d->channel[c].size);
    if (type_of(f)) return 0;
    if (util_format_is_srgb(f)) return .012f;
    if (util_format_is_float(f)) return bits < 16 ? 1 / 30.f : 1 / 1000.f;
    return bits == 1 ? 0 : 1.01f / ((1 << (bits - util_format_is_snorm(f))) - 1);
}
static void part_draw(void) {
    EACH_FORMAT(f, MALI_CAN_TARGET) if (!util_format_is_depth_or_stencil(f->pipe)) draw(metal, f->pipe, step_of(f->pipe)); /* native_states has depth and stencil */
}

/* The direction in which a texel of a cube's side is */
static struct at direction(unsigned side, float s, float t, float lod) {
    const float u = 2 * s - 1, v = 2 * t - 1;
    const float d[6][3] = {{1, -v, -u}, {-1, -v, u}, {u, 1, v}, {u, -1, -v}, {u, -v, 1}, {-u, -v, -1}};
    return (struct at){.f = {d[side][0], d[side][1], d[side][2]}, .lod = lod};
}
static void part_views(void) {
    enum { X = PIPE_SWIZZLE_X, Y = PIPE_SWIZZLE_Y, Z = PIPE_SWIZZLE_Z, W = PIPE_SWIZZLE_W, O = PIPE_SWIZZLE_0, I = PIPE_SWIZZLE_1 };
    struct image i = image_make((struct mali_texture){.format = PIPE_FORMAT_R8G8B8A8_UNORM, .dimension = D2, .tiled = true, .width = 40, .height = 40, .layers = 14, .levels = 5});
    struct mali_view v = whole(&i.t);
    char name[100];
    static const uint8_t swizzles[][4] = {{W, Z, Y, X}, {O, I, X, Y}, {X, X, X, I}, {I, O, O, W}, {Y, Z, W, O}};
    v.levels = 2, v.layers = 2;
    for (unsigned k = 0; k < ARRAY_SIZE(swizzles); k++) {
        memcpy(v.swizzle, swizzles[k], 4), snprintf(name, sizeof(name), "swizzle %u%u%u%u", swizzles[k][0], swizzles[k][1], swizzles[k][2], swizzles[k][3]);
        fetch_all(&i, &v, true, name);
    }
    v = whole(&i.t), v.levels = 2, v.layers = 2;
    static const enum pipe_format as[] = {PIPE_FORMAT_R8G8B8A8_SRGB, PIPE_FORMAT_B8G8R8A8_UNORM, PIPE_FORMAT_B8G8R8A8_SRGB, PIPE_FORMAT_R8G8B8A8_UINT, PIPE_FORMAT_R8G8B8A8_SINT, PIPE_FORMAT_R32_UINT, PIPE_FORMAT_R32_SINT,
                                          PIPE_FORMAT_R16G16_UNORM, PIPE_FORMAT_R16G16_UINT, PIPE_FORMAT_R10G10B10A2_UNORM, PIPE_FORMAT_R10G10B10A2_UINT};
    for (unsigned k = 0; k < ARRAY_SIZE(as); k++) v.format = as[k], snprintf(name, sizeof(name), "RGBA8 as %s", util_format_short_name(as[k])), fetch_all(&i, &v, true, name);
    v = whole(&i.t), v.first_level = 2, v.levels = 2, v.first_layer = 5, v.layers = 3, fetch_all(&i, &v, true, "levels 2 and 3 of layers 5 to 7");
    v.layers = 1, v.first_layer = 13, fetch_all(&i, &v, false, "the last layer as 2D");
    v = whole(&i.t), v.first_level = 1, v.levels = 3, v.first_layer = 4, v.layers = 4, v.format = PIPE_FORMAT_R32_UINT, store(&i, &v, 1, 2, true, "level 2, layer 6 written through a view as R32Uint", 0);
    /* six layers, from one that no side begins at, as a cube; twelve as two */
    for (unsigned cubes = 1; cubes < 3; cubes++) {
        struct report r = REPORT("layers 1 to %u as %s", 6 * cubes, cubes > 1 ? "two cubes, the first of them" : "a cube");
        v = whole(&i.t), v.dimension = CUBE, v.first_layer = 1, v.layers = 6 * cubes, v.first_level = 1, v.levels = 2;
        unsigned n = 0;
        for (unsigned l = 0; l < 2; l++) for (unsigned s = 0; s < 6; s++) for (unsigned y = 0; y < 20u >> l; y++) for (unsigned x = 0; x < 20u >> l; x++)
            place[n] = direction(s, (x + .5f) / (20 >> l), (y + .5f) / (20 >> l), (float)l), want[n++] = texel(&i, v.format, 1 + l, 1 + s, x, y);
        const value *const got = run((struct key){SAMPLE, CUBE, cubes > 1, 0}, describe(&i, &v, false), nearest, place, n, NULL, &r);
        for (unsigned k = 0; got && k < n; k++) compare(&r, &got[k], &want[k], false, 2e-5f, 4, "direction", k);
        if (got || dry) tell(&r);
    }
    { /* what a shader is told */
        struct report r = REPORT("the size of a view");
        v = whole(&i.t), v.first_level = 1, v.levels = 3, v.first_layer = 3, v.layers = 7;
        for (unsigned l = 0; l < 3; l++) place[l] = (struct at){.lod = (float)l}, want[l] = (value){.u = {20 >> l, 20 >> l, 7}};
        const value *const got = run((struct key){SIZE, D2, true, 1}, describe(&i, &v, false), 0, place, 3, NULL, &r);
        for (unsigned k = 0; got && k < 3; k++) compare(&r, &got[k], &want[k], true, 0, 3, "level", k);
        if (got || dry) tell(&r);
    }
    image_free(&i);
    i = image_make((struct mali_texture){.format = PIPE_FORMAT_R16_FLOAT, .dimension = D3, .tiled = true, .width = 30, .height = 17, .depth = 11, .levels = 4});
    v = whole(&i.t), v.first_level = 1, v.levels = 3, fetch_all(&i, &v, false, "levels 1 to 3 of a 3D texture"), image_free(&i);
    i = image_make((struct mali_texture){.format = PIPE_FORMAT_R16G16_SNORM, .dimension = D1, .width = 500, .layers = 5, .height = 1});
    v = whole(&i.t), v.first_layer = 2, v.layers = 3, fetch_all(&i, &v, true, "layers 2 to 4 of a 1D texture"), image_free(&i);
    i = image_make((struct mali_texture){.format = PIPE_FORMAT_ASTC_6x6, .dimension = D2, .tiled = true, .width = 50, .height = 50, .layers = 2, .levels = 3});
    v = whole(&i.t), v.format = PIPE_FORMAT_ASTC_6x6_SRGB, v.first_level = 1, v.levels = 2, fetch_all(&i, &v, true, "ASTC 6x6 as sRGB"), image_free(&i);
    { /* nil reads as 0 */
        struct report r = REPORT("no texture");
        for (unsigned k = 0; k < 64; k++) place[k] = (struct at){.i = {(int)k, 0, 0}}, want[k] = (value){.u = {0}};
        const value *const got = run((struct key){FETCH, D2, false, 0}, 0, 0, place, 64, NULL, &r);
        for (unsigned k = 0; got && k < 64; k++) compare(&r, &got[k], &want[k], true, 0, 3, "texel", k);
        if (got || dry) tell(&r);
    }
}

/* One line of texels is a 2D texture for the GPU, 4096 wide */
static void part_buffers(void) {
    EACH_FORMAT(f, MALI_CAN_BUFFER) {
        enum { TEXELS = 2 * MALI_BUFFER_WIDTH + 77 };
        struct image i = image_make((struct mali_texture){.format = f->pipe, .dimension = D2, .width = MALI_BUFFER_WIDTH, .height = 3, .row_bytes = MALI_BUFFER_WIDTH * f->block_bytes});
        struct mali_view v = whole(&i.t);
        v.texels = TEXELS;
        struct report r = REPORT("%s in a buffer", name_of(metal));
        static const unsigned special[] = {0, 1, 4095, 4096, 4097, 8191, 8192, TEXELS - 1};
        unsigned n = 0;
        for (; n < 512; n++) {
            const unsigned at = n < ARRAY_SIZE(special) ? special[n] : some(TEXELS), x = at % MALI_BUFFER_WIDTH, y = at / MALI_BUFFER_WIDTH;
            place[n] = (struct at){.i = {(int)x, (int)(plant == 4 && y ? y - 1 : y), 0}}, want[n] = texel(&i, f->pipe, 0, 0, x, y);
        }
        const value *const got = run((struct key){FETCH, D2, false, (uint8_t)type_of(f->pipe)}, describe(&i, &v, false), 0, place, n, NULL, &r);
        for (unsigned k = 0; got && k < n; k++) compare(&r, &got[k], &want[k], type_of(f->pipe), 2e-5f, 4, "texel", k);
        if (got || dry) tell(&r);
        store(&i, &v, 0, 0, false, name_of(metal), 2e-5f), image_free(&i);
    }
}

/* Memory ends right behind the table's last entry here, though the table says that it goes on */
static void part_last(void) {
    struct image i = image_make((struct mali_texture){.format = PIPE_FORMAT_R8G8B8A8_UNORM, .dimension = D2, .tiled = true, .width = 45, .height = 26, .levels = 3});
    const struct mali_view v = whole(&i.t);
    for (unsigned last = 0; last < 2; last++) {
        struct report r = REPORT("read by the last entry%s", last ? "" : " but one");
        const uint32_t handle = describe_at(PIECE - 2 + last, &i, &v, false);
        unsigned n = 0;
        for (unsigned y = 0; y < 26; y++) for (unsigned x = 0; x < 45; x++) place[n] = (struct at){.i = {(int)x, (int)y, 0}}, want[n++] = texel(&i, v.format, 0, 0, x, y);
        const value *const got = run((struct key){FETCH, D2, false, 0}, handle + (plant == 5 ? 1 : 0), 0, place, n, NULL, &r);
        for (unsigned k = 0; got && k < n; k++) compare(&r, &got[k], &want[k], false, 2e-5f, 4, "texel", k);
        if (got || dry) tell(&r);
    }
    struct report r = REPORT("written by the last entry");
    static value values[12 * 7];
    const uint32_t handle = describe_at(PIECE - 4, &i, &v, true); /* and the last level's is the last */
    unsigned n = 0;
    for (unsigned y = 0; y < 6; y++) for (unsigned x = 0; x < 11; x++) {
        uint8_t *const raw = i.raw[2] + 4 * (y * 11 + x);
        random_value(v.format, &values[n]), util_format_pack_rgba(v.format, raw, &values[n], 1), util_format_unpack_rgba(v.format, &values[n], raw, 1);
        place[n++] = (struct at){.i = {(int)x, (int)y, 0}, .lod = 2};
    }
    const value *const ran = run((struct key){STORE, D2, false, 0}, handle, 0, place, n, values, &r);
    if (ran) image_look(&i, &r, 2e-5f);
    if (ran || dry) tell(&r);
    image_free(&i);
}

/* ---- questions ---- */

static void ask_store(const char *what, enum pipe_format texture, enum pipe_format written, bool alpha) {
    struct image i = image_make((struct mali_texture){.format = texture, .dimension = D2, .tiled = true, .width = 45, .height = 26});
    struct mali_view v = whole(&i.t);
    struct report r = REPORT("%s", what);
    static value values[45 * 26];
    unsigned n = 0;
    v.format = written;
    for (unsigned y = 0; y < 26; y++) for (unsigned x = 0; x < 45; x++) {
        uint8_t *const raw = i.raw[0] + (y * 45 + x) * util_format_get_blocksize(texture);
        random_value(texture, &values[n]), util_format_pack_rgba(texture, raw, &values[n], 1), util_format_unpack_rgba(texture, &values[n], raw, 1);
        if (alpha) values[n].f[0] = values[n].f[3], values[n].f[3] = .5f; /* the program's alpha goes into red */
        place[n++] = (struct at){.i = {(int)x, (int)y, 0}};
    }
    const value *const ran = run((struct key){STORE, D2, false, 0}, describe(&i, &v, true), 0, place, n, values, &r);
    if (ran) image_look(&i, &r, step_of(texture));
    if (ran || dry) tell(&r);
    image_free(&i);
}
static void part_questions(void) {
    question = true;
    ask_store("a kernel writes A8 by an entry of A8", PIPE_FORMAT_A8_UNORM, PIPE_FORMAT_A8_UNORM, false);
    ask_store("a kernel writes A8 by an entry of R8", PIPE_FORMAT_A8_UNORM, PIPE_FORMAT_R8_UNORM, true);
    ask_store("a kernel writes RGBA8 sRGB, and the GPU converts", PIPE_FORMAT_R8G8B8A8_SRGB, PIPE_FORMAT_R8G8B8A8_SRGB, false);
    ask_store("a kernel writes BGRA8 sRGB, and the GPU converts", PIPE_FORMAT_B8G8R8A8_SRGB, PIPE_FORMAT_B8G8R8A8_SRGB, false);
    draw(93, PIPE_FORMAT_R9G9B9E5_FLOAT, 1 / 30.f);
    /* two pixels share their blue and red. For the chip they are Y, U and V, whose place Metal's green, blue and red take */
    static const struct { const char *name; enum pipe_format format; } halves[] = {{"GBGR422", PIPE_FORMAT_R8G8_R8B8_UNORM}, {"BGRG422", PIPE_FORMAT_G8R8_B8R8_UNORM}};
    for (unsigned k = 0; k < ARRAY_SIZE(halves); k++) {
        struct image i = image_make((struct mali_texture){.format = halves[k].format, .dimension = D2, .width = 44, .height = 26, .row_bytes = 128});
        struct mali_view v = whole(&i.t);
        static const uint8_t order[4] = {PIPE_SWIZZLE_Z, PIPE_SWIZZLE_X, PIPE_SWIZZLE_Y, PIPE_SWIZZLE_1};
        memcpy(v.swizzle, order, 4), fetch_all(&i, &v, false, halves[k].name), image_free(&i);
    }
    question = false;
}

int main(int argc, char **argv) {
    static const struct { const char *name; void (*run)(void); } parts[] = {{"read", part_read}, {"write", part_write}, {"draw", part_draw}, {"views", part_views}, {"buffers", part_buffers}, {"last", part_last},
                                                                           {"questions", part_questions}};
    if (argc < 2) return puts("native_textures FOLDER [PART]"), 2;
    folder = argv[1], plant = getenv("PLANT") ? (unsigned)atoi(getenv("PLANT")) : 0;
    glsl_type_singleton_init_or_ref();
    job_check_growing_tables = true;
    screen_open();
    /* a table of our own: it says that it has 2^20 entries, as the driver's, and only 2048 have memory */
    const struct memory table = gpu_memory(PIECE * MALI_ENTRY, MEMORY_READ), count = gpu_memory(PIECE * 4, MEMORY_READ);
    NEED(table.at.gpu && count.at.gpu);
    const struct mali_ptr samplers = tables.sampler;
    NEED(mali_tables_make(&tables, &descriptors, table.at, NAMED, samplers, SAMPLERS));
    tables.texels = count.at.gpu, entries = table.at, texels = count.at;
    mali_sampler_describe(&tables, &(struct mali_sampler){.normalized = 1, .mip = 1, .lod_max = 31, .anisotropy = 1}, 0);
    nearest = mali_sampler_describe(&tables, &(struct mali_sampler){.normalized = 1, .mip = 1, .lod_max = 31, .anisotropy = 1}, 1);
    linear = mali_sampler_describe(&tables, &(struct mali_sampler){.normalized = 1, .min_linear = 1, .mag_linear = 1, .mip = 1, .lod_max = 31, .anisotropy = 1}, 2);
    for (unsigned k = 0; k < ARRAY_SIZE(parts); k++) {
        if (argc > 2 && strcmp(argv[2], parts[k].name)) continue;
        printf("%s\n", parts[k].name), lines = 0, parts[k].run();
        if (dry) printf("  dry    %u tests: their jobs look right\n", lines);
    }
    printf("native_textures: %s%s\n", bad ? "WRONG" : "right", dry ? " (nothing ran)" : "");
    return bad;
}
