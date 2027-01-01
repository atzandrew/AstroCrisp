/* SPDX-License-Identifier: MIT */
/* Compiled functions on disk: one file for each request, named by its key. What is in doubt is a miss, and is deleted.
 * Several threads and programs may use one folder at the same time. */
#pragma once
#include "mali_service.h"

struct mali_cache;
/* NULL: no cache. The folder has to belong to this program's user, and nobody else may write into it. It is made, but not what is above it */
struct mali_cache *mali_cache_open(const char *folder, uint64_t most_bytes);
void mali_cache_close(struct mali_cache *c);
/* 'to' is zeroed by the caller. False: a miss */
bool mali_cache_read(struct mali_cache *c, const uint8_t key[32], struct mali_binary *to);
void mali_cache_write(struct mali_cache *c, const uint8_t key[32], const struct mali_binary *b); /* if it fails, there is none */
bool mali_cache_due(struct mali_cache *c);  /* time for the next: at first, and when much has been written */
void mali_cache_trim(struct mali_cache *c); /* slow. The entries that weren't used for the longest time go */
