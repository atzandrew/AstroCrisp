/* SPDX-License-Identifier: MIT */
/* What the tests that draw have in common: the device, its tables, textures, files, and running a pass */
#pragma once
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "panfrost.h"

#include "compiler/glsl_types.h"
#include "compiler/shader_enums.h"
#include "genxml/gen_macros.h"
#include "pan_tiling.h"
#include "util/blend.h"
#include "util/format/u_format.h"

enum { TEXTURES = 4096, SAMPLERS = 64 };
static struct mali_gpu gpu;
static unsigned plain_flags = 0, code_flags = MEMORY_CODE, local_flags = MEMORY_GPU_ONLY;
static struct mali_pool pool = {gpu_block, &plain_flags}, code = {gpu_block, &code_flags}, local = {gpu_block, &local_flags};
static struct mali_frame_shaders frame = {PTHREAD_MUTEX_INITIALIZER, &code, &pool};
static struct mali_tables tables;
static struct memory heap;
static bool dry; /* no GPU: the jobs are only checked */
static int bad;

#define DIE(...) do { printf("  WRONG  "), printf(__VA_ARGS__), putchar('\n'), exit(1); } while (0)
static void need(bool there, int line) { if (!there) DIE("no memory, line %d", line); }
#define NEED(x) need(x, __LINE__)

static void screen_open(void) {
    dry = getenv("NO_GPU") != NULL;
    if (!gpu_open(&gpu)) DIE("no GPU");
    NEED(mali_tables_make(&tables, &pool, gpu_memory(32 * TEXTURES, 0).at, TEXTURES, gpu_memory(32 * SAMPLERS, 0).at, SAMPLERS));
    NEED((heap = gpu_memory(64 << 20, MEMORY_GROWS)).at.gpu);
}

static struct mali_source source(const char *folder, const char *name) {
    char path[600];
    snprintf(path, sizeof(path), "%s/%s.air", folder, name);
    FILE *f = fopen(path, "rb");
    if (!f) DIE("no %s", path);
    fseek(f, 0, SEEK_END);
    struct mali_source s = {.size = (size_t)ftell(f), .name = name};
    rewind(f);
    void *p = malloc(s.size);
    if (fread(p, 1, s.size, f) != s.size) DIE("%s", path);
    return fclose(f), s.air = p, s;
}

/* A texture with the memory it is in, and its place in the device's table */
struct picture { struct mali_texture texture; struct mali_place level[16]; struct memory memory; uint32_t handle; };
static uint32_t next_entry = MALI_EMPTY_TEXTURES;
static struct picture picture_make(enum pipe_format format, unsigned w, unsigned h, unsigned samples, bool tiled) {
    struct picture p = {.texture = {.format = format, .dimension = MALI_TEXTURE_DIMENSION_2D, .tiled = tiled, .width = w, .height = h, .depth = 1, .layers = 1, .levels = 1, .samples = samples}};
    NEED((p.memory = gpu_memory(mali_texture_layout(&p.texture, p.level), 0)).at.gpu);
    NEED(p.handle = mali_texture_describe(&tables, &pool, &p.texture, p.memory.at.gpu, next_entry));
    return next_entry += 2, p;
}
/* One sample of all pixels, to or from rows without gaps */
static void picture_move(const struct picture *p, void *pixels, unsigned sample, bool write) {
    const unsigned w = p->texture.width, h = p->texture.height, each = util_format_get_blocksize(p->texture.format), row = p->level[0].row_bytes;
    uint8_t *at = (uint8_t *)p->memory.at.cpu + sample * (p->level[0].layer_bytes / p->texture.samples);
    if (p->texture.tiled && write) pan_store_tiled_image(at, pixels, 0, 0, w, h, row, w * each, p->texture.format, PAN_INTERLEAVE_NONE);
    else if (p->texture.tiled) pan_load_tiled_image(pixels, at, 0, 0, w, h, w * each, row, p->texture.format, PAN_INTERLEAVE_NONE);
    else for (unsigned y = 0; y < h; y++) write ? memcpy(at + y * row, (uint8_t *)pixels + y * w * each, w * each) : memcpy((uint8_t *)pixels + y * w * each, at + y * row, w * each);
}
static struct mali_target target_of(const struct picture *p) { return (struct mali_target){.texture = p->texture, .pixels = p->memory.at.gpu, .store = true}; }

static struct mali_chain chain;
static struct mali_pass pass;
static void pass_start(const struct mali_pass *p) {
    chain = (struct mali_chain){.gpu = &gpu, .pool = &pool, .local = &local, .frame = &frame};
    pass = *p, pass.heap = heap.at.gpu, pass.heap_size = heap.size;
    NEED(mali_pass_begin(&chain, &pass));
}
/* NULL if it went well. Without a GPU that only says that the jobs look right */
static const char *pass_run(void) {
    const uint64_t pixels = mali_pass_end(&chain, &pass);
    NEED(pixels);
    for (int i = 0; i < 2; i++) {
        const uint64_t at = i ? pixels : chain.first;
        if (!at) continue;
        static char text[200];
        const bool ended = gpu_run(at, i, 5000);
        const char *fault = dry ? NULL : gpu_fault(at);
        if (ended && !fault) continue;
        snprintf(text, sizeof(text), "the %s: %s", i ? "pixels" : "draws", fault ? fault : "did not end");
        return text;
    }
    return NULL;
}
static struct mali_ptr copied(const void *data, unsigned size) {
    const struct mali_ptr at = mali_take(&pool, size, 64);
    NEED(at.gpu);
    return memcpy(at.cpu, data, size), at;
}
static void set_buffer(uint32_t *words, unsigned slot, uint64_t address) { memcpy(&words[MALI_WORD_BUFFER + 2 * slot], &address, 8); }
/* The samplers that a function has in itself */
static uint32_t next_sampler = 1;
static void own_samplers(const struct mali_function *f, uint32_t *words) {
    for (unsigned i = 0; i < f->air.inline_sampler_count; i++) {
        const struct mali_sampler s = mali_sampler_inline(f->air.inline_sampler_bits[i]);
        NEED(words[MALI_WORD_SAMPLER + MF_AIR_INLINE_SAMPLER_BASE + i] = mali_sampler_describe(&tables, &s, next_sampler++ % SAMPLERS));
    }
}
static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}
