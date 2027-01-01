/* A test case, as gen.py writes it and as both the reference (reference.cpp) and the GPU's side (run_cases.c) read it.
 * Little endian, 32-bit words; a blob is its length and its bytes, padded to four. */
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_ITEMS = 64, MAX_ARGS = 64, NO_SLOT = 255 };
enum arg_kind { ARG_BUFFER, ARG_TEXTURE, ARG_SAMPLER, ARG_VARYING, ARG_POSITION, ARG_SYSTEM, ARG_ZERO, ARG_TARGET, ARG_THREADGROUP, ARG_ATTRIBUTE };

struct blob { uint32_t size; const uint8_t *data; };
struct test_case {
    uint32_t stage; /* 0 kernel, 1 fragment, 2 vertex: then 'air' is the function in a wrapper that puts vertex i of instance n on pixel (i, n), and
                     * 'vertex_air' a fragment function that writes what it gets to the targets */
    struct blob name, function, air;
    uint32_t constants;
    struct { uint32_t index; uint8_t value[16]; } constant[128];
    uint32_t buffers;
    struct { uint32_t slot, out; struct blob data; } buffer[MAX_ITEMS];
    uint32_t textures; /* slot NO_SLOT: only in an argument buffer. Rows without gaps, layers one after the other; format 115 RGBA16Float or 113 RGBA16Uint */
    struct { uint32_t slot, kind, width, height, layers, format, out; struct blob data; } texture[MAX_ITEMS];
    uint32_t samplers;
    struct { uint32_t slot, linear, address, normalized; } sampler[MAX_ITEMS];
    uint32_t entries; /* of argument buffers: buffer [i] has at byte 8 * id the address of buffer (0), texture (1) or sampler (2) [item] */
    struct { uint32_t buffer, id, what, item; } entry[MAX_ITEMS];
    uint32_t groups[3], threads[3], imageblock[2], grid[3], simd;
    uint32_t threadgroups;
    struct { uint32_t slot, size; } threadgroup[MAX_ITEMS];
    uint32_t width, height, targets;
    struct { uint32_t index, format; struct blob data; } target[8]; /* 115, 113, 123 RGBA32Uint or 125 RGBA32Float */
    struct blob vertex_air, vertices;
    uint32_t stride;
    /* only for the reference */
    uint32_t args;
    struct { uint32_t kind, a, components, bits; struct blob data, predicate; } arg[MAX_ARGS]; /* an attribute: a = its number, always floats in 'vertices', data = its offset */
    uint32_t results;
    struct { uint32_t target, components, bits; } result[16]; /* in the order of what a fragment function returns. Vertex: target + 256 * number in what it returns */
};

static uint32_t case_word(const uint8_t **p) { uint32_t v; memcpy(&v, *p, 4), *p += 4; return v; }
static struct blob case_blob(const uint8_t **p) {
    struct blob b = {case_word(p), NULL};
    b.data = *p, *p += (b.size + 3u) & ~3u;
    return b;
}
static void case_words(const uint8_t **p, uint32_t *to, int n) { for (int i = 0; i < n; i++) to[i] = case_word(p); }

/* The next case in memory */
static const uint8_t *case_read(const uint8_t *p, struct test_case *t) {
    memset(t, 0, sizeof(*t));
    t->stage = case_word(&p), t->name = case_blob(&p), t->function = case_blob(&p), t->air = case_blob(&p);
    t->constants = case_word(&p);
    for (uint32_t i = 0; i < t->constants; i++) t->constant[i].index = case_word(&p), memcpy(t->constant[i].value, p, 16), p += 16;
    t->buffers = case_word(&p);
    for (uint32_t i = 0; i < t->buffers; i++) case_words(&p, &t->buffer[i].slot, 2), t->buffer[i].data = case_blob(&p);
    t->textures = case_word(&p);
    for (uint32_t i = 0; i < t->textures; i++) case_words(&p, &t->texture[i].slot, 7), t->texture[i].data = case_blob(&p);
    t->samplers = case_word(&p);
    for (uint32_t i = 0; i < t->samplers; i++) case_words(&p, &t->sampler[i].slot, 4);
    t->entries = case_word(&p);
    for (uint32_t i = 0; i < t->entries; i++) case_words(&p, &t->entry[i].buffer, 4);
    case_words(&p, t->groups, 3), case_words(&p, t->threads, 3), case_words(&p, t->imageblock, 2), case_words(&p, t->grid, 3), t->simd = case_word(&p);
    t->threadgroups = case_word(&p);
    for (uint32_t i = 0; i < t->threadgroups; i++) case_words(&p, &t->threadgroup[i].slot, 2);
    t->width = case_word(&p), t->height = case_word(&p), t->targets = case_word(&p);
    for (uint32_t i = 0; i < t->targets; i++) case_words(&p, &t->target[i].index, 2), t->target[i].data = case_blob(&p);
    t->vertex_air = case_blob(&p), t->vertices = case_blob(&p), t->stride = case_word(&p);
    t->args = case_word(&p);
    for (uint32_t i = 0; i < t->args; i++) case_words(&p, &t->arg[i].kind, 4), t->arg[i].data = case_blob(&p), t->arg[i].predicate = case_blob(&p);
    t->results = case_word(&p);
    for (uint32_t i = 0; i < t->results; i++) case_words(&p, &t->result[i].target, 3);
    return p;
}

static uint8_t *case_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END), *size = (size_t)ftell(f), rewind(f);
    uint8_t *p = (uint8_t *)malloc(*size + 1);
    if (fread(p, 1, *size, f) != *size) exit(2);
    fclose(f);
    return p;
}
static void case_out(FILE *f, const void *data, uint32_t size) {
    const uint32_t zero = 0;
    fwrite(&size, 4, 1, f), fwrite(data, 1, size, f), fwrite(&zero, 1, (4 - size % 4) % 4, f);
}
