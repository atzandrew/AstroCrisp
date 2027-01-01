/* SPDX-License-Identifier: MIT */
/* What the driver says that the GPU can do: families, limits and single answers, without anything of Metal's, so that a test on any computer reads the same table
 * as the device. Yes or no by name is in g57_flags.def; what is done with a format is in gpu/native/mali_formats.c.
 *
 * The answers depend on the GPU alone. They never look at who asks. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

struct g57_info;

/* MTLGPUFamily. True if every line of the table that the family needs is shown */
bool g57_family(long family);

enum g57_state { G57_NO, G57_LATER /* not before its test has passed on the phone */, G57_YES };
enum { G57_COMMON1 = 1, G57_APPLE1 = 2, G57_APPLE2 = 4 }; /* the families that are within reach */
struct g57_need { const char *what, *test; uint8_t state, families; };
extern const struct g57_need g57_needs[];
extern const unsigned g57_need_count;

/* In the order in which Metal keeps them: the device writes them over what Metal assumes */
struct g57_limits {
    uint32_t target_bits, linear_array_align, linear_array_slice;
    uint32_t tile_buffers, tile_textures, tile_samplers, tile_bytes, tile_pixels;
    uint32_t targets, vertex_attributes, vertex_buffers, vertex_textures, vertex_samplers, vertex_bytes, varyings;
    uint32_t fragment_buffers, fragment_textures, fragment_samplers, fragment_bytes;
    uint32_t compute_buffers, compute_textures, compute_samplers, compute_bytes, group_pieces, group_threads, group_memory;
    float line_width, point_size;
    uint32_t counter_offset, unused, constant_align, no_copy_align;
    uint32_t width_1d, width_2d, height_2d, width_3d, height_3d, depth_3d, cube, layers;
    uint32_t linear_align, surface_align, surface_read_align, device_linear_align, device_linear_read_align;
    uint32_t function_constants, group_memory_align, varying_channels, tessellation;
    uint32_t argument_buffers, argument_textures, argument_samplers, device_samplers;
    uint32_t fences, viewports, sample_positions, amplification_factor, amplification;
    uint32_t texture_buffer, compute_attributes, io_commands, predicates, acceleration_levels, constant_buffers;
    uint64_t buffer;
};
struct g57_limits g57_limits(const struct g57_info *info);

/* Where the samples of a pixel lie if the program doesn't say. False: not that many */
bool g57_sample_positions(unsigned samples, float (*xy)[2]);

enum {
    G57_SIMD = 16,               /* threads that run together */
    G57_GROUP_THREADS = 1024,    /* in all, and each way. The hardware has 512: above that two of them run as one (pipelines/) */
    G57_GROUP_MEMORY = 32768,
    G57_LINEAR_ALIGN = 64,       /* of rows and of the beginning, for textures in buffers and surfaces */
    G57_FLOATS = 2 | 4 | 32,     /* MTLFPConfig, for 16 and 32 bits: infinity and NaN, rounding to the nearest, fused multiply-add. Subnormals are not promised */
};
