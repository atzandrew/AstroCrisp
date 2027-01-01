/* SPDX-License-Identifier: MIT */
/* The Mali-G57's kernel driver as programs see it: what gpu/native and later the Metal plug-in call (docs/gpu-driver-design.md, "Kernel driver").
 *
 * Plain C, fixed sizes, no padding. Reserved fields have to be 0, and unknown flags are refused. A handle belongs to the connection that got it. GPU
 * addresses are chosen by the program; what it maps stays at its address until it is freed. Only `wait` ever waits for the GPU. */
#pragma once
#include <stdint.h>

#define G57_SERVICE "AstroMaliG57"
enum { G57_VERSION = 1 };

/* What a connection may do. Decided when it opens, by the type it asks for */
enum g57_connection {
    G57_DRAW = 0,    /* every program */
    G57_DISPLAY = 1, /* also the highest priority: for the window server */
    G57_MEASURE = 2, /* only the counters: for root */
};

enum g57_call {
    G57_GET_INFO,        /* out: g57_info */
    G57_MEMORY_CREATE,   /* in: g57_memory, out: g57_memory_made */
    G57_MEMORY_SURFACE,  /* in: g57_surface_memory, out: g57_memory_made */
    G57_MEMORY_PURGE,    /* scalars: handle, g57_purge; out: the state before */
    G57_HEAP_CREATE,     /* in: g57_heap, out: scalar handle */
    G57_QUEUE_CREATE,    /* scalar: g57_priority; out: scalars handle, address of its g57_queue_page */
    G57_TIMELINE_CREATE, /* out: scalars handle, address of its value */
    G57_SIGNAL,          /* scalars: timeline, value. A value that is not higher changes nothing */
    G57_FREE,            /* scalar: any handle. Does not wait: what the GPU still uses goes when it is done */
    G57_SUBMIT,          /* in: g57_submit and its lists; out: scalar, its number in the queue (from 1) */
    G57_WAIT,            /* in: g57_wait */
    G57_COUNTERS,        /* out: g57_counters */
    G57_CALLS
};

enum g57_limit {
    G57_PAGE = 16384,               /* sizes and addresses of memory */
    G57_LOWEST = 32 << 20,          /* below it nothing is ever mapped, so a null pointer with an offset faults */
    G57_ITEMS = 64,
    G57_POINTS = 32,                /* to wait for, and as many to signal */
    G57_SURFACES = 64,
    G57_RANGES = 1024,
    G57_UNFINISHED = 64,            /* of a queue */
    G57_RECORDS = 128,
    G57_WAIT_POINTS = 64,
};
#define G57_HIGHEST (1ull << 47)

/* Registers as they are, and what the kernel allows */
struct g57_info {
    uint32_t version, gpu_id;
    uint32_t cores, tiler_features, memory_features, core_features, thread_features, threads, group_threads, stacks;
    uint32_t texture_features[4];
    uint64_t memory_limit, largest_memory; /* bytes: of a program, and of one piece */
};

enum g57_kind {
    G57_DATA = 0,   /* the GPU reads and writes */
    G57_TABLES = 1, /* it only reads */
    G57_CODE = 2,   /* it reads and executes */
};
enum g57_cpu { G57_NO_CPU = 0, G57_CACHED = 1, G57_WRITE_COMBINED = 2 };

struct g57_memory {
    uint64_t address, bytes;
    uint32_t kind, cpu;
};
struct g57_surface_memory {
    uint64_t address;
    uint32_t surface, writes; /* IOSurfaceID; whether the GPU may write it */
};
struct g57_memory_made {
    uint64_t cpu, bytes; /* 0: no address for the CPU */
    uint32_t handle, zero;
};
enum g57_purge { G57_PURGE_ASK = 0, G57_PURGE_KEEP = 1, G57_PURGE_VOLATILE = 2, G57_PURGE_EMPTY = 3 };

/* Memory for the tiler, which comes when the GPU gets there. Address and size are multiples of 2 MB, and it is smaller than 4 GB */
struct g57_heap {
    uint64_t address, bytes;
};

enum g57_priority { G57_BACKGROUND = 0, G57_NORMAL = 1, G57_HIGHEST_PRIORITY = 2 };

/* A submission: this, then items, points to wait for, points to signal, surfaces and ranges, without gaps */
struct g57_submit {
    uint32_t version, queue;
    uint32_t items, waits, signals, surfaces, ranges, zero;
};
enum g57_item_kind { G57_PASS = 1, G57_COMPUTE = 2 };
enum g57_item_flag { G57_AFTER_EARLIER = 1 /* waits for all earlier submissions of the queue */ };
struct g57_item {
    uint32_t kind, flags;
    uint32_t heap, zero;  /* of a pass with a first chain */
    uint64_t first;       /* chain for vertices and tiler, or 0; or the compute chain */
    uint64_t fragment;    /* chain of fragment jobs of a pass */
    uint64_t after;       /* bit n: after item n of this submission, which is an earlier one */
};
struct g57_point {
    uint32_t timeline, zero;
    uint64_t value;
};
enum g57_access { G57_READS = 1, G57_WRITES = 2 };
struct g57_surface {
    uint32_t handle, access;
};
/* For the CPU's caches: cached memory that the GPU reads or writes */
struct g57_range {
    uint32_t handle, access;
    uint64_t offset, bytes;
};

enum g57_result {
    G57_OK = 0,
    G57_PAGE_FAULT = 1,
    G57_JOB_FAULT = 2,      /* `status` is the GPU's */
    G57_HEAP_FULL = 3,      /* too much geometry for the heap */
    G57_NO_MEMORY = 4,      /* the heap could not grow */
    G57_TOO_LONG = 5,
    G57_LOST = 6,           /* the GPU had to start again because of somebody else */
    G57_CANCELLED = 7,
    G57_GPU_GONE = 8,
};
/* The number is written last */
struct g57_record {
    uint64_t number;
    uint32_t result, status, item, zero;
    uint64_t address, gpu_start, gpu_end; /* of a page fault; times in microseconds since the start of the system */
    uint64_t zeros[2];
};
/* What a program sees of its queue, without a call. It can't write here */
struct g57_queue_page {
    uint64_t finished; /* all up to this one have ended */
    uint64_t admitted; /* have nothing more to wait for but the GPU */
    uint64_t zeros[14];
    struct g57_record record[G57_RECORDS]; /* submission n is in place n % G57_RECORDS */
};

/* Ends when one of the points is reached, or all with `all`. A queue counts as a timeline with its `finished` */
struct g57_wait {
    uint32_t points, all;
    uint64_t timeout_us; /* ~0: none */
    struct g57_point point[G57_WAIT_POINTS];
};

struct g57_counters {
    uint64_t submissions, chains, interrupts;
    uint64_t stops_asked, stopped, ended_first; /* soft stops: asked for; really stopped; the chain ended by itself before */
    uint64_t hard_stops, resets, faults, bus_faults, pieces; /* `pieces`: of tiler memory */
    uint64_t programs, connections, queues, objects, bytes, retiring; /* there now */
    uint64_t longest_stop_us, longest_finish_us;
    uint64_t power_offs;
};

#ifdef __cplusplus
static_assert(sizeof(g57_info) == 72 && sizeof(g57_memory) == 24 && sizeof(g57_memory_made) == 24 && sizeof(g57_submit) == 32 && sizeof(g57_item) == 40);
static_assert(sizeof(g57_point) == 16 && sizeof(g57_range) == 24 && sizeof(g57_record) == 64 && sizeof(g57_queue_page) == 128 + 64 * G57_RECORDS);
#endif
