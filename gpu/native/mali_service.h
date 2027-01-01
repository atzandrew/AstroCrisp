/* SPDX-License-Identifier: MIT */
/* Compiling in the background, each thing once, with a cache on disk (mali_cache.c). Knows no Metal: what it gets is AIR and numbers, so it could run in a
 * process of its own. */
#pragma once
#include "mali_compile.h"

/* All of it may be gone when the call returns: what has to stay is copied */
struct mali_request {
    struct mali_source vertex, fragment, kernel; /* not there: air is NULL */
    const struct mali_source *linked[3];         /* functions that each of them calls */
    unsigned linked_count[3];
    struct mali_fixed fixed;                     /* for drawing */
    uint32_t vertex_buffers;
    struct mf_air_varyings stage_input;          /* of a kernel with a stage input descriptor */
    uint16_t max_threads, required[3];           /* of a group, as function or descriptor say it. 0: they don't */
};
/* The result, for everybody who asked. Never changes */
struct mali_binary {
    struct mali_function function[2]; /* vertex and fragment; or the kernel, and the same for large groups (combined) */
    unsigned functions;
    uint16_t max_threads;             /* in a group of this kernel */
    uint16_t plain_threads;           /* groups up to this size run function[0], larger ones function[1]. Without that one it is max_threads */
    uint32_t references;
};
void mali_binary_release(struct mali_binary *b);

struct mali_service;
/* 'folder': for the cache, or NULL. 'build': of the driver, so that no other build's entries are ever used */
struct mali_service *mali_service_make(const char *folder, const uint8_t build[32]);
void mali_service_free(struct mali_service *s); /* waits for what is under way */
/* Binary with a reference, or NULL and the reason */
typedef void mali_service_done(void *user, struct mali_binary *result, const char *error);
void mali_service_start(struct mali_service *s, const struct mali_request *q, mali_service_done *done, void *user); /* 'done' comes from a thread of the service */
struct mali_binary *mali_service_wait(struct mali_service *s, const struct mali_request *q, char *error, size_t size); /* not from a thread of the service */
struct mali_service_counts { uint64_t asked, compiled, joined, from_disk, refused; };
void mali_service_counted(struct mali_service *s, struct mali_service_counts *to);
