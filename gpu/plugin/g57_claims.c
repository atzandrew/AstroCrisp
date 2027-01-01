/* SPDX-License-Identifier: MIT */
/* What the GPU can do, see g57_claims.h. A line only becomes G57_YES when its test has passed on the phone */
#include "g57_claims.h"

#include "g57_calls.h"

/* What Apple's Metal Feature Set Tables ask for: October 2023 for Common1 and Apple2, August 2018 for Apple1. A test is named as in g57_flags.def */
#define C G57_COMMON1
#define A G57_APPLE1
#define B G57_APPLE2 /* and all of Apple1's */
const struct g57_need g57_needs[] = {
    {"wide colour formats", "metal:formats", G57_LATER, C | A},
    {"16-bit depth", "metal:features", G57_YES, C | A},
    {"textures in buffers", "metal:passes", G57_YES, C | A},
    {"views of the stencil", "metal:features", G57_YES, C | A},
    {"anisotropy up to 16", "metal:features", G57_YES, C | A},
    {"limits for a sampler's level", "metal:features", G57_YES, C | A},
    {"coordinates with 16 bits", "metal:features", G57_YES, C | A},
    {"two colours of one fragment in a blend", "metal:dual_source", G57_YES, C | A},
    {"copies of textures with 4 samples", "metal:passes", G57_YES, C | A},
    {"own places for the samples", "", G57_LATER, C | A},
    {"what to store, said at the end of a pass", "metal:passes", G57_YES, C | A},
    {"heaps", "metal:hazards", G57_YES, C | A},
    {"function constants", "metal:features", G57_YES, C | A},
    {"extract, insert and reverse bits", "metal:features", G57_YES, C | A},
    {"a barrier for 16 threads", "metal:features", G57_YES, C | A},
    {"values that are uniform", "metal:features", G57_YES, C | A},
    {"argument buffers", "native_questions", G57_YES, C | A},
    {"files read by the GPU's own queue", "metal:files", G57_YES, C | A},
    {"blending in the shader", "native_states", G57_YES, A},
    {"depth and stencil in two textures", "native_states", G57_YES, A},
    {"ETC2 and EAC", "metal:blocks", G57_YES, A},
    {"targets without memory", "metal:passes", G57_YES, A},
    {"PVRTC", "", G57_NO, A}, /* not in the chip; to be unpacked by the driver in step 5 */
    {"ASTC", "metal:blocks", G57_YES, B},
    {"swizzled views", "metal:features", G57_YES, B},
    {"heaps with places that the program chooses", "metal:heaps", G57_YES, B},
    {"bias and gradient for a depth comparison", "metal:features", G57_YES, B},
    {"depth and stencil that the CPU can read", "metal:passes", G57_YES, B},
};
#undef C
#undef A
#undef B
const unsigned g57_need_count = sizeof(g57_needs) / sizeof(*g57_needs);

/* The others ask for what is not there at all:
 * Apple3 and Common2: tessellation and indirect command buffers. Common3 and Apple4: those, and raster order groups. Mac1 and Mac2: BC4 to BC7.
 * Metal3: mesh shaders, ray tracing, function pointers. Metal4: what Apple7 has */
bool g57_family(long family) {
    unsigned asks;
    switch (family) {
    case 1001: asks = G57_APPLE1; break;
    case 1002: asks = G57_APPLE1 | G57_APPLE2; break;
    case 3001: asks = G57_COMMON1; break;
    default: return false;
    }
    for (unsigned i = 0; i < g57_need_count; i++) if (g57_needs[i].families & asks && g57_needs[i].state != G57_YES) return false;
    return true;
}

struct g57_limits g57_limits(const struct g57_info *info) {
    const uint32_t align = G57_LINEAR_ALIGN;
    return (struct g57_limits){
        .target_bits = 8 * 128, .targets = 8,
        /* A program's inline samplers have places of their own behind the 16 */
        .vertex_attributes = 31, .vertex_buffers = 31, .vertex_textures = 128, .vertex_samplers = 16, .vertex_bytes = 4096,
        .varyings = 31, .varying_channels = 124,
        .fragment_buffers = 31, .fragment_textures = 128, .fragment_samplers = 16, .fragment_bytes = 4096,
        .compute_buffers = 31, .compute_textures = 128, .compute_samplers = 16, .compute_bytes = 4096, .compute_attributes = 31,
        .group_pieces = 31, .group_threads = G57_GROUP_THREADS, .group_memory = G57_GROUP_MEMORY, .group_memory_align = 16,
        .line_width = 1, .point_size = 511,
        .counter_offset = 262136, /* as of Apple's larger GPUs: it is an address for us */
        .constant_align = 16,     /* what a register needs. 0 would say: no alignment known */
        .no_copy_align = G57_PAGE, .buffer = info->largest_memory,
        /* The chip has 65,536 and 4,095 layers; Metal's programs are told what Apple's own GPUs had */
        .width_1d = 16384, .width_2d = 16384, .height_2d = 16384, .cube = 16384, .width_3d = 2048, .height_3d = 2048, .depth_3d = 2048, .layers = 2048,
        .texture_buffer = 1u << 28,
        .linear_align = align, .surface_align = align, .surface_read_align = align, .device_linear_align = align, .device_linear_read_align = align,
        .function_constants = 65536, .constant_buffers = 31,
        /* Addresses and handles in memory: bounded by the table of a million textures, and that of the samplers */
        .argument_buffers = 500000, .argument_textures = 500000, .argument_samplers = 1024, .device_samplers = 1024,
        .fences = 32768, .viewports = 1, .amplification_factor = 1, .amplification = 1,
        .io_commands = 8, /* of Metal's own reader of files */
        /* Not offered, so 0: tiles, tessellation, arrays of linear textures, own places for samples, predicates, ray tracing */
    };
}

bool g57_sample_positions(unsigned samples, float (*xy)[2]) {
    static const float one[1][2] = {{.5f, .5f}}, four[4][2] = {{.375f, .125f}, {.875f, .375f}, {.125f, .625f}, {.625f, .875f}}; /* as the hardware's rotated grid */
    if (samples != 1 && samples != 4) return false;
    for (unsigned i = 0; i < samples; i++) xy[i][0] = (samples == 1 ? one : four)[i][0], xy[i][1] = (samples == 1 ? one : four)[i][1];
    return true;
}
