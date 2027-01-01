/* SPDX-License-Identifier: MIT */
/* A render pass as Metal has it, in plain C: its targets, draws, samples that are counted, and the parts that it is cut into when it gets too large.
 *
 * Several encoders can share one pass, each on a thread of its own (a parallel encoder). Each records into pieces of its own; the one that they belong to, which
 * has the targets, puts the pieces behind each other when all have ended. What the tiler starts from is the same for all parts of such a pass, and put back between them, since
 * nobody knows while recording which part a piece will be in. */
#pragma once
#include "bound.h"
#include "state.h"

enum { G57E_DEPTH = 8, G57E_STENCIL = 9, G57E_TARGETS = 10 }; /* colours before them */
enum { G57E_VERTEX, G57E_FRAGMENT };

/* Jobs of one encoder of several */
struct g57e_piece {
    struct mali_recorder recorder;
    bool drawn;
    bool cut;   /* what comes behind it goes to another part of the pass */
    bool alone; /* what was before it, too: its jobs have the numbers from 1 on */
};
struct g57e_sums { struct mali_sum *sum; uint32_t count, room; };
/* What an encoder of several leaves behind when it ends */
struct g57e_member {
    struct g57e_piece *piece;
    struct g57e_uses uses;
    struct g57m_fence_use *fence;
    struct g57e_sums sums;
    uint32_t pieces, room, fences;
    bool ended;
};
struct g57e_team {
    struct g57m_object object;
    pthread_mutex_t lock;     /* for the list. What is in it belongs to one thread at a time */
    struct g57e_member **member; /* in the order in which they were made, which is the order of drawing */
    uint32_t members, room;
    _Atomic uint32_t number;  /* the next job's number that nobody has */
    bool ended;
};

struct g57e_render {
    struct g57e_encoder e;    /* the first: what g57e_next calls gets this */
    struct mali_pass pass;
    uint64_t resolve[G57E_TARGETS]; /* where samples go if the store action wants it */
    uint32_t there, memoryless;     /* targets, as bits; those that only get memory if the pass is cut */
    struct g57e_bound bound[2];
    struct g57m_slots slots[2];
    const struct g57m_render_pipeline *pipeline;
    struct mali_pipeline fitted;    /* of a pipeline that has other targets than the pass */
    struct mali_draw draw;
    bool split;                     /* the next draw begins another part */
    struct g57m_resource *visibility;
    bool adds;                      /* to what is in it */
    struct g57e_sums sums;
    const struct mali_program *edges[MALI_EDGES], *helper;
    uint32_t helper_stack, edges_stack;
    struct mali_ptr begun;          /* the tiler's start as it was, if the pass has more than one encoder */
    struct g57e_team *team;
    struct g57e_member *member;     /* NULL: this one has the targets */
    bool started, alone;
};

/* First this, then the targets, the samples, and g57e_render_start. Everything that is wrong makes the command buffer fail */
void g57e_render_begin(struct g57e_render *r, struct g57m_commands *c, uint32_t number);
/* 'i': a colour, G57E_DEPTH or G57E_STENCIL. The resolve texture is set after it */
struct g57e_place { uint64_t level, slice, plane; };
void g57e_render_target(struct g57e_render *r, unsigned i, struct g57m_texture *t, struct g57e_place p, uint64_t load, const double color[4], uint32_t stencil);
void g57e_render_resolve(struct g57e_render *r, unsigned i, struct g57m_texture *t, struct g57e_place p, enum mali_resolve how);
void g57e_render_store(struct g57e_render *r, unsigned i, uint64_t store); /* until the end */
/* 'without': samples in a pixel if there are no targets. 'samples': how many places 'at' has, 0: the usual ones. Others are refused */
void g57e_render_samples(struct g57e_render *r, uint64_t without, const float (*at)[2], uint64_t samples);
/* 0: as large as the targets */
void g57e_render_start(struct g57e_render *r, uint64_t width, uint64_t height);

void g57e_render_pipeline(struct g57e_render *r, const struct g57m_render_pipeline *p);
void g57e_render_scissor(struct g57e_render *r, const uint64_t s[4]);
void g57e_render_visibility(struct g57e_render *r, uint64_t mode, uint64_t offset);
/* Vertices of Metal's. 'index' NULL: none */
struct g57e_vertices {
    uint64_t mode, count, first, instances, first_instance;
    bool indexed;
    struct g57m_resource *index, *indirect;
    uint64_t index_type, index_offset, indirect_offset;
};
void g57e_render_draw(struct g57e_render *r, const struct g57e_vertices *v);
/* All later draws wait: for what vertex functions have written, or also for the pixels of all up to now */
void g57e_render_barrier(struct g57e_render *r, bool pixels);

/* 'whole' has started, and gets draws only from encoders like this one. All of them end before it does */
bool g57e_render_share(struct g57e_render *whole);
void g57e_render_join(struct g57e_render *r, struct g57e_render *whole);
void g57e_render_end(struct g57e_render *r);
