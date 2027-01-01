/* The checker's own test, without a GPU: a good chain of jobs has to pass, and each way to break it has to be found, with the right words. */
#define PAN_ARCH 9
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "genxml/gen_macros.h"
#include "job_check.h"

#define BASE 0x10000000ull
enum { SIZE = 1 << 20, CODE = 0x1000, PROGRAM = 0x2000, STORAGE = 0x2100, TABLES = 0x2200, DESCRIPTORS = 0x2300, PLANES = 0x2400, DEPTH = 0x2500, BLENDS = 0x2600,
       TILER = 0x2700, HEAP = 0x2800, FBD = 0x3000, JOBS = 0x4000, DATA = 0x8000, STACKS = 0x40000 };
#define HEAP_BASE 0x20000000ull
static _Alignas(4096) uint8_t m[SIZE], code[4096];
#define AT(T, offset) ((PREFIX2(T, PACKED_T) *)(m + (offset)))

static void header(unsigned at, unsigned type, unsigned index, unsigned depends, uint64_t next) {
    pan_pack(AT(JOB_HEADER, at), JOB_HEADER, h) { h.type = type, h.index = index, h.dependency_1 = depends, h.next = next; }
}
static void shader(struct MALI_SHADER_ENVIRONMENT *e, unsigned stage) {
    e->shader = BASE + PROGRAM + 32 * stage, e->resources = (BASE + TABLES) | 1, e->thread_storage = BASE + STORAGE + (stage == 1 ? 0 : 64);
    e->fau = BASE + DATA, e->fau_count = 4;
}
enum { COMPUTE = JOBS, DRAWING = JOBS + 0x100, LAST = JOBS + 0x300, PASS = JOBS + 0x400 };

static void build(void) {
    memset(m, 0, sizeof(m));
    for (unsigned stage = 1; stage <= 3; stage++)
        pan_pack(AT(SHADER_PROGRAM, PROGRAM + 32 * stage), SHADER_PROGRAM, p) { p.stage = stage, p.binary = 0x30000000 + 128 * stage; }
    pan_pack(AT(LOCAL_STORAGE, STORAGE), LOCAL_STORAGE, s) {
        s.tls_size = 0, s.tls_address_mode = MALI_ADDRESS_MODE_PACKED, s.tls_base_pointer = (BASE + STACKS) >> 8;
        s.wls_instances = 4, s.wls_size_scale = 8, s.wls_base_pointer = BASE + 0x20000;
    }
    pan_pack(AT(LOCAL_STORAGE, STORAGE + 64), LOCAL_STORAGE, s) { s.wls_instances = MALI_LOCAL_STORAGE_NO_WORKGROUP_MEM; }
    pan_pack(AT(RESOURCE, TABLES), RESOURCE, r) { r.address = BASE + DESCRIPTORS, r.size = 96; }
    pan_pack(AT(BUFFER, DESCRIPTORS), BUFFER, b) { b.address = BASE + DATA, b.size = 256; }
    pan_pack(AT(TEXTURE, DESCRIPTORS + 32), TEXTURE, t) { t.dimension = MALI_TEXTURE_DIMENSION_2D, t.width = 8, t.height = 8, t.surfaces = BASE + PLANES; }
    pan_pack(AT(GENERIC_PLANE, PLANES), GENERIC_PLANE, p) { p.pointer = BASE + DATA, p.size = 256, p.row_stride = 32; }
    pan_pack(AT(DEPTH_STENCIL, DEPTH), DEPTH_STENCIL, z);
    pan_pack(AT(TILER_CONTEXT, TILER), TILER_CONTEXT, t) { t.hierarchy_mask = 10, t.fb_width = 64, t.fb_height = 32, t.heap = BASE + HEAP; }
    pan_pack(AT(TILER_HEAP, HEAP), TILER_HEAP, h) { h.size = 1 << 20, h.base = h.bottom = HEAP_BASE, h.top = HEAP_BASE + (1 << 20); }

    header(COMPUTE, MALI_JOB_TYPE_COMPUTE, 1, 0, BASE + DRAWING);
    pan_section_pack(m + COMPUTE, COMPUTE_JOB, PAYLOAD, p) {
        p.workgroup_size_x = 8, p.workgroup_size_y = 8, p.workgroup_size_z = 1, p.workgroup_count_x = 5, p.workgroup_count_y = p.workgroup_count_z = 1;
        shader(&p.compute, 1);
    }
    header(DRAWING, MALI_JOB_TYPE_MALLOC_VERTEX, 2, 1, BASE + LAST);
    pan_section_pack(m + DRAWING, MALLOC_VERTEX_JOB, PRIMITIVE, p) { p.draw_mode = MALI_DRAW_MODE_TRIANGLES, p.index_type = MALI_INDEX_TYPE_UINT16, p.index_count = 3, p.secondary_shader = true; }
    pan_section_pack(m + DRAWING, MALLOC_VERTEX_JOB, INSTANCE_COUNT, n) { n.count = 1; }
    pan_section_pack(m + DRAWING, MALLOC_VERTEX_JOB, TILER, t) { t.address = BASE + TILER; }
    pan_section_pack(m + DRAWING, MALLOC_VERTEX_JOB, SCISSOR, s) { s.scissor_maximum_x = 63, s.scissor_maximum_y = 31; }
    pan_section_pack(m + DRAWING, MALLOC_VERTEX_JOB, INDICES, i) { i.address = BASE + DATA; }
    pan_section_pack(m + DRAWING, MALLOC_VERTEX_JOB, DRAW, d) { d.depth_stencil = BASE + DEPTH, d.blend_count = 1, d.blend = BASE + BLENDS, shader(&d.shader, 2); }
    pan_section_pack(m + DRAWING, MALLOC_VERTEX_JOB, POSITION, e) { shader(&e, 3); }
    pan_section_pack(m + DRAWING, MALLOC_VERTEX_JOB, VARYING, e) { shader(&e, 3); }
    header(LAST, MALI_JOB_TYPE_WRITE_VALUE, 3, 2, 0);
    pan_section_pack(m + LAST, WRITE_VALUE_JOB, PAYLOAD, w) { w.type = MALI_WRITE_VALUE_TYPE_IMMEDIATE_32, w.address = BASE + DATA; }

    header(PASS, MALI_JOB_TYPE_FRAGMENT, 1, 0, 0);
    pan_section_pack(m + PASS, FRAGMENT_JOB, PAYLOAD, f) { f.bound_max_x = 3, f.bound_max_y = 1, f.framebuffer = (BASE + FBD) | 1; }
    pan_section_pack(m + FBD, FRAMEBUFFER, PARAMETERS, p) {
        p.width = 64, p.height = 32, p.bound_max_x = 63, p.bound_max_y = 31, p.sample_count = 1, p.effective_tile_size = 256, p.render_target_count = 1;
        p.color_buffer_allocation = 1024, p.tiler = BASE + TILER;
    }
    pan_pack(AT(RGB_RENDER_TARGET, FBD + 128), RGB_RENDER_TARGET, t) {
        t.write_enable = true, t.writeback_block_format = MALI_BLOCK_FORMAT_LINEAR, t.writeback_buffer.base = BASE + DATA, t.writeback_buffer.row_stride = 256;
    }
}

static const struct job_gpu gpu = {.threads = 1024, .group_threads = 512, .cores = 19};
static const struct job_memory memory[] = {{BASE, SIZE, m, true, false}, {HEAP_BASE, 1 << 20, NULL, true, false}, {0x30000000, 4096, code, false, true}};
static int failed, tests;
static void expect(const char *what, const char *words, bool pass) {
    char why[512];
    const bool ok = job_check(&gpu, memory, 3, BASE + (pass ? PASS : COMPUTE), pass, NULL, why, sizeof(why));
    const bool right = words ? !ok && strstr(why, words) : ok;
    tests++, failed += !right;
    printf("%s %-46s %s\n", right ? "ok  " : "FAIL", what, ok ? "passes" : why);
}
/* unpacks one struct, changes it, packs it again */
#define CHANGE(T, offset, change) do { pan_unpack(AT(T, offset), T, v_); struct PREFIX1(T) old_ = v_; pan_pack(AT(T, offset), T, v) { v = old_; change; } } while (0)
#define SECTION(A, S, offset, change) do { pan_section_unpack(m + (offset), A, S, v_); pan_section_pack(m + (offset), A, S, v) { v = v_; change; } } while (0)
#define BREAK(what, words, pass, ...) do { build(); __VA_ARGS__; expect(what, words, pass); } while (0)

int main(void) {
    BREAK("a good chain", NULL, false, );
    BREAK("a good pass", NULL, true, );
#define PAYLOAD_(change) SECTION(COMPUTE_JOB, PAYLOAD, COMPUTE, change)
    BREAK("tasks of 0 groups (the fault of 2026-12-31)", "0 groups", false, PAYLOAD_(v.task_increment = 0));
    BREAK("task axis 3", "axis 3", false, PAYLOAD_(v.task_axis = 3));
    BREAK("no groups", "5 x 0 x 1", false, PAYLOAD_(v.workgroup_count_y = 0));
    BREAK("a group of 1,024 threads", "threads in a group", false, PAYLOAD_(v.workgroup_size_x = 128));
    BREAK("a kernel of nothing", NULL, false, PAYLOAD_(v.compute.shader = 0));
    BREAK("no vertex shader", "no shader", false, SECTION(MALLOC_VERTEX_JOB, POSITION, DRAWING, v.shader = 0));
    BREAK("the shader of another stage", "stage 2", false, PAYLOAD_(v.compute.shader = BASE + PROGRAM + 64));
    BREAK("too many constants", "FAU", false, PAYLOAD_(v.compute.fau = BASE + SIZE - 8));
    BREAK("no local storage", "no local storage", false, PAYLOAD_(v.compute.thread_storage = 0));
    BREAK("code where none may be", "not for code", false, CHANGE(SHADER_PROGRAM, PROGRAM + 32, v.binary = BASE + CODE));
    BREAK("code nowhere", "shader code", false, CHANGE(SHADER_PROGRAM, PROGRAM + 32, v.binary = 0x70000000));
    BREAK("stacks too large", "stacks", false, CHANGE(LOCAL_STORAGE, STORAGE, v.tls_size = 6));
    BREAK("stacks without memory", "have no memory", false, CHANGE(LOCAL_STORAGE, STORAGE, (v.tls_size = 6, v.tls_base_pointer = 0)));
    BREAK("threadgroup memory too large", "threadgroup memory", false, CHANGE(LOCAL_STORAGE, STORAGE, v.wls_size_scale = 18));
    BREAK("a buffer over the end", "a buffer", false, CHANGE(BUFFER, DESCRIPTORS, v.size = SIZE));
    BREAK("a buffer into the sink", NULL, false, CHANGE(BUFFER, DESCRIPTORS, v.address = 8ull << 60));
    BREAK("a texture without planes", "planes", false, CHANGE(TEXTURE, DESCRIPTORS + 32, v.surfaces = 0));
    BREAK("a texture's pixels over the end", "pixels", false, CHANGE(GENERIC_PLANE, PLANES, v.size = SIZE));
    BREAK("a descriptor of no type", "has type 14", false, m[DESCRIPTORS + 64] = 14);
    BREAK("a table over the end", "table", false, CHANGE(RESOURCE, TABLES, v.address = BASE + SIZE - 32));
    job_check_growing_tables = true;
    BREAK("a growing table over the end", NULL, false, CHANGE(RESOURCE, TABLES, v.address = BASE + SIZE - 32));
    BREAK("a growing table without any memory", "table", false, CHANGE(RESOURCE, TABLES, v.address = BASE + SIZE));
    BREAK("a growing table with a descriptor of no type", "has type 14", false, m[DESCRIPTORS + 64] = 14);
    job_check_growing_tables = false;
#define HEADER(offset, change) CHANGE(JOB_HEADER, offset, change)
    BREAK("a circle", "circle", false, HEADER(LAST, v.next = BASE + COMPUTE));
    BREAK("a circle of jobs without numbers", "no end", false, HEADER(COMPUTE, v.index = 0); HEADER(DRAWING, (v.index = 0, v.dependency_1 = 0)); HEADER(LAST, (v.index = 0, v.dependency_1 = 0, v.next = BASE + COMPUTE)));
    BREAK("the next job nowhere", "not in the job's memory", false, HEADER(LAST, v.next = 0x70000000));
    BREAK("the next job askew", "aligned", false, HEADER(LAST, v.next = BASE + COMPUTE + 64));
    BREAK("waits for a later job", "does not come before", false, HEADER(COMPUTE, v.dependency_1 = 3));
    BREAK("has run already", "run already", false, HEADER(COMPUTE, v.exception_status = 1));
    BREAK("an unknown type", "type 5", false, HEADER(COMPUTE, v.type = 5));
    BREAK("no type and nobody to give it", "no type", false, HEADER(COMPUTE, v.type = 0));
#define FILLED HEADER(LAST, (v.type = MALI_JOB_TYPE_NOT_STARTED, v.dependency_1 = 1))
    BREAK("no type yet, and read too early", "too early", false, FILLED);
    BREAK("no type yet, and not read before its time", NULL, false, FILLED; HEADER(DRAWING, v.suppress_prefetch = true));
    BREAK("a pass in the wrong slot", "slot", false, HEADER(LAST, v.type = MALI_JOB_TYPE_FRAGMENT));
    BREAK("a value written nowhere", "its target", false, SECTION(WRITE_VALUE_JOB, PAYLOAD, LAST, v.address = 0x70000000));
#define DRAWING_(S, change) SECTION(MALLOC_VERTEX_JOB, S, DRAWING, change)
    BREAK("too many indices", "indices", false, DRAWING_(PRIMITIVE, v.index_count = SIZE));
    BREAK("draw mode 7", "draw mode", false, DRAWING_(PRIMITIVE, v.draw_mode = 7));
    BREAK("scissor inside out", "scissor", false, DRAWING_(SCISSOR, v.scissor_minimum_x = 64));
    BREAK("no depth and stencil", "depth and stencil", false, DRAWING_(DRAW, v.depth_stencil = 0));
    BREAK("blend descriptors nowhere", "blend", false, DRAWING_(DRAW, v.blend = 0x70000000));
    BREAK("the varyings' shader is a fragment shader", "varyings", false, DRAWING_(VARYING, v.shader = BASE + PROGRAM + 64));
    BREAK("only depth", NULL, false, DRAWING_(DRAW, v.shader.shader = 0));
    BREAK("tiler memory over the end", "tiler", false, CHANGE(TILER_HEAP, HEAP, v.size = 2 << 20));
    BREAK("no bin sizes", "bin sizes", false, CHANGE(TILER_CONTEXT, TILER, v.hierarchy_mask = 0));
#define FULL(change) do { \
        header(DRAWING, MALI_JOB_TYPE_FULLSCREEN, 2, 1, BASE + LAST); \
        pan_pack(AT(DRAW, 0x5000), DRAW, d) { d.depth_stencil = BASE + DEPTH, d.blend_count = 1, d.blend = BASE + BLENDS, shader(&d.shader, 2); } \
        pan_section_pack(m + DRAWING, FULLSCREEN_JOB, DCD, v) { v.address = BASE + 0x5000; change; } \
        pan_section_pack(m + DRAWING, FULLSCREEN_JOB, TILER, t) { t.address = BASE + TILER; } \
    } while (0)
    BREAK("a fullscreen job", NULL, false, FULL());
    BREAK("a fullscreen job without its draw", "fullscreen: draw", false, FULL(v.address = 0));
#define PASS_(change) SECTION(FRAMEBUFFER, PARAMETERS, FBD, change)
    BREAK("tiles outside of the pass", "tiles up to", true, SECTION(FRAGMENT_JOB, PAYLOAD, PASS, v.bound_max_x = 4));
    BREAK("the wrong tag", "tag", true, PASS_(v.render_target_count = 2));
    BREAK("bounds outside of the pass", "bounds", true, PASS_(v.bound_max_y = 32));
    BREAK("a shader at the start, nowhere", "at its start", true, PASS_(v.pre_frame_0 = MALI_PRE_POST_FRAME_SHADER_MODE_ALWAYS));
#define TARGET(change) CHANGE(RGB_RENDER_TARGET, FBD + 128, change)
    BREAK("a target over the end", "color target 0", true, TARGET(v.writeback_buffer.base = BASE + SIZE - 4096));
    BREAK("a target with rows of 0 bytes", "rows of 0", true, TARGET(v.writeback_buffer.row_stride = 0));
    BREAK("a target that is not written", NULL, true, TARGET((v.write_enable = false, v.writeback_buffer.base = 0)));
    printf("%d tests, %d failed\n", tests, failed);
    return failed != 0;
}
