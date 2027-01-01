/* SPDX-License-Identifier: MIT */
/* What the parts of the Metal plug-in share, in plain C: the device, resources, and the way from an encoder to the kernel. Objective-C is in g57m_objc.h.
 *
 * Lives. An object of Metal's (a texture, a pipeline) holds one reference to its C struct. A command buffer holds references to the structs of all that is bound,
 * used or executed in it, unless it was made with unretained references. So a program may let go of everything after commit.
 *
 * Locks, outermost first: a queue's (struct g57m_queue) > the device's order (commands/submit.c) > memory (resources/memory.c) > tables. Encoding takes none but
 * memory's, for a new block. With any of them held: no reference is given back, no block of the program is called, nothing waits, no Objective-C is called. The
 * waiting threads follow the same rule and never run a program's code.
 *
 * Reuse. Addresses, entries of tables and pieces of slabs are used again when all submissions that had a number at the time they were given back have ended.
 * g57m_given() and g57m_ended() are the two sides of that. */
#pragma once
#include <stdatomic.h>

#include "kernel_access.h"
#include "mali_bindings.h"
#include "mali_texture.h"

struct g57m_commands; struct g57m_order; struct g57m_memory; struct g57m_encoding; struct g57m_pipelines; struct mali_gpu;

struct g57m_device {
    struct g57k *kernel;
    const struct g57_info *info;
    struct g57m_memory *memory;     /* resources/: slabs, addresses, tables, surfaces */
    struct g57m_order *order;       /* commands/: queues, numbers, hazards, the waiting threads */
    struct g57m_encoding *encoding; /* encoders/: stacks, tiler heaps, what the hardware is, frame shaders, built-in kernels */
    struct g57m_pipelines *pipelines; /* pipelines/: the compiler's service, the driver's own kernels */
    void *object;                   /* the device of Metal. Not retained */
};
/* Each part's own half of opening and closing, called in this order and back in the other. False: no memory. 'base': where data begins (0: as is usual) */
bool g57m_memory_open(struct g57m_device *d, uint64_t base);
bool g57m_order_open(struct g57m_device *d);
bool g57m_encoding_open(struct g57m_device *d);
bool g57m_pipelines_open(struct g57m_device *d, const char *cache_folder);
void g57m_pipelines_close(struct g57m_device *d);
void g57m_encoding_close(struct g57m_device *d);
void g57m_order_close(struct g57m_device *d); /* all has ended already: a queue keeps its device */
void g57m_memory_close(struct g57m_device *d);

/* ---- things with references ---- */

struct g57m_object {
    _Atomic uint32_t references;
    void (*gone)(struct g57m_object *o); /* on any thread, without a lock */
};
static inline void g57m_object_init(struct g57m_object *o, void (*gone)(struct g57m_object *)) { atomic_init(&o->references, 1), o->gone = gone; }
static inline void *g57m_keep(void *object) {
    struct g57m_object *const o = object;
    if (o) atomic_fetch_add_explicit(&o->references, 1, memory_order_relaxed);
    return object;
}
static inline void g57m_drop(void *object) {
    struct g57m_object *const o = object;
    if (o && atomic_fetch_sub_explicit(&o->references, 1, memory_order_acq_rel) == 1) o->gone(o);
}

/* ---- memory (resources/memory.c) ---- */

enum g57m_place {
    G57M_JOBS,       /* the GPU writes, the CPU too, without its caches: jobs, and small blocks that helpers fill in */
    G57M_TABLES,     /* the GPU only reads: descriptors, registers, constants */
    G57M_CODE,
    G57M_LOCAL,      /* no CPU: stacks and threadgroup memory. Never across a border of 4 GB */
    G57M_SHARED,     /* cached by the CPU */
    G57M_COMBINED,   /* write-combined */
    G57M_PRIVATE,    /* write-combined as well, but Metal says that the CPU has no address for it. Only large pieces really have none ('cpu' is NULL then) */
    G57M_PLACES
};
struct g57m_piece {
    uint64_t gpu, offset, bytes; /* 'offset' in the kernel's memory object 'handle' */
    void *cpu;
    uint32_t handle;
    enum g57m_place place;
    void *slab;                  /* memory.c's */
};
/* Zeroed, except G57M_LOCAL, which the CPU can't reach: a used piece has what was in it. A power of two up to 4 GB for 'align'. False: no memory */
bool g57m_take(struct g57m_device *d, enum g57m_place place, uint64_t bytes, uint64_t align, struct g57m_piece *to);
void g57m_give(struct g57m_device *d, const struct g57m_piece *p);     /* used again once everything that has a number now has ended */
void g57m_give_now(struct g57m_device *d, const struct g57m_piece *p); /* the caller knows that the GPU is done with it */

/* Only addresses, for g57k_heap. At most 4 GB, and never across a border of it */
bool g57m_take_addresses(struct g57m_device *d, uint64_t bytes, uint64_t align, uint64_t *to);
void g57m_give_addresses(struct g57m_device *d, uint64_t from, uint64_t bytes); /* as g57m_give */

/* What a mali_pool takes from: blocks of 64 KB or more, which live as long as the command buffer. 'context' of the pool is a struct g57m_blocks */
struct g57m_blocks {
    struct g57m_device *device;
    enum g57m_place place;
    struct g57m_block *first;
    struct mali_pool pool; /* takes from these blocks: one for all encoders of a command buffer, which come one after the other. It points back here, so this never moves */
};
void g57m_blocks_open(struct g57m_blocks *b, struct g57m_device *d, enum g57m_place place); /* resources/. Takes no memory yet */
struct mali_ptr g57m_blocks_more(void *context, uint32_t size, uint32_t *got); /* not zeroed */
void g57m_blocks_give_now(struct g57m_blocks *b);

/* ---- resources (resources/) ---- */

/* What has to be known to put units in order. Only commands/submit.c reads or writes it, under the order's lock */
struct g57m_hazard {
    uint64_t writer, reader[4];     /* serial numbers, see g57m_given(); the last one that wrote, and the last readers of up to four queues */
    uint32_t writer_queue, reader_queue[4];
    uint64_t scratch[2];            /* while one command buffer is sent */
};
/* A buffer, a texture, a heap, a surface. A view, a buffer's texture and what lies in a tracked heap have a struct of their own, whose root is the other's */
struct g57m_resource {
    struct g57m_object object;
    struct g57m_device *device;
    struct g57m_resource *root;     /* counts for order. Itself if it is one. Kept */
    struct g57m_hazard hazard;      /* of a root */
    uint64_t gpu, bytes;
    void *cpu;                      /* NULL: none, or none that Metal may tell */
    uint32_t handle;                /* of the kernel's memory object */
    uint64_t offset;                /* in it */
    uint32_t surface;               /* IOSurfaceID, or 0. Then 'handle' also goes into the list of surfaces */
    bool tracked, cached, writable; /* hazards are ours; the CPU caches it, so it needs ranges; the GPU may write it */
};
struct g57m_texture {
    struct g57m_resource resource;
    struct mali_texture layout, stencil;   /* the whole texture that it shows, and its plane for a stencil (format 0: none) */
    uint64_t pixels, stencil_pixels;       /* addresses for both */
    struct mali_view view;
    uint32_t handle;                       /* in the table: to sample. +1 + level: to write */
    uint32_t metal;                        /* MTLPixelFormat */
    bool memoryless, writes;               /* has no memory; has entries to write */
};
struct g57m_sampler { struct g57m_object object; struct g57m_device *device; uint32_t handle; struct mali_sampler sampler; };
struct g57m_sampler *g57m_sampler_make(struct g57m_device *d, const struct mali_sampler *s); /* with a reference. NULL: no memory, or the table is full */
/* A handle for the sampler with other limits for the level, which the device keeps. 0: the table is full */
uint32_t g57m_sampler_clamped(struct g57m_sampler *s, float lod_min, float lod_max);
/* Buffers, textures and heaps of a residency set as they were at its last commit. Never changes: a commit makes a new one */
struct g57m_list { struct g57m_object object; uint32_t count; struct g57m_resource *resource[]; };

/* The table of tables for every job */
const struct mali_tables *g57m_tables(struct g57m_device *d);
/* For copies and passes inside the plug-in: a view that only lives in this command buffer. The parts come from 'descriptors'; the entries go back with
 * g57m_give_entries(). 'writes' as in mali_view_describe. 0: no memory */
uint32_t g57m_take_entries(struct g57m_device *d, const struct mali_texture *t, const struct mali_view *v, bool writes, uint64_t pixels, struct mali_pool *descriptors);
void g57m_give_entries(struct g57m_device *d, uint32_t handle, uint32_t entries); /* after the next of g57m_give()'s kind */

/* ---- from encoders to the kernel (commands/submit.c) ---- */

struct g57m_use {
    struct g57m_resource *resource;
    uint32_t access;        /* enum g57_access, as bits */
    bool residency;         /* from a residency set or a heap: for caches and surfaces, never for order */
    uint64_t offset, bytes; /* from the resource's beginning; of what is cached. 0 bytes: all from there on */
};
/* The newest unit that updated it. Only submit.c looks inside, under the order's lock */
struct g57m_fence { struct g57m_object object; uint64_t serial; uint32_t queue, item; };
struct g57m_fence_use { struct g57m_fence *fence; bool update; };

/* One render pass (or a part of one), or one chain of compute jobs */
struct g57m_unit {
    struct g57_item item;   /* kind, heap and chains. 'flags' and 'after' are submit.c's */
    const struct g57m_use *use;
    const struct g57m_fence_use *fence;
    uint32_t uses, fences;
    uint32_t encoder;       /* which one of the command buffer, for messages about errors */
    bool after_last;        /* waits for the unit before it in this command buffer, whatever it uses: parts of a pass */
};
/* A command buffer's C side. One thread at a time, as Metal demands */
struct g57m_queue;
struct g57m_commands *g57m_commands_make(struct g57m_queue *q, bool retains);
struct g57m_device *g57m_commands_device(struct g57m_commands *c);
bool g57m_commands_retains(struct g57m_commands *c);
enum g57_priority g57m_commands_priority(struct g57m_commands *c); /* of its queue. It does not change any more once somebody has asked */
/* The pools' blocks of this command buffer. They go back when it has ended */
struct g57m_blocks *g57m_commands_blocks(struct g57m_commands *c, enum g57m_place place);
/* Keeps an object until it has ended, whether the command buffer retains or not: for our own (stacks, heaps, pieces) */
bool g57m_commands_keep(struct g57m_commands *c, void *object);
/* Keeps one that the program has bound: nothing happens with unretained references. Twice the same is cheap */
bool g57m_commands_bind(struct g57m_commands *c, void *object);
void g57m_commands_give(struct g57m_commands *c, const struct g57m_piece *p);               /* when it has ended */
void g57m_commands_give_entries(struct g57m_commands *c, uint32_t handle, uint32_t entries); /* the same */
/* In the order of the encoders. The lists are copied. False: no memory, and the command buffer has failed */
bool g57m_add_unit(struct g57m_commands *c, const struct g57m_unit *u);
struct g57m_event;
bool g57m_add_event(struct g57m_commands *c, struct g57m_event *e, uint64_t value, bool signal);
bool g57m_add_residency(struct g57m_commands *c, struct g57m_list *set); /* for all units of it */
/* Something went wrong while encoding. Nothing of it runs, but its waits and signals take their turn. The first one counts */
enum g57m_error { G57M_NO_ERROR, G57M_NO_MEMORY, G57M_INVALID, G57M_UNSUPPORTED };
void g57m_commands_fail(struct g57m_commands *c, enum g57m_error error, const char *why);

/* Serial numbers count all submissions of a device in the order in which they get their numbers, held back or not. Lock-free */
uint64_t g57m_given(struct g57m_device *d); /* the newest */
uint64_t g57m_ended(struct g57m_device *d); /* all up to this one have ended */

/* ---- what encoders need from each other (encoders/) ---- */

const struct mali_gpu *g57m_gpu(struct g57m_device *d);
/* At least 'bytes' a thread. Kept by the caller */
struct g57m_stacks { struct g57m_object object; struct g57m_device *device; struct g57m_piece piece; uint32_t bytes; };
struct g57m_stacks *g57m_stacks(struct g57m_device *d, uint32_t bytes);

/* ---- pipelines (pipelines/) ---- */
/* The structs need Mesa's headers: g57m_pipeline.h */
