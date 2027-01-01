/* See job_check.h. The layouts are Mesa's (src/panfrost/genxml/v9.xml).
 *
 * Refused is what hangs or faults the GPU, or lets it write where it must not. A value that is only odd passes: a check that
 * complains about good jobs would soon be switched off. */
#define PAN_ARCH 9
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "genxml/gen_macros.h"
#include "job_check.h"

enum { MAX_NUMBERS = 65536, MAX_JOBS = 1 << 22 /* more than anybody draws: the chain is a circle of jobs without numbers */ };
#define SINK (0x8ull << 60) /* reads give 0 and writes go nowhere from here on */

bool job_check_growing_tables;

struct check {
    const struct job_gpu *gpu;
    const struct job_memory *memory;
    size_t memories;
    struct job_counts counts;
    uint64_t job; /* the one being read */
    const char *part;
    bool bad;
    char *why;
    size_t size;
};

__attribute__((format(printf, 2, 3))) static bool refuse(struct check *c, const char *format, ...) {
    if (c->bad) return false; /* the first one counts */
    c->bad = true;
    int n = snprintf(c->why, c->size, "job %#llx, %s: ", (unsigned long long)c->job, c->part);
    if (n < 0 || (size_t)n >= c->size) return false;
    va_list list;
    va_start(list, format), vsnprintf(c->why + n, c->size - (size_t)n, format, list), va_end(list);
    return false;
}
#define LL(x) ((unsigned long long)(x))

static const struct job_memory *find(const struct check *c, uint64_t at, uint64_t bytes) {
    for (size_t i = 0; i < c->memories; i++) {
        const struct job_memory *m = &c->memory[i];
        if (at >= m->gpu && at - m->gpu < m->size && bytes <= m->size - (at - m->gpu)) return m;
    }
    return NULL;
}
/* 'bytes' at 'at' all belong to one memory of the job */
static bool inside(struct check *c, const char *what, uint64_t at, uint64_t bytes) {
    const struct job_memory *m = find(c, at, bytes ? bytes : 1);
    if (m) return c->counts.unlisted += m->unlisted, true;
    return refuse(c, "%s: %llu bytes at %#llx are not in the job's memory", what, LL(bytes), LL(at));
}
/* The same, and a copy of them. A copy, because the memory may be uncached and is not aligned for every struct */
static bool take(struct check *c, const char *what, uint64_t at, uint64_t align, void *to, size_t bytes) {
    if (at % align) return refuse(c, "%s at %#llx is not aligned to %llu", what, LL(at), LL(align));
    if (!inside(c, what, at, bytes)) return false;
    const struct job_memory *m = find(c, at, bytes);
    if (!m->cpu) return refuse(c, "%s at %#llx is in memory that the CPU cannot read", what, LL(at));
    memcpy(to, m->cpu + (at - m->gpu), bytes);
    return true;
}
#define TAKE(c, what, at, T, name)                                                       \
    PREFIX2(T, PACKED_T) name##_packed;                                             \
    if (!take(c, what, at, pan_alignment(T), &name##_packed, sizeof(name##_packed))) return false; \
    pan_unpack(&name##_packed, T, name)

static bool check_program(struct check *c, uint64_t at, unsigned stage) {
    TAKE(c, "shader program", at, SHADER_PROGRAM, p);
    if (p.type != MALI_DESCRIPTOR_TYPE_SHADER) return refuse(c, "shader program at %#llx has type %u", LL(at), p.type);
    if (p.stage != stage) return refuse(c, "shader program is for stage %u and not %u", p.stage, stage);
    if (p.binary % 128) return refuse(c, "shader code at %#llx is not aligned to 128", LL(p.binary));
    if (!inside(c, "shader code", p.binary, 8)) return false;
    if (find(c, p.binary, 8)->no_execute) return refuse(c, "shader code at %#llx is in memory that is not for code", LL(p.binary));
    return true;
}

static bool check_storage(struct check *c, uint64_t at, uint64_t group_threads) {
    TAKE(c, "local storage", at, LOCAL_STORAGE, s);
    if (s.tls_base_pointer) {
        const uint64_t base = s.tls_address_mode == MALI_ADDRESS_MODE_PACKED ? s.tls_base_pointer << 8 : s.tls_base_pointer;
        if (!inside(c, "stacks", base, (16ull << s.tls_size) * c->gpu->threads * c->gpu->cores)) return false;
    } else if (s.tls_size)
        return refuse(c, "stacks of %llu bytes have no memory", LL(16ull << s.tls_size));
    if (s.wls_instances == MALI_LOCAL_STORAGE_NO_WORKGROUP_MEM) return true;
    if (!group_threads) return refuse(c, "threadgroup memory for a draw");
    if (!s.wls_base_pointer) return refuse(c, "threadgroup memory has no address");
    if (!s.wls_size_scale) return refuse(c, "threadgroup memory of no size");
    const uint64_t bytes = (1ull << (s.wls_size_scale - 1)) * s.wls_instances * c->gpu->cores;
    if (!inside(c, "threadgroup memory", s.wls_base_pointer, bytes)) return false;
    if (s.wls_base_pointer >> 32 != (s.wls_base_pointer + bytes - 1) >> 32) return refuse(c, "threadgroup memory crosses a border of 4 GB");
    return true;
}

static bool check_texture(struct check *c, const struct MALI_TEXTURE *t) {
    uint64_t planes = (uint64_t)t->levels * t->array_size;
    if (t->dimension == MALI_TEXTURE_DIMENSION_CUBE) planes *= 6;
    if (!inside(c, "a texture's planes", t->surfaces, planes * pan_size(GENERIC_PLANE))) return false;
    for (uint64_t i = 0; i < planes; i++) {
        const uint64_t at = t->surfaces + i * pan_size(GENERIC_PLANE);
        TAKE(c, "a texture's plane", at, PLANE_HEADER, h);
        if (h.type != MALI_DESCRIPTOR_TYPE_PLANE) return refuse(c, "plane %llu of a texture has type %u", LL(i), h.type);
        if (h.plane_type != MALI_PLANE_TYPE_GENERIC) continue; /* packed ones have other sizes */
        TAKE(c, "a texture's plane", at, GENERIC_PLANE, p);
        if (!inside(c, "a texture's pixels", p.pointer, p.size)) return false;
    }
    return true;
}

/* A table of tables, with their number in the low bits of its address */
static bool check_resources(struct check *c, uint64_t tables) {
    const unsigned count = tables & 63;
    tables &= ~63ull;
    if (!tables) return count ? refuse(c, "%u tables at address 0", count) : true;
    for (unsigned i = 0; i < count; i++) {
        struct mali_resource_packed packed;
        if (!take(c, "resource table", tables + i * sizeof(packed), 16, &packed, sizeof(packed))) return false;
        pan_unpack(&packed, RESOURCE, r);
        if (!r.address || !r.size) continue;
        if (r.address % 32 || r.size % 32) return refuse(c, "table %u: %llu bytes at %#llx, not in steps of 32", i, LL(r.size), LL(r.address));
        if (!inside(c, "a table's descriptors", r.address, job_check_growing_tables ? 32 : r.size)) return false;
        if (!r.contains_descriptors) continue;
        for (uint64_t at = r.address; at < r.address + r.size; at += 32) {
            if (job_check_growing_tables && !find(c, at, 32)) break; /* nothing came behind it yet. What a shader takes from there is a fault, which the GPU tells */
            TAKE(c, "a descriptor", at, DESCRIPTOR_HEADER, h);
            switch (h.type) {
            case MALI_DESCRIPTOR_TYPE_NULL: case MALI_DESCRIPTOR_TYPE_SAMPLER: case MALI_DESCRIPTOR_TYPE_ATTRIBUTE: break;
            case MALI_DESCRIPTOR_TYPE_BUFFER: {
                TAKE(c, "a buffer descriptor", at, BUFFER, b);
                if (b.size && b.address && b.address < SINK && !inside(c, "a buffer", b.address, b.size)) return false;
                break;
            }
            case MALI_DESCRIPTOR_TYPE_TEXTURE: {
                TAKE(c, "a texture descriptor", at, TEXTURE, t);
                if (!check_texture(c, &t)) return false;
                break;
            }
            default: return refuse(c, "table %u, descriptor %llu has type %u", i, LL((at - r.address) / 32), h.type);
            }
        }
    }
    return true;
}

static bool check_shader(struct check *c, const struct MALI_SHADER_ENVIRONMENT *e, unsigned stage, uint64_t group_threads) {
    if (!e->shader) return refuse(c, "no shader");
    if (!check_program(c, e->shader, stage) || !check_resources(c, e->resources)) return false;
    if (!e->thread_storage) return refuse(c, "no local storage");
    if (!check_storage(c, e->thread_storage, group_threads)) return false;
    if (e->fau_count && !inside(c, "constants (FAU)", e->fau, e->fau_count * 8ull)) return false;
    return e->fau % 8 ? refuse(c, "constants (FAU) at %#llx are not aligned to 8", LL(e->fau)) : true;
}

#define TAKE_JOB(c, at, T, name)          \
    PREFIX2(T, PACKED_T) name;       \
    if (!take(c, "job", at, 128, &name, sizeof(name))) return false

static bool check_compute(struct check *c, uint64_t at) {
    c->part = "compute", c->counts.compute++;
    TAKE_JOB(c, at, COMPUTE_JOB, job);
    pan_section_unpack(&job, COMPUTE_JOB, PAYLOAD, p);
    const uint64_t threads = (uint64_t)p.workgroup_size_x * p.workgroup_size_y * p.workgroup_size_z;
    if (threads > c->gpu->group_threads) return refuse(c, "%llu threads in a group, the most is %u", LL(threads), c->gpu->group_threads);
    if (!p.workgroup_count_x || !p.workgroup_count_y || !p.workgroup_count_z)
        return refuse(c, "a grid of %llu x %llu x %llu groups", LL(p.workgroup_count_x), LL(p.workgroup_count_y), LL(p.workgroup_count_z));
    if (!p.task_increment) return refuse(c, "tasks of 0 groups never end"); /* measured: status 8 until the time limit */
    if (p.task_axis > MALI_TASK_AXIS_Z) return refuse(c, "tasks along axis %u", p.task_axis);
    /* Kernels that do nothing with their constants compile to nothing. The job then ends at once (measured) */
    return p.compute.shader ? check_shader(c, &p.compute, MALI_SHADER_STAGE_COMPUTE, threads) : true;
}

static bool check_draw(struct check *c, const struct MALI_DRAW *d) {
    TAKE(c, "depth and stencil", d->depth_stencil, DEPTH_STENCIL, z);
    if (z.type != MALI_DESCRIPTOR_TYPE_DEPTH_STENCIL) return refuse(c, "depth and stencil have type %u", z.type);
    if (d->blend_count > 8) return refuse(c, "%u blend descriptors", d->blend_count);
    if (d->blend_count && !inside(c, "blend descriptors", d->blend, d->blend_count * (uint64_t)pan_size(BLEND))) return false;
    if (d->flags_0.occlusion_query != MALI_OCCLUSION_MODE_DISABLED && !inside(c, "an occlusion query", d->occlusion, 8)) return false;
    /* without a fragment shader only depth is drawn */
    return d->shader.shader ? check_shader(c, &d->shader, MALI_SHADER_STAGE_FRAGMENT, 0) : true;
}

static bool check_tiler(struct check *c, uint64_t at) {
    TAKE(c, "tiler context", at, TILER_CONTEXT, t);
    TAKE(c, "tiler heap", t.heap, TILER_HEAP, h);
    if (h.type != MALI_DESCRIPTOR_TYPE_BUFFER || h.buffer_type != MALI_BUFFER_TYPE_TILER_HEAP) return refuse(c, "tiler heap has type %u, %u", h.type, h.buffer_type);
    if (!inside(c, "the tiler's memory", h.base, h.size)) return false;
    if (h.bottom < h.base || h.top > h.base + h.size || h.bottom > h.top)
        return refuse(c, "the tiler's memory is %#llx..%#llx in %#llx + %llu", LL(h.bottom), LL(h.top), LL(h.base), LL(h.size));
    if (!t.hierarchy_mask) return refuse(c, "the tiler has no bin sizes");
    return true;
}

static bool check_vertex(struct check *c, uint64_t at) {
    c->part = "draw", c->counts.draws++;
    TAKE_JOB(c, at, MALLOC_VERTEX_JOB, job);
    pan_section_unpack(&job, MALLOC_VERTEX_JOB, PRIMITIVE, p);
    pan_section_unpack(&job, MALLOC_VERTEX_JOB, INDICES, indices);
    pan_section_unpack(&job, MALLOC_VERTEX_JOB, TILER, tiler);
    pan_section_unpack(&job, MALLOC_VERTEX_JOB, SCISSOR, scissor);
    pan_section_unpack(&job, MALLOC_VERTEX_JOB, DRAW, draw);
    pan_section_unpack(&job, MALLOC_VERTEX_JOB, POSITION, position);
    pan_section_unpack(&job, MALLOC_VERTEX_JOB, VARYING, varying);
    if (p.draw_mode > MALI_DRAW_MODE_QUADS || p.draw_mode == 7) return refuse(c, "draw mode %u", p.draw_mode);
    if (p.index_type > MALI_INDEX_TYPE_UINT32) return refuse(c, "index type %u", p.index_type);
    if (p.index_type) {
        const uint64_t each = 1ull << (p.index_type - 1);
        if (indices.address % each) return refuse(c, "indices of %llu bytes at %#llx", LL(each), LL(indices.address));
        if (p.index_count && !inside(c, "indices", indices.address, p.index_count * each)) return false;
    }
    if (scissor.scissor_minimum_x > scissor.scissor_maximum_x || scissor.scissor_minimum_y > scissor.scissor_maximum_y)
        return refuse(c, "scissor %u..%u, %u..%u", scissor.scissor_minimum_x, scissor.scissor_maximum_x, scissor.scissor_minimum_y, scissor.scissor_maximum_y);
    if (tiler.address && !check_tiler(c, tiler.address)) return false; /* 0: nothing is rasterized */
    c->part = "draw, vertex";
    if (!check_shader(c, &position, MALI_SHADER_STAGE_VERTEX, 0)) return false;
    c->part = "draw, varyings";
    if (p.secondary_shader && !check_shader(c, &varying, MALI_SHADER_STAGE_VERTEX, 0)) return false;
    c->part = "draw, fragment";
    return tiler.address ? check_draw(c, &draw) : true;
}

static bool check_fullscreen(struct check *c, uint64_t at) {
    c->part = "fullscreen", c->counts.draws++;
    TAKE_JOB(c, at, FULLSCREEN_JOB, job);
    pan_section_unpack(&job, FULLSCREEN_JOB, DCD, draw);
    pan_section_unpack(&job, FULLSCREEN_JOB, TILER, tiler);
    pan_section_unpack(&job, FULLSCREEN_JOB, SCISSOR, scissor);
    if (scissor.scissor_minimum_x > scissor.scissor_maximum_x || scissor.scissor_minimum_y > scissor.scissor_maximum_y)
        return refuse(c, "scissor %u..%u, %u..%u", scissor.scissor_minimum_x, scissor.scissor_maximum_x, scissor.scissor_minimum_y, scissor.scissor_maximum_y);
    if (!check_tiler(c, tiler.address)) return false;
    TAKE(c, "draw", draw.address, DRAW, d);
    return check_draw(c, &d);
}

/* Rows [0, rows) of a picture that a pass writes: its first and last byte that are certain */
static bool check_target(struct check *c, const char *what, uint64_t base, unsigned block, uint32_t row_stride, uint32_t surface_stride, uint32_t surfaces, uint32_t rows) {
    switch (block) {
    case MALI_BLOCK_FORMAT_NO_WRITE: return true;
    case MALI_BLOCK_FORMAT_LINEAR: break;
    case MALI_BLOCK_FORMAT_TILED_U_INTERLEAVED: rows = (rows + 15) / 16; break;
    case MALI_BLOCK_FORMAT_AFBC: case MALI_BLOCK_FORMAT_AFBC_TILED: return inside(c, what, base, 16);
    default: return refuse(c, "%s has block format %u", what, block);
    }
    if (rows > 1 && !row_stride) return refuse(c, "%s has rows of 0 bytes", what);
    return inside(c, what, base, (uint64_t)row_stride * (rows - 1) + (uint64_t)surface_stride * (surfaces - 1) + 1);
}

static bool check_fragment(struct check *c, uint64_t at) {
    c->part = "pass", c->counts.fragment++;
    TAKE_JOB(c, at, FRAGMENT_JOB, job);
    pan_section_unpack(&job, FRAGMENT_JOB, PAYLOAD, f);
    const uint64_t tag = f.framebuffer & 63, framebuffer = f.framebuffer & ~63ull;
    if (f.bound_min_x > f.bound_max_x || f.bound_min_y > f.bound_max_y)
        return refuse(c, "tiles %u..%u, %u..%u", f.bound_min_x, f.bound_max_x, f.bound_min_y, f.bound_max_y);
    struct mali_framebuffer_packed packed;
    if (!take(c, "framebuffer", framebuffer, 64, &packed, sizeof(packed))) return false;
    pan_section_unpack(&packed, FRAMEBUFFER, PARAMETERS, p);
    if (tag != (1u | (p.has_zs_crc_extension ? 2u : 0u) | (p.render_target_count - 1u) << 2))
        return refuse(c, "the framebuffer's tag is %#llx with %u targets, extension %u", LL(tag), p.render_target_count, p.has_zs_crc_extension);
    if (p.render_target_count > 8) return refuse(c, "%u render targets", p.render_target_count);
    if (f.bound_max_x * 16u >= p.width || f.bound_max_y * 16u >= p.height)
        return refuse(c, "tiles up to %u, %u of a pass of %u x %u", f.bound_max_x, f.bound_max_y, p.width, p.height);
    if (p.bound_min_x > p.bound_max_x || p.bound_min_y > p.bound_max_y || p.bound_max_x >= p.width || p.bound_max_y >= p.height)
        return refuse(c, "bounds %u..%u, %u..%u of a pass of %u x %u", p.bound_min_x, p.bound_max_x, p.bound_min_y, p.bound_max_y, p.width, p.height);
    if (p.sample_locations && !inside(c, "sample positions", p.sample_locations, 64)) return false;
    if (p.tiler && !check_tiler(c, p.tiler)) return false;
    const uint32_t rows = p.bound_max_y + 1, samples = p.sample_count;
    uint64_t next = framebuffer + sizeof(packed);
    if (p.has_zs_crc_extension) {
        struct mali_zs_crc_extension_packed e;
        if (!take(c, "depth target", next, 64, &e, sizeof(e))) return false;
        /* Depth and stencil share these 64 bytes, and Mesa's unpacking complains about the bits of the other one */
        struct mali_zs_crc_extension_packed depth = e, stencil = e;
        for (int i = 12; i < 16; i++) depth.opaque[i] = 0;
        for (int i = 8; i < 12; i++) stencil.opaque[i] = 0;
        depth.opaque[0] &= 0x800003ff, stencil.opaque[0] &= 0x83ff0000;
        pan_cast_and_unpack(&depth, ZS_TARGET, z);
        pan_cast_and_unpack(&stencil, S_TARGET, s);
        if (p.z_write_enable && z.write_format &&
            !check_target(c, "the depth target", z.base, z.block_format, z.row_stride, z.surface_stride, z.msaa == MALI_MSAA_LAYERED ? samples : 1, rows)) return false;
        if (p.s_write_enable && s.write_format &&
            !check_target(c, "the stencil target", s.base, s.block_format, s.row_stride, s.surface_stride, s.msaa == MALI_MSAA_LAYERED ? samples : 1, rows)) return false;
        next += sizeof(e);
    }
    static const char *const names[] = {"color target 0", "color target 1", "color target 2", "color target 3", "color target 4", "color target 5", "color target 6", "color target 7"};
    for (unsigned i = 0; i < p.render_target_count; i++, next += pan_size(RENDER_TARGET)) {
        struct mali_render_target_packed e;
        if (!take(c, names[i], next, 64, &e, sizeof(e))) return false;
        pan_cast_and_unpack(&e, RGB_RENDER_TARGET, t);
        if (!t.write_enable || t.yuv_enable) continue;
        if (!check_target(c, names[i], t.writeback_buffer.base, t.writeback_block_format, t.writeback_buffer.row_stride, t.writeback_buffer.surface_stride,
                          t.writeback_msaa == MALI_MSAA_LAYERED ? samples : 1, rows)) return false;
    }
    const unsigned mode[] = {p.pre_frame_0, p.pre_frame_1, p.post_frame};
    for (unsigned i = 0; i < 3; i++) {
        if (mode[i] == MALI_PRE_POST_FRAME_SHADER_MODE_NEVER) continue;
        c->part = i == 2 ? "pass, shader at its end" : "pass, shader at its start";
        TAKE(c, "draw", p.frame_shader_dcds + i * pan_size(DRAW), DRAW, d);
        if (!check_draw(c, &d)) return false;
    }
    return true;
}

static bool check_chain(struct check *c, uint64_t at, bool fragment) {
    static _Thread_local uint8_t seen[MAX_NUMBERS / 8]; /* by index */
    memset(seen, 0, sizeof(seen));
    c->part = "chain";
    if (!at) return refuse(c, "no jobs");
    bool kept = false; /* does the job before keep the GPU from reading this one early? */
    for (uint64_t next; at; at = next) {
        c->job = at, c->part = "header";
        if (++c->counts.jobs > MAX_JOBS) return refuse(c, "the chain has no end");
        TAKE(c, "job", at, JOB_HEADER, h);
        next = h.next;
        if (h.exception_status || h.first_incomplete_task || h.fault_pointer) return refuse(c, "it has run already, status %#llx", LL(h.exception_status));
        const unsigned depends[] = {h.dependency_1, h.dependency_2};
        for (int i = 0; i < 2; i++)
            if (depends[i] && !(seen[depends[i] / 8] & 1 << depends[i] % 8)) return refuse(c, "it waits for job %u, which does not come before it", depends[i]);
        if (h.index && seen[h.index / 8] & 1 << h.index % 8) return refuse(c, "a second job %u, or the chain is a circle", h.index);
        seen[h.index / 8] |= (uint8_t)(1 << h.index % 8);
        if ((h.type == MALI_JOB_TYPE_FRAGMENT) != fragment) return refuse(c, "type %u in the slot for %s", h.type, fragment ? "passes" : "everything else");
        bool ok = true;
        switch (h.type) {
        case MALI_JOB_TYPE_NOT_STARTED: /* a job before it fills it in */
            if (!h.dependency_1 && !h.dependency_2) return refuse(c, "it has no type, and waits for no job that could give it one");
            if (!kept) return refuse(c, "it has no type, and the job before it lets the GPU read it too early (Suppress Prefetch)"); /* seen on the Astro: status 0x10258 */
            break;
        case MALI_JOB_TYPE_NULL: case MALI_JOB_TYPE_CACHE_FLUSH: break;
        case MALI_JOB_TYPE_WRITE_VALUE: {
            c->part = "write value";
            TAKE_JOB(c, at, WRITE_VALUE_JOB, job);
            pan_section_unpack(&job, WRITE_VALUE_JOB, PAYLOAD, w);
            if (w.type < MALI_WRITE_VALUE_TYPE_CYCLE_COUNTER || w.type > MALI_WRITE_VALUE_TYPE_IMMEDIATE_64) return refuse(c, "type %u", w.type);
            const uint64_t bytes = w.type >= MALI_WRITE_VALUE_TYPE_IMMEDIATE_8 ? 1ull << (w.type - MALI_WRITE_VALUE_TYPE_IMMEDIATE_8) : 8;
            if (w.address % bytes) return refuse(c, "%llu bytes at %#llx", LL(bytes), LL(w.address));
            ok = inside(c, "its target", w.address, bytes);
            break;
        }
        case MALI_JOB_TYPE_COMPUTE: ok = check_compute(c, at); break;
        case MALI_JOB_TYPE_MALLOC_VERTEX: ok = check_vertex(c, at); break;
        case MALI_JOB_TYPE_FULLSCREEN: ok = check_fullscreen(c, at); break;
        case MALI_JOB_TYPE_FRAGMENT: ok = check_fragment(c, at); break;
        default: return refuse(c, "type %u", h.type);
        }
        if (!ok) return false;
        kept = h.suppress_prefetch;
    }
    return true;
}

bool job_check(const struct job_gpu *gpu, const struct job_memory *memory, size_t memories, uint64_t chain, bool fragment, struct job_counts *counts,
               char *why, size_t size) {
    struct check c = {.gpu = gpu, .memory = memory, .memories = memories, .why = why, .size = size, .part = "chain"};
    if (size) why[0] = 0;
    const bool ok = check_chain(&c, chain, fragment);
    if (counts) *counts = c.counts;
    return ok;
}
