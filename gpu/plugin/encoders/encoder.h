/* SPDX-License-Identifier: MIT */
/* What all encoders have in common, in plain C: a recorder with its pools and stacks, what its jobs use, and its units on their way to commands/submit.c.
 *
 * An encoder gives one unit, or several in a row, each after the one before. The next one begins when the recorder is full, when a pass has to go on in another
 * part, or where copies change between kernels and passes. What an encoder uses counts for all units that follow: too much is right, too little is not. */
#pragma once
#include <pthread.h>

#include "g57m_pipeline.h"
#include "mali_recorder.h"

/* One for each resource and kind, however often it is named. Open addressing, a power of two */
struct g57e_uses { struct g57m_use *use; uint32_t *place, count, room, places; };

struct g57e_encoder {
    struct g57m_device *device;
    struct g57m_commands *commands;
    uint32_t number;                 /* in the command buffer, for messages */
    struct mali_recorder recorder;
    struct mali_pass *pass;          /* between g57e_pass and g57e_pass_end; otherwise kernels are recorded */
    struct g57e_uses uses;
    struct g57m_fence_use *fence;    /* waits that no unit has yet, and all updates */
    uint32_t fences, fence_room;
    uint32_t units;                  /* given so far */
    bool last;                       /* the next unit is the last one and takes the updates of fences; otherwise g57e_end gives another one for them */
    bool concurrent, failed;         /* 'failed': the command buffer knows it already. Nothing is recorded any more */
    bool (*next)(struct g57e_encoder *e); /* how the next part of a pass begins; NULL: it can't be cut */
};

/* Takes the number from the command buffer's 'encoders'. 'concurrent': dispatches only wait at barriers */
void g57e_begin(struct g57e_encoder *e, struct g57m_commands *c, uint32_t number, bool concurrent);
/* False: it has failed, and nothing may be recorded */
static inline bool g57e_good(const struct g57e_encoder *e) { return !e->failed; }
/* The command buffer fails, and the encoder swallows the rest */
void g57e_fail(struct g57e_encoder *e, enum g57m_error error, const char *why);

/* Before a job whose functions need 'bytes' of stack for a thread. The chain goes on with larger ones */
bool g57e_stack(struct g57e_encoder *e, uint32_t bytes);
/* The jobs so far become a unit, and the recorder is empty again: after 'recorder.full', which says that there are no numbers left, and where the program wants the
 * pixels of what it has drawn. Within a pass: its next part */
bool g57e_next(struct g57e_encoder *e);

/* A dispatch, in the next unit if this one is full. What it uses has to be named before. The words are the caller's: buffers, textures, samplers */
bool g57e_dispatch(struct g57e_encoder *e, const struct g57m_compute_pipeline *p, struct mali_compute *d);
/* All later dispatches wait for all up to now. Nothing to do in an encoder that isn't concurrent */
void g57e_barrier(struct g57e_encoder *e);

/* Nil is allowed everywhere. 'bytes' 0: from 'offset' to the end. 'residency': see struct g57m_use */
void g57e_use(struct g57e_encoder *e, struct g57m_resource *r, uint32_t access, uint64_t offset, uint64_t bytes, bool residency);
/* A wait counts from the next unit on that isn't given yet, an update for the last one */
void g57e_fence(struct g57e_encoder *e, struct g57m_fence *f, bool update);

/* Copies that draw. 'pass' has its targets and size; heap and tiler are filled in here. Then mali_draw(&e->recorder.chain, pass, ...) with after = {0}, and the end.
 * Both end what was recorded before as a unit of its own */
bool g57e_pass(struct g57e_encoder *e, struct mali_pass *pass);
bool g57e_pass_end(struct g57e_encoder *e);

/* For render.c: what was recorded becomes a unit, 'last' with the updates of fences, and the recorder is empty again */
bool g57e_give(struct g57e_encoder *e, const struct mali_work *w, bool pass, bool last);
void g57e_fresh(struct g57e_encoder *e);

/* The last unit and the fences. An encoder without any work gives one without jobs only if it has fences. Then everything of it is gone */
void g57e_end(struct g57e_encoder *e);

/* ---- what belongs to the device ---- */

/* struct g57m_device.encoding. The lock is for making heaps, stacks and frame shaders, and never held while something else is called than memory's */
struct g57m_encoding {
    struct mali_gpu gpu;
    struct g57m_piece positions;     /* gpu.sample_positions */
    pthread_mutex_t lock;
    struct g57m_stacks *stacks;      /* the largest so far */
    struct mali_heap heap[3];        /* for each enum g57_priority, made at its first pass */
    struct g57m_blocks code, descriptors;
    struct mali_frame_shaders frame; /* they and their pools have a lock of their own */
};
/* False: no memory */
bool g57e_heap(struct g57m_device *d, enum g57_priority priority, struct mali_heap *to);
