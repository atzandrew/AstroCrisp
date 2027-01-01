/* SPDX-License-Identifier: MIT */
/* The calls of libdispatch that dispatch.m has. In macOS they come from the system */
#pragma once
#include "metal_spi.h"
typedef struct dispatch_object_s *dispatch_semaphore_t, *dispatch_group_t;
typedef struct dispatch_object_s *dispatch_queue_attr_t;
typedef uint64_t dispatch_time_t;
typedef long dispatch_once_t;
#define DISPATCH_TIME_NOW 0ull
#define DISPATCH_TIME_FOREVER (~0ull)
#define DISPATCH_QUEUE_SERIAL ((dispatch_queue_attr_t)0)
#define DISPATCH_QUEUE_CONCURRENT ((dispatch_queue_attr_t)(void *)&_dispatch_queue_attr_concurrent)
extern long _dispatch_queue_attr_concurrent;
dispatch_queue_t dispatch_queue_create(const char *label, dispatch_queue_attr_t a);
dispatch_queue_t dispatch_queue_create_with_target(const char *label, dispatch_queue_attr_t a, dispatch_queue_t target);
void dispatch_set_target_queue(dispatch_queue_t q, dispatch_queue_t target);
dispatch_queue_attr_t dispatch_queue_attr_make_with_qos_class(dispatch_queue_attr_t a, unsigned qos, int relative);
dispatch_queue_t dispatch_get_global_queue(long priority, unsigned long flags);
const char *dispatch_queue_get_label(dispatch_queue_t q);
void dispatch_retain(void *object);
void dispatch_release(void *object);
void dispatch_async(dispatch_queue_t q, dispatch_block_t b);
void dispatch_async_f(dispatch_queue_t q, void *context, dispatch_function_t f);
void dispatch_sync(dispatch_queue_t q, dispatch_block_t b);
void dispatch_sync_f(dispatch_queue_t q, void *context, dispatch_function_t f);
void dispatch_after(dispatch_time_t when, dispatch_queue_t q, dispatch_block_t b);
void dispatch_once(dispatch_once_t *once, dispatch_block_t b);
void dispatch_once_f(dispatch_once_t *once, void *context, dispatch_function_t f);
dispatch_time_t dispatch_time(dispatch_time_t from, int64_t ns);
dispatch_semaphore_t dispatch_semaphore_create(long value);
long dispatch_semaphore_wait(dispatch_semaphore_t s, dispatch_time_t until);
long dispatch_semaphore_signal(dispatch_semaphore_t s);
dispatch_group_t dispatch_group_create(void);
void dispatch_group_enter(dispatch_group_t g);
void dispatch_group_leave(dispatch_group_t g);
void dispatch_group_async(dispatch_group_t g, dispatch_queue_t q, dispatch_block_t b);
void dispatch_group_notify(dispatch_group_t g, dispatch_queue_t q, dispatch_block_t b);
long dispatch_group_wait(dispatch_group_t g, dispatch_time_t until);
extern const dispatch_block_t _dispatch_data_destructor_free, _dispatch_data_destructor_munmap;
#define DISPATCH_DATA_DESTRUCTOR_DEFAULT ((dispatch_block_t)0)
#define DISPATCH_DATA_DESTRUCTOR_FREE _dispatch_data_destructor_free
dispatch_data_t dispatch_data_create(const void *b, size_t n, dispatch_queue_t q, dispatch_block_t destructor);
size_t dispatch_data_get_size(dispatch_data_t d);
dispatch_data_t dispatch_data_create_map(dispatch_data_t d, const void **b, size_t *n);
