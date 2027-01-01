/* SPDX-License-Identifier: MIT */
/* What an encoder writes its jobs with: a chain, the pools it takes from, its stacks, and the order between its jobs. One for each encoder, or for each of the
 * encoders that share a pass. No locks in here: an encoder belongs to one thread at a time. */
#pragma once
#include "mali_jobs.h"

/* Numbers of jobs are only for those that others wait for. The encoders of one pass have ranges of their own, so their chains can be joined as they are */
enum { MALI_NUMBERS = 65535 };

enum { MALI_DRAW_NUMBERS = 6 }; /* the most that one draw needs, with the jobs before it */
struct mali_recorder {
    struct mali_chain chain;
    uint32_t number, number_end; /* the next one, and the first that belongs to somebody else */
    unsigned barrier;            /* a job that all later ones wait for, or 0 */
    unsigned open;               /* the first number given since the barrier. All from there to 'number' are jobs that nothing waits for yet */
    bool concurrent;             /* dispatches don't wait for one another, only for barriers */
    bool full;                   /* out of numbers: the caller has to begin a new unit, or a new part of the pass */
    bool failed;                 /* no memory */
    struct mali_ptr shared;      /* threadgroup memory that the dispatches since the last barrier have together */
    uint64_t shared_bytes;
    uint64_t shared_used;        /* of it, by jobs that can run at once: each has a part of its own */
    uint64_t geometry;           /* what the tiler will need, by estimate */
};
/* 'stacks' with at least 'need' bytes a thread, for the jobs from now on; those before keep theirs. False: 'failed' */
bool mali_recorder_stack(struct mali_recorder *r, uint32_t need);
void mali_recorder_barrier(struct mali_recorder *r);

/* A dispatch as Metal has it. 'threads' in a group need not be the same as in the last one: no dispatch ever compiles anything */
struct mali_compute {
    const struct mali_program *program, *combined; /* 'combined' runs groups of more than plain_threads threads. NULL: there is none */
    uint32_t plain_threads;
    const struct mali_tables *tables;
    uint32_t *words;              /* enum mali_word: buffers, textures, samplers. What belongs to the dispatch is filled in here */
    uint32_t groups[3], group[3]; /* groups, and threads in one */
    const uint32_t *grid;         /* threads, for dispatchThreads; NULL: full groups */
    uint64_t indirect;            /* address of three words, which replace 'groups'. 0: none */
    uint32_t own_bytes;           /* the function's own threadgroup variables, a multiple of 16. The arguments come behind them, each rounded up to 16 */
    uint32_t threadgroup[31];     /* bytes of each [[threadgroup(n)]] argument */
    const struct mali_program *helper; /* mali_helper_dispatch(), for 'indirect' */
};
bool mali_record_compute(struct mali_recorder *r, const struct mali_compute *d);

/* Puts the jobs of 'b' behind those of 'a'. Their numbers are from ranges of their own */
void mali_recorder_join(struct mali_recorder *a, const struct mali_recorder *b);
