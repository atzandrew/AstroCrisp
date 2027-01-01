/* SPDX-License-Identifier: MIT */
/* old_to_native [-v] [-u UNIT] [-p PART/PARTS] FILE...: recordings of the first driver (format.h) on the new one's native layer. A test tool, no part of any driver: it puts what a program drew then, with its
 * own shaders, through ../native's compiler, draws and passes, and compares the memory with what it was afterwards. The old result is a clue, not the truth: every difference wants an explanation.
 *
 * Each unit is a process of its own. Textures were rows then; here they get the layout that the GPU likes and go back into rows before the comparison. What the recordings don't tell (argument buffers, the
 * layout of old depth-stencil and of 4 samples in memory) is refused with its reason and counted.
 * With NO_GPU=1 and the stand-in for the kernel nothing is drawn: then it says whether everything compiles and the jobs are in order. */
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "format.h"
#include "kernel.h"
#include "mali_builtin.h"
#include "mali_recorder.h"

#include "compiler/glsl_types.h"
#include "genxml/gen_macros.h"
#include "util/format/u_format.h"

enum { SAME, DIFFERS, FAILS, DAMAGED, NOT_TOLD }; /* of a unit, as its process ends */
static bool verbose, dry;
static unsigned number;
#define SAY(...) (printf("unit %u: ", number), printf(__VA_ARGS__), putchar('\n'), fflush(stdout))
#define STOP(how, ...) do { SAY(__VA_ARGS__); exit(how); } while (0)
_Noreturn static void refused(int line) { STOP(FAILS, "no memory, or refused (line %d)", line); }
#define NEED(x) ((x) ? (void)0 : refused(__LINE__))

/* ---- the file ---- */

struct entry { struct rec_id id; struct rec_in in; };
struct table { struct entry *e; size_t count, room; };
static struct table blobs, pipes;
static void add(struct table *t, struct rec_id id, struct rec_in in) {
    if (t->count == t->room && !(t->e = realloc(t->e, (t->room = t->room ? t->room * 2 : 1024) * sizeof(*t->e)))) abort();
    t->e[t->count++] = (struct entry){id, in};
}
static struct rec_in find(const struct table *t, struct rec_id id) {
    for (size_t i = 0; i < t->count; i++) if (rec_same(t->e[i].id, id)) return t->e[i].in;
    STOP(DAMAGED, "a part of the recording is missing");
}
static void *blob(struct rec_id id, uint64_t *size) {
    if (rec_none(id)) return *size = 0, NULL;
    struct rec_in in = find(&blobs, id);
    *size = get_u64(&in);
    void *p = calloc(1, *size + 1);
    if (!p) STOP(DAMAGED, "a blob of %llu bytes", (unsigned long long)*size);
    get_sparse(&in, p, *size);
    if (in.failed) STOP(DAMAGED, "a blob is damaged");
    return p;
}
static void *structure(struct rec_in *in, size_t size) {
    if (!get_u32(in)) return NULL;
    void *p = calloc(1, size);
    return get_sparse(in, p, size), p;
}

/* ---- the GPU ---- */

enum { TEXTURES = 4096, SAMPLERS = 1024, MOST_MEMORY = 512 };
static struct mali_gpu gpu;
static unsigned plain_flags, code_flags = MEMORY_CODE, local_flags = MEMORY_GPU_ONLY, read_flags = MEMORY_READ;
static struct mali_pool pool = {gpu_block, &plain_flags}, code = {gpu_block, &code_flags}, local = {gpu_block, &local_flags}, descriptors = {gpu_block, &read_flags};
static struct mali_frame_shaders frame = {PTHREAD_MUTEX_INITIALIZER, &code, &descriptors};
static struct mali_tables tables;
static struct mali_program edge[MALI_EDGES];
static const struct mali_program *const edges[MALI_EDGES] = {&edge[0], &edge[1], &edge[2], &edge[3], &edge[4]};
static struct { struct memory m; uint64_t size; } memory[MOST_MEMORY];
static uint32_t memories, next_texture = MALI_EMPTY_TEXTURES, next_sampler;

static uint8_t *old(uint32_t place, uint64_t offset, uint64_t bytes) { /* where the recording has it */
    if (!place || place > memories || offset > memory[place - 1].size || bytes > memory[place - 1].size - offset) STOP(NOT_TOLD, "the recording doesn't have all of a resource");
    return (uint8_t *)memory[place - 1].m.at.cpu + offset;
}
static struct mali_ptr copied(const void *data, unsigned size) {
    const struct mali_ptr at = mali_take(&pool, MAX2(size, 16), 64);
    NEED(at.gpu);
    return memcpy(at.cpu, data, size), at;
}

/* ---- textures: rows then, tiles now ---- */

struct picture {
    uint32_t place, offset, width, height, kind, layers, levels, metal, at[MFCS_MAX_LEVELS], pitch[MFCS_MAX_LEVELS];
    struct mali_texture texture;
    struct memory pixels;
    const struct mali_format_info *format;
    bool written;
};
static struct picture pictures[256];
static unsigned picture_count;

static void move(struct picture *p, bool back) { /* all levels and layers */
    for (uint32_t l = 0; l < p->levels; l++) {
        const bool deep = p->kind == MFCS_TEX_3D;
        const uint32_t w = u_minify(p->width, l), h = u_minify(p->height, l), images = deep ? u_minify(p->layers, l) : p->layers, rows = DIV_ROUND_UP(h, p->format->block_height);
        const uint32_t used = DIV_ROUND_UP(w, p->format->block_width) * p->format->block_bytes;
        for (uint32_t i = 0; i < images; i++) {
            uint8_t *const at = old(p->place, p->at[l] + (uint64_t)i * p->pitch[l] * rows, (uint64_t)p->pitch[l] * (rows - 1) + used);
            const struct mali_cpu_copy c = {.level = l, .layer = i, .width = ALIGN_POT(w, p->format->block_width), .height = ALIGN_POT(h, p->format->block_height), .row_bytes = p->pitch[l], .rows = at, .pixels = p->pixels.at.cpu};
            (back ? mali_texture_read : mali_texture_write)(&p->texture, &c);
        }
    }
}
static struct picture *picture(const struct mfcs_texture *t) {
    const uint32_t layers = MAX2(t->layers, 1), levels = MAX2(t->levels, 1);
    if (levels > MFCS_MAX_LEVELS) STOP(DAMAGED, "a texture with %u levels", levels);
    const struct mali_format_info *const f = mali_format_of(t->pixel_format);
    if (!f) STOP(FAILS, "pixel format %u isn't offered", t->pixel_format);
    if (f->stencil || (util_format_has_stencil(util_format_description(f->pipe)))) STOP(NOT_TOLD, "depth with a stencil in memory (format %u)", t->pixel_format);
    if (t->kind == MFCS_TEX_2D_MS) STOP(NOT_TOLD, "a texture with 4 samples");
    for (unsigned i = 0; i < picture_count; i++) {
        struct picture *const p = &pictures[i];
        if (p->place == t->handle && p->offset == t->offset && p->width == t->width && p->height == t->height && p->kind == t->kind && p->layers == layers && p->levels >= levels && util_format_get_blocksize(p->format->pipe) == util_format_get_blocksize(f->pipe)) return p;
    }
    if (picture_count == ARRAY_SIZE(pictures)) STOP(NOT_TOLD, "more than %zu textures", ARRAY_SIZE(pictures));
    struct picture *const p = &pictures[picture_count++];
    *p = (struct picture){.place = t->handle, .offset = t->offset, .width = t->width, .height = t->height, .kind = t->kind, .layers = layers, .levels = levels, .metal = t->pixel_format, .format = f};
    for (uint32_t l = 0; l < levels; l++) p->at[l] = l ? t->level_offset[l] : t->offset, p->pitch[l] = l ? t->level_pitch[l] : t->pitch;
    static const uint8_t dimension[] = {[MFCS_TEX_2D] = MALI_TEXTURE_DIMENSION_2D, [MFCS_TEX_1D] = MALI_TEXTURE_DIMENSION_1D, [MFCS_TEX_1D_ARRAY] = MALI_TEXTURE_DIMENSION_1D, [MFCS_TEX_2D_ARRAY] = MALI_TEXTURE_DIMENSION_2D,
                                        [MFCS_TEX_3D] = MALI_TEXTURE_DIMENSION_3D, [MFCS_TEX_CUBE] = MALI_TEXTURE_DIMENSION_CUBE, [MFCS_TEX_CUBE_ARRAY] = MALI_TEXTURE_DIMENSION_CUBE};
    const bool deep = t->kind == MFCS_TEX_3D, flat = t->kind == MFCS_TEX_1D || t->kind == MFCS_TEX_1D_ARRAY;
    p->texture = (struct mali_texture){.format = f->pipe, .dimension = dimension[t->kind], .tiled = !flat, .width = t->width, .height = t->height, .depth = deep ? layers : 1, .layers = deep ? 1 : layers, .levels = levels, .samples = 1};
    struct mali_place level[16];
    const uint64_t size = mali_texture_layout(&p->texture, level);
    if (!size) STOP(FAILS, "no layout for %u x %u, kind %u, format %u", t->width, t->height, t->kind, t->pixel_format);
    NEED((p->pixels = gpu_memory(size, 0)).at.gpu);
    return move(p, false), p;
}
static uint32_t texture_handle(const struct mfcs_texture *t, bool written) {
    struct picture *const p = picture(t);
    const struct mali_texture *const seen = &p->texture;
    const struct mali_format_info *const f = mali_format_of(t->pixel_format);
    const uint32_t at = next_texture;
    p->written |= written, next_texture += 1 + (written ? seen->levels : 0);
    NEED(next_texture <= TEXTURES);
    struct mali_view v = {.format = f->pipe, .dimension = seen->dimension, .levels = written ? seen->levels : MAX2(t->levels, 1), .layers = seen->layers};
    for (unsigned c = 0; c < 4; c++) { /* Metal: 0 zero, 1 one, 2 red ... */
        const unsigned s = t->swizzle ? t->swizzle >> 8 * c & 255 : 2 + c;
        v.swizzle[c] = s == 0 ? PIPE_SWIZZLE_0 : s == 1 ? PIPE_SWIZZLE_1 : f->swizzle[(s - 2) & 3];
    }
    const struct mali_ptr parts = mali_take(&descriptors, mali_view_size(seen, &v, written), 64);
    NEED(parts.gpu && mali_view_describe(seen, &v, written, p->pixels.at.gpu, parts, (uint8_t *)tables.texture.cpu + at * MALI_ENTRY));
    return MALI_HANDLE(MALI_TABLE_TEXTURE, at);
}

/* ---- what is bound ---- */

static void sampler(uint32_t *word, const struct mali_sampler *s) { NEED(next_sampler < SAMPLERS), *word = mali_sampler_describe(&tables, s, next_sampler++); }
static void bind(uint32_t *w, const struct mali_function *f, const struct mfcs_buffer *b, const struct mfcs_texture *t, const struct mfcs_sampler *s, uint32_t *size) {
    if (f->uses.argument_buffers) STOP(NOT_TOLD, "a function with argument buffers");
    for (unsigned i = 0; i < MFCS_MAX_BUFFERS; i++) {
        uint64_t address = MALI_NULL_ADDRESS, bytes = 0;
        if (b[i].bytes) address = copied(b[i].bytes, b[i].bytes_len).gpu, bytes = b[i].bytes_len;
        else if (b[i].handle) old(b[i].handle, b[i].offset, 0), address = memory[b[i].handle - 1].m.at.gpu + b[i].offset, bytes = memory[b[i].handle - 1].size - b[i].offset;
        memcpy(&w[MALI_WORD_BUFFER + 2 * i], &address, 8);
        if (size) size[i] = (uint32_t)MIN2(bytes, UINT32_MAX);
    }
    for (unsigned i = 0; i < MFCS_MAX_TEXTURES; i++)
        if (t[i].handle && ((f->uses.texture_read[0] | f->uses.texture_written[0]) >> i & 1)) w[MALI_WORD_TEXTURE + i] = texture_handle(&t[i], f->uses.texture_written[0] >> i & 1);
    for (unsigned i = 0; i < MFCS_MAX_SAMPLERS; i++) if (s[i].valid && (f->uses.samplers >> i & 1)) {
        const struct mfcs_sampler *const q = &s[i];
        sampler(&w[MALI_WORD_SAMPLER + i], &(struct mali_sampler){.min_linear = q->min_linear, .mag_linear = q->mag_linear, .mip = q->mip, .address = {q->addr_s, q->addr_t, q->addr_r}, .border = q->border, .compare = q->compare,
                .normalized = q->normalized, .anisotropy = MAX2(q->max_aniso, 1), .lod_min = q->lod_clamp ? q->lod_min : 0, .lod_max = q->lod_clamp ? q->lod_max : 1000});
    }
    for (unsigned i = 0; i < f->air.inline_sampler_count; i++) { const struct mali_sampler own = mali_sampler_inline(f->air.inline_sampler_bits[i]); sampler(&w[MALI_WORD_SAMPLER + MF_AIR_INLINE_SAMPLER_BASE + i], &own); }
}
static void bytes_of(struct rec_in *in, struct mfcs_buffer *b) { for (unsigned i = 0; i < MFCS_MAX_BUFFERS; i++) if (b[i].bytes) b[i].bytes = get(in, b[i].bytes_len); }

/* ---- pipelines ---- */

static struct mali_source source(struct rec_in *in) { struct mali_source s = {.name = get_text(in)}; uint64_t n; s.air = blob(get_id(in), &n), s.size = n; return s; }
static void linked(struct rec_in *in, struct mali_source *to) {
    struct mali_source *const l = calloc((to->linked_count = get_u32(in)) + 1u, sizeof(*l));
    for (unsigned i = 0; i < to->linked_count && !in->failed; i++) l[i] = source(in);
    to->linked = l;
}
static const struct mf_air_constants *constants(const struct mfcs_constants *c) {
    if (!c) return NULL;
    struct mf_air_constants *const to = calloc(1, sizeof(*to));
    for (unsigned i = 0; i < 128; i++) if (c->set[i / 64] >> i % 64 & 1) mf_air_constant_set(to, i, c->bytes[i], 16);
    return to;
}
struct drawing { struct rec_id id; struct mfrp_pipeline_desc d; struct mali_function v, f; struct mali_fixed fixed; struct mali_pipeline p; uint32_t strides[31]; struct drawing *next; };
static const uint8_t factors[] = {PIPE_BLENDFACTOR_ZERO, PIPE_BLENDFACTOR_ONE, PIPE_BLENDFACTOR_SRC_COLOR, PIPE_BLENDFACTOR_INV_SRC_COLOR, PIPE_BLENDFACTOR_SRC_ALPHA, PIPE_BLENDFACTOR_INV_SRC_ALPHA, PIPE_BLENDFACTOR_DST_COLOR,
    PIPE_BLENDFACTOR_INV_DST_COLOR, PIPE_BLENDFACTOR_DST_ALPHA, PIPE_BLENDFACTOR_INV_DST_ALPHA, PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE, PIPE_BLENDFACTOR_CONST_COLOR, PIPE_BLENDFACTOR_INV_CONST_COLOR, PIPE_BLENDFACTOR_CONST_ALPHA,
    PIPE_BLENDFACTOR_INV_CONST_ALPHA, PIPE_BLENDFACTOR_SRC1_COLOR, PIPE_BLENDFACTOR_INV_SRC1_COLOR, PIPE_BLENDFACTOR_SRC1_ALPHA, PIPE_BLENDFACTOR_INV_SRC1_ALPHA}; /* MTLBlendFactor */
static const uint8_t operations[] = {PIPE_BLEND_ADD, PIPE_BLEND_SUBTRACT, PIPE_BLEND_REVERSE_SUBTRACT, PIPE_BLEND_MIN, PIPE_BLEND_MAX};
static unsigned for_alpha(uint8_t metal) { const unsigned f = util_blendfactor_to_alpha(factors[metal]); return f == PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE ? PIPE_BLENDFACTOR_ONE : f; }

static struct drawing *drawing(struct rec_id id, const uint32_t strides[31]) { /* 'strides': those that came with the buffers */
    static struct drawing *all;
    for (struct drawing *d = all; d; d = d->next) if (rec_same(d->id, id) && !memcmp(d->strides, strides, sizeof(d->strides))) return d;
    struct rec_in in = find(&pipes, id);
    char err[1024] = "";
    if (get_u32(&in) != 1) STOP(DAMAGED, "a kernel in place of a pipeline that draws");
    struct drawing *const w = calloc(1, sizeof(*w));
    struct mfrp_pipeline_desc *const d = structure(&in, sizeof(*d));
    if (!d) STOP(DAMAGED, "a pipeline without its description");
    struct mali_source v = source(&in), f = source(&in);
    linked(&in, &v), linked(&in, &f);
    v.constants = constants(structure(&in, sizeof(struct mfcs_constants))), f.constants = constants(structure(&in, sizeof(struct mfcs_constants)));
    if (in.failed) STOP(DAMAGED, "a pipeline is damaged");
    w->id = id, w->d = *d, w->next = all, all = w, memcpy(w->strides, strides, sizeof(w->strides));
    w->fixed = (struct mali_fixed){.samples = MAX2(d->sample_count, 1), .alpha_to_coverage = d->alpha_to_coverage, .alpha_to_one = d->alpha_to_one};
    for (unsigned i = 0; i < MFRP_MAX_RTS; i++) {
        const struct mfrp_color_desc *const c = &d->color[i];
        if (!c->pixel_format) continue;
        const struct mali_format_info *const info = mali_format_of(c->pixel_format);
        if (!info || !(info->can & MALI_CAN_TARGET)) STOP(FAILS, "pixel format %u is no target", c->pixel_format);
        struct pan_blend_equation *const e = &w->fixed.blend[i];
        w->fixed.format[i] = info->pipe;
        e->color_mask = (c->write_mask >> 3 & 1) | (c->write_mask >> 1 & 2) | (c->write_mask << 1 & 4) | (c->write_mask << 3 & 8);
        if (c->blend) e->blend_enable = true, e->rgb_func = operations[c->op_rgb], e->rgb_src_factor = factors[c->src_rgb], e->rgb_dst_factor = factors[c->dst_rgb], e->alpha_func = operations[c->op_a], e->alpha_src_factor = for_alpha(c->src_a), e->alpha_dst_factor = for_alpha(c->dst_a);
    }
    struct mali_pipeline_info info = {.vertex = &w->v, .fragment = &w->f, .fixed = &w->fixed};
    uint32_t buffers = 0;
    for (unsigned i = 0; d->has_vertex_desc && i < MFRP_MAX_ATTRS; i++) {
        const struct mfrp_vertex_attr *const a = &d->attr[i];
        if (!a->format) continue;
        const struct mfrp_vertex_layout *const l = &d->layout[a->buffer];
        info.attribute[i] = (struct mali_attribute){mali_vertex_format(a->format), a->offset, a->buffer}, buffers |= 1u << a->buffer;
        if (!info.attribute[i].format) STOP(FAILS, "vertex format %u isn't offered", a->format);
        info.layout[a->buffer] = (struct mali_layout){l->stride == MFRP_STRIDE_DYNAMIC ? strides[a->buffer] : l->stride, l->step_rate, l->step_function == 0 ? MALI_STEP_CONSTANT : l->step_function == 1 ? MALI_STEP_VERTEX : MALI_STEP_INSTANCE};
    }
    if (!mali_compile_pair(&v, f.air && d->rasterization_enabled ? &f : NULL, &w->fixed, buffers, &w->v, &w->f, err, sizeof(err))) STOP(FAILS, "%s and %s: %s", v.name, f.name, err);
    if (w->v.air.writes_layer) STOP(NOT_TOLD, "a pass over several layers");
    NEED(mali_pipeline_make(&w->p, &info, &code, &descriptors));
    if (verbose) SAY("%s and %s", v.name, f.air ? f.name : "nothing");
    return w;
}

/* ---- a unit ---- */

static const char *what_failed(const struct mali_recorder *r) { return r->full ? "too much for one chain" : "no memory"; }

static void dispatch(struct rec_in *in) {
    struct rec_in p = find(&pipes, get_id(in));
    char err[1024] = "";
    static struct mali_function f[2];
    struct mali_program program[2];
    unsigned functions;
    uint16_t most, few;
    if (get_u32(&p)) STOP(DAMAGED, "a pipeline that draws in place of a kernel");
    struct mali_source s = source(&p);
    s.constants = structure(&p, sizeof(struct mf_air_constants)), linked(&p, &s);
    const struct mf_air_stage_input *const input = structure(&p, sizeof(struct mf_air_stage_input));
    uint32_t groups[3], threads[3], grid[3];
    for (int i = 0; i < 3; i++) groups[i] = get_u32(in);
    for (int i = 0; i < 3; i++) threads[i] = get_u32(in);
    const bool bounded = get_u32(in);
    for (int i = 0; bounded && i < 3; i++) grid[i] = get_u32(in);
    struct mfcs_bindings *const b = calloc(1, sizeof(*b));
    get_sparse(in, b, sizeof(*b)), bytes_of(in, b->buffers);
    if (in->failed || p.failed) STOP(DAMAGED, "the unit is damaged");
    if (verbose) SAY("%s, %u x %u x %u groups of %u x %u x %u", s.name, groups[0], groups[1], groups[2], threads[0], threads[1], threads[2]);
    const bool made = mali_compile_kernel(&s, input, threads[0] * threads[1] * threads[2] > MALI_MOST_THREADS ? MALI_MOST_COMBINED : 0, NULL, f, &functions, &most, &few, err, sizeof(err));
    if (!made && strstr(err, "imageblock")) STOP(NOT_TOLD, "%s: %s: refused on purpose, and no program is told that it may", s.name, err);
    if (!made) STOP(FAILS, "%s: %s", s.name, err);
    if (f[0].air.tile_rt_mask || f[0].air.imageblock_pixel_bytes) STOP(NOT_TOLD, "a function for tiles");
    for (unsigned i = 0; i < functions; i++) NEED(mali_program_make(&program[i], &f[i], &code, &descriptors));
    static uint32_t words[MALI_WORDS + 1];
    bind(words, &f[0], b->buffers, b->textures, b->samplers, NULL);
    struct mali_recorder r = {.chain = {.gpu = &gpu, .pool = &pool, .descriptors = &descriptors, .local = &local}, .number = 1, .number_end = MALI_NUMBERS};
    struct mali_compute c = {.program = &program[0], .combined = functions > 1 ? &program[1] : NULL, .plain_threads = few, .tables = &tables, .words = words, .grid = bounded ? grid : NULL, .own_bytes = f[0].threadgroup_bytes};
    memcpy(c.groups, groups, 12), memcpy(c.group, threads, 12);
    for (unsigned i = 0; i < 31; i++) if (f[0].air.tg_buffer_mask >> i & 1) c.threadgroup[i] = MAX2(b->threadgroup_length[i], f[0].air.tg_buffer_size[i]);
    if (!mali_recorder_stack(&r, MAX2(f[0].info.tls_size, functions > 1 ? f[1].info.tls_size : 0)) || !mali_record_compute(&r, &c)) STOP(FAILS, "%s: %s", s.name, what_failed(&r));
    const char *const fault = r.chain.first ? gpu_run(&(struct mali_work){.first = r.chain.first}, 20000) : NULL;
    if (fault) STOP(FAILS, "%s: %s", s.name, fault);
}

static struct mali_target attachment(const struct mfrp_attachment *a, unsigned samples, bool depth) {
    struct mali_target t = {0};
    if (!a->pixel_format) return t;
    const struct mali_format_info *const f = mali_format_of(a->pixel_format);
    if (!f) STOP(FAILS, "pixel format %u isn't offered", a->pixel_format);
    const bool apart = samples > 1 || f->stencil || util_format_has_stencil(util_format_description(f->pipe)); /* in memory it was laid out in a way that the recording doesn't tell */
    t.load = a->load == 1 && a->handle, t.clear = a->load == 2, t.store = a->store != 0 && a->handle && !apart;
    for (int i = 0; i < 4; i++) t.color[i] = (float)a->clear[i];
    if (!apart && a->handle) {
        struct picture *const p = picture(&(struct mfcs_texture){.handle = a->handle, .offset = a->offset, .width = a->width, .height = a->height, .pitch = a->pitch, .pixel_format = a->pixel_format});
        p->written |= t.store, t.texture = p->texture, t.texture.format = f->pipe, t.pixels = p->pixels.at.gpu;
        return t;
    }
    if (t.load) STOP(NOT_TOLD, "a pass that loads %s", samples > 1 ? "4 samples" : "depth with a stencil");
    struct mali_place level[16];
    t.texture = (struct mali_texture){.format = depth ? f->pipe : f->pipe, .dimension = MALI_TEXTURE_DIMENSION_2D, .tiled = true, .width = a->width, .height = a->height, .depth = 1, .layers = 1, .levels = 1, .samples = samples};
    const struct memory m = gpu_memory(MAX2(mali_texture_layout(&t.texture, level), 1), 0);
    NEED(m.at.gpu), t.pixels = m.at.gpu;
    if (a->resolve_handle && a->resolve) {
        struct picture *const p = picture(&(struct mfcs_texture){.handle = a->resolve_handle, .offset = a->resolve_offset, .width = a->width, .height = a->height, .pitch = a->resolve_pitch, .pixel_format = a->pixel_format});
        p->written = true, t.resolve_texture = p->texture, t.resolve_texture.format = f->pipe, t.resolved = p->pixels.at.gpu;
    }
    return t;
}
static struct mali_stencil face(const struct mfrp_stencil_face *f) { return (struct mali_stencil){f->compare, f->fail, f->depth_fail, f->pass, f->read_mask, f->write_mask}; }

static void draw(struct mali_recorder *r, struct mali_pass *pass, struct rec_in *in, uint64_t counter) {
    const struct rec_id id = get_id(in);
    struct mfrp_draw dr = {0};
    struct mfrp_draw_state *const s = calloc(1, sizeof(*s));
    get_sparse(in, &dr, sizeof(dr)), get_sparse(in, s, sizeof(*s));
    if (in->failed) return;
    bytes_of(in, s->vs.buffers), bytes_of(in, s->fs.buffers);
    uint32_t strides[31], sizes[31];
    for (unsigned i = 0; i < 31; i++) strides[i] = s->vs.buffers[i].attr_stride;
    struct drawing *const w = drawing(id, strides);
    uint32_t *const words = calloc(2 * (MALI_WORDS + 1), 4), *const fragment_words = words + MALI_WORDS + 1;
    bind(words, &w->v, s->vs.buffers, s->vs.textures, s->vs.samplers, sizes);
    if (w->p.shades) bind(fragment_words, &w->f, s->fs.buffers, s->fs.textures, s->fs.samplers, NULL);
    static const uint8_t modes[] = {MESA_PRIM_POINTS, MESA_PRIM_LINES, MESA_PRIM_LINE_STRIP, MESA_PRIM_TRIANGLES, MESA_PRIM_TRIANGLE_STRIP};
    const bool depth = w->d.depth_format, stencil = w->d.stencil_format && s->stencil_enabled;
    struct mali_depth *const z = calloc(1, sizeof(*z));
    *z = (struct mali_depth){.compare = depth ? s->depth_compare : 7, .write = depth && s->depth_write, .stencil = stencil, .front = face(&s->stencil_front), .back = face(&s->stencil_back)};
    if (s->depth_bounds) STOP(NOT_TOLD, "bounds for the depth");
    struct mali_draw d = {.pipeline = &w->p, .tables = &tables, .vertex_words = words, .fragment_words = fragment_words, .vertex_size = sizes, .mode = modes[dr.primitive % 5], .count = dr.vertex_count, .first = dr.vertex_start, .instances = dr.instance_count,
                          .first_instance = dr.base_instance, .scissor = {0, 0, pass->width, pass->height}, .cull_front = s->cull_mode == 1, .cull_back = s->cull_mode == 2, .front_counterclockwise = s->winding == 1, .clamp_depth = s->depth_clamp,
                          .discard = !w->d.rasterization_enabled, .depth = z, .reference = {(uint8_t)s->stencil_ref_front, (uint8_t)s->stencil_ref_back}, .bias = s->depth_bias, .bias_slope = s->depth_slope, .bias_clamp = s->depth_bias_clamp,
                          .lines = s->fill_lines && dr.primitive >= 3, .edges = edges, .counts = counter ? MALI_COUNT_SAMPLES : MALI_COUNT_NOTHING, .counter = counter};
    for (int i = 0; i < 6; i++) d.viewport[i] = (float)s->viewport[i];
    if (s->has_blend_color) memcpy(d.blend_constant, s->blend_color, 16);
    if (s->has_scissor) {
        memcpy(d.scissor, s->scissor, 16);
        d.scissor[2] = MIN2(d.scissor[2], pass->width - MIN2(d.scissor[0], pass->width)), d.scissor[3] = MIN2(d.scissor[3], pass->height - MIN2(d.scissor[1], pass->height));
    }
    if (dr.indexed) {
        old(dr.index.handle, dr.index.offset, 0);
        d.index = dr.index_type ? MALI_INDEX_32 : MALI_INDEX_16, d.indices = memory[dr.index.handle - 1].m.at.gpu + dr.index.offset + (uint64_t)dr.vertex_start * (dr.index_type ? 4 : 2), d.first = (uint32_t)dr.base_vertex;
    }
    if (!mali_recorder_stack(r, MAX2(w->v.info.tls_size, w->f.info.tls_size)) || !mali_record_draw(r, pass, &d)) STOP(FAILS, "a draw: %s", what_failed(r));
}
static void render(struct rec_in *in, uint64_t *now, uint32_t entries) {
    struct mfrp_pass_desc *const d = calloc(1, sizeof(*d));
    get_sparse(in, d, sizeof(*d));
    if (d->layers > 1) STOP(NOT_TOLD, "a pass over several layers");
    /* What the encoder says about storing at its end comes after the draws, and only the end of the pass needs it */
    struct mali_pass pass = {.width = d->width, .height = d->height, .samples = MAX2(d->samples, 1), .heap = gpu_heap(64 << 20)};
    for (unsigned i = 0; i < MFRP_MAX_RTS; i++) if (d->color[i].pixel_format) pass.target[i] = attachment(&d->color[i], pass.samples, false), pass.targets = i + 1;
    pass.depth = attachment(&d->depth, pass.samples, true);
    if (d->stencil.pixel_format && d->stencil.pixel_format != 253) { /* one texture for both in Metal, here the stencil is a texture of its own */
        struct mfrp_attachment s = d->stencil;
        s.pixel_format = 253, pass.stencil = attachment(&s, pass.samples, true);
    } else pass.stencil = attachment(&d->stencil, pass.samples, true);
    pass.stencil.stencil = (uint8_t)d->stencil.clear[1];
    struct mali_recorder r = {.chain = {.gpu = &gpu, .pool = &pool, .descriptors = &descriptors, .local = &local, .frame = &frame}, .number = 1, .number_end = MALI_NUMBERS};
    NEED(pass.heap.gpu && mali_pass_begin(&r.chain, &pass));
    const struct mali_ptr counters = entries ? mali_take(&pool, entries * gpu.core_range * 8, 64) : (struct mali_ptr){0};
    unsigned draws = 0, count = 0; /* count: entry + 1 */
    for (uint32_t what; !in->failed && (what = get_u32(in), 1);) {
        const uint32_t x = get_u32(in), y = get_u32(in);
        get_u32(in);
        if (what == STEP_END) break;
        if (what == STEP_COUNT) count = x < entries ? x + 1 : 0;
        else if (what == STEP_BARRIER) mali_recorder_barrier(&r);
        else if (what == STEP_COLOR_STORE && x < 8) pass.target[x].store = y && d->color[x].handle && pass.samples == 1;
        else if (what == STEP_DRAW) draw(&r, &pass, in, count ? counters.gpu + (count - 1) * 8ull * gpu.core_range : 0), draws++;
        else if (what != STEP_ZS_STORE && what != STEP_DEPTH_RESOLVE) in->failed = 1;
    }
    if (in->failed) STOP(DAMAGED, "the unit is damaged");
    struct mali_work work;
    NEED(mali_pass_end(&r.chain, &pass, &work));
    if (verbose) SAY("%u draws on %u x %u", draws, pass.width, pass.height);
    const char *const fault = gpu_run(&work, 20000);
    if (fault) STOP(FAILS, "the pass: %s", fault);
    for (uint32_t i = 0; i < entries; i++) for (uint32_t c = 0; c < gpu.core_range; c++) now[i] += ((uint64_t *)counters.cpu)[i * gpu.core_range + c];
}

static int run(struct rec_in in) {
    struct range { uint32_t memory; uint64_t from, to; struct rec_id before, after; } *range = NULL;
    unsigned ranges = 0;
    number = get_u32(&in);
    const uint32_t pass = get_u32(&in);
    get_id(&in);
    if (!get_u32(&in)) STOP(NOT_TOLD, "it failed then, too");
    glsl_type_singleton_init_or_ref();
    if (!gpu_open(&gpu)) STOP(FAILS, "no GPU");
    NEED(mali_tables_make(&tables, &descriptors, gpu_memory(32 * TEXTURES, MEMORY_READ).at, TEXTURES, gpu_memory(32 * SAMPLERS, MEMORY_READ).at, SAMPLERS));
    for (uint32_t i = 0; i < MALI_EDGES; i++) {
        struct mali_function *const f = calloc(1, sizeof(*f));
        char err[300];
        if (!mali_builtin_compile(mali_helper_edges(&i), f, err, sizeof(err))) STOP(FAILS, "%s", err);
        NEED(mali_program_make(&edge[i], f, &code, &descriptors));
    }
    memories = get_u32(&in);
    if (memories > MOST_MEMORY) STOP(DAMAGED, "%u pieces of memory", memories);
    for (uint32_t i = 0; i < memories; i++) {
        const uint64_t then = get_u64(&in);
        uint64_t size = then && then <= 64 << 20 ? then : 4096; /* of a larger one there is only what the job can reach */
        for (uint32_t n = get_u32(&in); n && !in.failed; n--) {
            if (!(ranges & 63) && !(range = realloc(range, (ranges + 64) * sizeof(*range)))) return DAMAGED;
            struct range *const r = &range[ranges++];
            r->memory = i, r->from = get_u64(&in), r->to = get_u64(&in), r->before = get_id(&in), r->after = get_id(&in), size = MAX2(size, r->to);
        }
        NEED((memory[i].m = gpu_memory(size, 0)).at.gpu), memory[i].size = size;
    }
    for (unsigned i = 0; i < ranges; i++) {
        uint64_t size;
        void *const p = blob(range[i].before, &size);
        memcpy((uint8_t *)memory[range[i].memory].m.at.cpu + range[i].from, p, size), free(p);
    }
    const uint32_t entries = get_u32(&in);
    const uint64_t *const counts = get(&in, entries * 8ull);
    uint64_t *const now = calloc(entries + 1u, 8);
    if (pass) render(&in, now, entries); else dispatch(&in);
    for (unsigned i = 0; i < picture_count; i++) if (pictures[i].written) move(&pictures[i], true); /* without a GPU this is a check of 'move': nothing may change */
    unsigned wrong = 0;
    for (uint32_t i = 0; !dry && i < entries; i++) if (now[i] != counts[i]) SAY("count %u is %llu, was %llu", i, (unsigned long long)now[i], (unsigned long long)counts[i]), wrong++;
    for (unsigned i = 0; i < ranges; i++) {
        const struct range *const r = &range[i];
        uint64_t size, bad = 0, near = 0, first = 0;
        const uint8_t *const got = (uint8_t *)memory[r->memory].m.at.cpu + r->from, *const want = blob(dry ? r->before : r->after, &size);
        for (uint64_t k = 0; k < size; k++) {
            const int off = abs(want[k] - got[k]);
            if (off == 1) near++; /* another rounding, in formats with 8 bits */
            else if (off && !bad++) first = k;
        }
        if (bad || (dry && near)) SAY("memory %u, %llu bytes: %llu differ and %llu by one, the first at %#llx: %02x, was %02x", r->memory, (unsigned long long)size, (unsigned long long)bad, (unsigned long long)near, (unsigned long long)(r->from + first), got[first], want[first]), wrong++;
        else if (near && verbose) SAY("memory %u: %llu bytes differ by one", r->memory, (unsigned long long)near);
    }
    return wrong ? DIFFERS : SAME;
}

int main(int argc, char **argv) {
    static const char *const names[] = {"the same", "differ", "fail", "damaged", "not told well enough"};
    unsigned part = 0, parts = 1, ends[6] = {0}, all = 0, only = ~0u;
    for (int o; (o = getopt(argc, argv, "vu:p:")) != -1;) {
        if (o == 'v') verbose = true;
        else if (o == 'u') only = (unsigned)atoi(optarg);
        else if (o != 'p' || sscanf(optarg, "%u/%u", &part, &parts) != 2 || !parts) return 2;
    }
    dry = getenv("NO_GPU") != NULL;
    for (int f = optind; f < argc; f++) {
        struct stat st;
        const int fd = open(argv[f], O_RDONLY);
        const uint8_t *const data = fd < 0 || fstat(fd, &st) || !st.st_size ? MAP_FAILED : mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (data == MAP_FAILED) { perror(argv[f]); return 2; }
        struct rec_in in = {data, data + st.st_size, 0};
        struct table units = {0};
        blobs.count = pipes.count = 0;
        while ((size_t)(in.end - in.at) >= sizeof(struct rec_header)) {
            const struct rec_header *const h = get(&in, sizeof(*h));
            if (h->length > (uint64_t)(in.end - in.at)) break; /* the program ended while it wrote */
            struct rec_in r = {in.at, in.at + h->length, 0};
            in.at += h->length;
            if (h->tag == REC_HEAD) {
                const struct rec_sizes *const then = get(&r, sizeof(*then)), here = rec_sizes();
                if (!then || memcmp(then, &here, sizeof(here))) { printf("%s was made with other structs\n", argv[f]); return 2; }
            } else if (h->tag == REC_UNIT) add(&units, (struct rec_id){0, 0}, r);
            else { const struct rec_id id = get_id(&r); add(h->tag == REC_BLOB ? &blobs : &pipes, id, r); }
        }
        for (size_t i = 0; i < units.count; i++) {
            if (i % parts != part || (only != ~0u && i != only)) continue;
            all++, fflush(stdout);
            const pid_t p = fork();
            if (!p) { alarm(60); const int s = run(units.e[i].in); fflush(stdout); _exit(s); }
            int s = 0;
            waitpid(p, &s, 0);
            const bool ended = !WIFEXITED(s) || WEXITSTATUS(s) > NOT_TOLD;
            if (ended) printf("%s, unit %zu: ended with %s %d\n", argv[f], i, WIFEXITED(s) ? "status" : "signal", WIFEXITED(s) ? WEXITSTATUS(s) : WTERMSIG(s));
            else if (WEXITSTATUS(s)) printf("  that was %s, unit %zu: %s\n", argv[f], i, names[WEXITSTATUS(s)]);
            ends[ended ? 5 : WEXITSTATUS(s)]++;
        }
        free(units.e), munmap((void *)data, (size_t)st.st_size), close(fd);
    }
    printf("%u units: %u %s", all, ends[0], dry ? "compile, with jobs in order" : names[0]);
    for (unsigned i = 1; i <= NOT_TOLD; i++) printf(", %u %s", ends[i], names[i]);
    printf(", %u ended\n", ends[5]);
    return ends[DIFFERS] || ends[FAILS] || ends[DAMAGED] || ends[5];
}
