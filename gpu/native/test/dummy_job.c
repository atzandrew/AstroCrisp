/* SPDX-License-Identifier: MIT */
/* Writes kext/g57/g57_dummy.hpp: the job that the kernel driver runs after each start of the GPU (erratum TTRX-3485). One fragment job over 128 tiles,
 * whose only target takes no pixels: no shader, no triangles, nothing stored. Made with Mesa's packers, then looked at by the job check.
 *
 * Like build.sh in the container of ../build.sh: dummy_job.c with ../../job-check/job_check.c and Mesa's libraries, and the header is what it prints */
#include <stdio.h>
#include <string.h>

#include "genxml/gen_macros.h"
#include "job_check.h"
#include "pan_desc.h"
#include "pan_fb.h"
#include "pan_samples.h"

enum { WIDTH = 256, HEIGHT = 128, TILE = 16, JOB = 0, FRAME = 128, TARGET = FRAME + 128, POSITIONS = TARGET + 64, SIZE = POSITIONS + 256 };

static void make(uint8_t *m, uint64_t gpu) {
    memset(m, 0, SIZE);
    struct pan_fb_layout fb = {.width_px = WIDTH, .height_px = HEIGHT, .sample_count = 1, .rt_count = 1, .tile_rt_budget_B = 16384, .tile_z_budget_B = 16384};
    fb.render_area_px = fb.tiling_area_px = pan_fb_bbox_from_xywh(0, 0, WIDTH, HEIGHT);
    GENX(pan_select_fb_tile_size)(&fb);
    fb.tile_size_px = TILE * TILE; /* the smallest that a bound can count, so that there are many */
    const struct pan_fb_load load = {0};
    const struct pan_fb_store store = {0};
    const struct pan_tls_info tls = {0};
    const struct pan_tiler_context tiler = {0};
    const struct pan_fb_desc_info info = {.fb = &fb, .load = &load, .store = &store, .provoking_vertex_first = true, .tls = &tls, .tiler_ctx = &tiler,
                                          .sample_pos_array_pointer = gpu + POSITIONS};
    const struct pan_fb_descs out = {.fbd = (void *)(m + FRAME), .rts = (void *)(m + TARGET)};
    const uint64_t frame = (gpu + FRAME) | GENX(pan_emit_fb_desc)(&info, &out);
    pan_section_pack(m + JOB, FRAGMENT_JOB, HEADER, h) { h.type = MALI_JOB_TYPE_FRAGMENT, h.index = 1; }
    pan_section_pack(m + JOB, FRAGMENT_JOB, PAYLOAD, p) { p.bound_max_x = WIDTH / TILE - 1, p.bound_max_y = HEIGHT / TILE - 1, p.framebuffer = frame; }
    static uint8_t positions[4096];
    if (pan_sample_positions_buffer_size() <= sizeof(positions)) pan_upload_sample_positions(positions);
    memcpy(m + POSITIONS, positions + pan_sample_positions_offset(MALI_SAMPLE_PATTERN_SINGLE_SAMPLED), SIZE - POSITIONS);
}

int main(void) {
    static _Alignas(128) uint32_t a[SIZE / 4], b[SIZE / 4], c[SIZE / 4];
    const uint64_t one = 0x10000000, two = 0x7654321000, three = 0x123456789a80;
    make((uint8_t *)a, one), make((uint8_t *)b, two), make((uint8_t *)c, three);
    const struct job_gpu gpu = {.threads = 1024, .group_threads = 512, .cores = 19};
    const struct job_memory memory = {.gpu = two, .size = SIZE, .cpu = (const uint8_t *)b};
    struct job_counts counts;
    char why[256];
    if (!job_check(&gpu, &memory, 1, two, true, &counts, why, sizeof(why))) return fprintf(stderr, "the job check: %s\n", why), 1;
    if (counts.jobs != 1 || counts.fragment != 1) return fprintf(stderr, "%u jobs\n", counts.jobs), 1;
    /* It has to be empty: nothing that runs, and nothing that is written */
    pan_section_unpack((struct mali_framebuffer_packed *)((uint8_t *)b + FRAME), FRAMEBUFFER, PARAMETERS, p);
    pan_cast_and_unpack((struct mali_render_target_packed *)((uint8_t *)b + TARGET), RGB_RENDER_TARGET, t);
    if (p.pre_frame_0 || p.pre_frame_1 || p.post_frame || p.frame_shader_dcds || p.tiler || p.z_write_enable || p.s_write_enable || p.crc_write_enable || p.has_zs_crc_extension ||
        p.render_target_count != 1 || p.effective_tile_size != TILE * TILE || t.write_enable || t.writeback_buffer.base)
        return fprintf(stderr, "it does more than nothing\n"), 1;

    /* The words with an address are those that change with it */
    uint64_t moved[8];
    unsigned at[8], n = 0;
    for (unsigned i = 0; i < SIZE / 4; i += 2) {
        uint64_t x, y, z;
        memcpy(&x, a + i, 8), memcpy(&y, b + i, 8), memcpy(&z, c + i, 8);
        if (x == y && y == z) continue;
        if (n == 8 || x - one != y - two || x - one != z - three) return fprintf(stderr, "word %u is no plain address\n", i), 1;
        at[n] = i, moved[n++] = x - one;
    }
    printf("// SPDX-License-Identifier: MIT\n"
           "/* Made by gpu/native/test/dummy_job.c with the packers of Mesa's src/panfrost (MIT): do not edit.\n *\n"
           " * The first job after each start of the GPU (erratum TTRX-3485): a fragment job over %u tiles of %u x %u pixels that runs no shader and writes nothing. It\n"
           " * has to run without progress in its header (CONFIG bit 15), or it would count as done the next time. */\n#pragma once\n#include <stdint.h>\n\nnamespace astro::g57 {\n\n",
           WIDTH / TILE * HEIGHT / TILE, TILE, TILE);
    unsigned words = SIZE / 4;
    printf("inline constexpr uint32_t kDummyBytes = %u;\n\n/* To zeroed memory of the GPU at `gpu`, a multiple of 128. That is also the chain's address */\n", SIZE);
    printf("inline void write_dummy(volatile uint32_t *to, uint64_t gpu) noexcept {\n"
           "    constexpr struct { uint16_t word; uint32_t value; } kWords[] = {\n        ");
    unsigned k = 0;
    for (unsigned i = 0; i < words; i++) {
        bool address = false;
        for (unsigned j = 0; j < n; j++) address |= i / 2 * 2 == at[j];
        if (address || !a[i]) continue;
        printf("%s{%u, %#xu}", !k ? "" : k % 8 ? ", " : ",\n        ", i, a[i]), k++;
    }
    printf("};\n    constexpr struct { uint16_t word; uint16_t offset; } kAddresses[] = {");
    for (unsigned j = 0; j < n; j++) printf("%s{%u, %llu}", j ? ", " : "", at[j], (unsigned long long)moved[j]);
    printf("};\n"
           "    for (uint32_t i = 0u; i < kDummyBytes / 4u; ++i)\n        to[i] = 0u;\n"
           "    for (const auto &w : kWords)\n        to[w.word] = w.value;\n"
           "    for (const auto &w : kAddresses) {\n        to[w.word] = uint32_t(gpu + w.offset);\n        to[w.word + 1u] = uint32_t((gpu + w.offset) >> 32);\n    }\n}\n\n"
           "} // namespace astro::g57\n");
    /* For whoever checks the header */
    FILE *const f = fopen("/w/g57/model/dummy.bin", "wb");
    if (f) fwrite(b, 1, SIZE, f), fclose(f);
    return 0;
}
