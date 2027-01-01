/* SPDX-License-Identifier: MIT */
/* What the files of this folder share, and their tests: queues, command buffers and the way of both to the kernel. In plain C.
 *
 * A command buffer is a list of steps: units, waits and signals. g57m_submit() cuts it into parts, each of which becomes one submission as a rule:
 *   - Waits stand at a submission's beginning and signals at its end. So a wait in the middle begins a new part, and so does a unit behind a signal.
 *   - A unit that has to wait for another queue begins a new part as well. Else what stands before it would wait too, and somebody may need that first.
 *   - A full list begins a new part. What one unit alone needs beyond that, points and ranges, goes into submissions without items before and behind.
 * Between queues a program orders its work by events, and we add an order by resources, that of the calls. The two can contradict each other: work that is
 * behind an event may be sent before the work that the event waits for. So nothing waits for work of another queue that isn't certain to end: an event before it
 * has neither its value yet nor a signal on its way that is certain to come. Then the program's events alone say what comes first.
 * Every part has a serial number. Its submissions have numbers in their queue, which are known before the kernel gets them: what it can't take yet waits here. */
#pragma once
#include <pthread.h>

#include "../g57m.h"

enum { G57M_QUEUES = 64, G57M_QUEUES_EACH = 31, G57M_WAITERS = 3 }; /* kernel queues of a program; of a waiting thread, with two points each and one to wake it */

/* ---- growing lists ---- */

struct g57m_vec { void *at; uint32_t count, room; };
/* Room for 'more' elements behind the last. False: no memory, and nothing has changed */
bool g57m_vec_room(struct g57m_vec *v, uint32_t more, size_t size);
#define VEC(v, type) ((type *)(v).at)

/* ---- a command buffer ---- */

/* How it ended */
struct g57m_end {
    uint32_t result;          /* enum g57_result; G57_OK with an 'error' of ours: it never ran */
    enum g57m_error error;
    const char *why;
    uint32_t status, encoder; /* of the GPU; which encoder's unit it was, ~0: not known */
    uint64_t address, gpu_start, gpu_end;
    bool raise;               /* the kernel is gone and hasn't raised the signals */
};
struct g57m_need { struct g57m_resource *root; uint32_t access; }; /* for order: each root once in a unit */
struct g57m_part_unit {
    struct g57_item item;
    uint32_t encoder;
    bool jobs, after_last;
    uint32_t need, needs, range, ranges, surface, surfaces, fence, fences; /* in the command buffer's lists */
};
struct g57m_event { struct g57m_object object; struct g57m_device *device; uint32_t handle; };
struct g57m_step { enum { G57M_UNIT, G57M_WAIT, G57M_SIGNAL } kind; uint32_t unit, timeline; uint64_t value; };
struct g57m_entries { uint32_t handle, count; };
struct g57m_news { struct g57m_news *next; struct g57m_commands *commands; bool ended; };

struct g57m_commands {
    struct g57m_object object;
    struct g57m_queue *queue;       /* kept */
    void *user;                     /* of whoever made it */
    bool retains;
    pthread_mutex_t lock;           /* for encoders that share a pass and work at the same time. Nothing else is done with it held */
    void **kept;                    /* each object once. Open addressing, a power of two */
    uint32_t kepts, kept_room;
    struct g57m_blocks blocks[3];   /* jobs, tables, local */
    struct g57m_vec give, entries;  /* struct g57m_piece, struct g57m_entries */
    struct g57m_vec step, unit, need, range, surface, fence, set;
    struct g57m_vec set_range, set_surface; /* of all residency sets together */
    enum g57m_error error;
    const char *why;
    /* From here on under the order's lock */
    struct g57m_end end;
    bool scheduled, dropped;        /* 'dropped': nothing of it runs any more */
    struct g57m_news news[2];
};
/* Gives back all that it has: when it has ended, before the program hears of it. Not with a lock held */
void g57m_commands_empty(struct g57m_commands *c);
/* By handle and place, neighbours joined. 'gap': so many bytes between two may be listed as well; ~0: one range for each memory. The new count */
uint32_t g57m_fold_ranges(struct g57_range *r, uint32_t count, uint64_t gap);
uint32_t g57m_fold_surfaces(struct g57_surface *s, uint32_t count);

struct g57m_event *g57m_event_make(struct g57m_device *d, uint32_t port); /* NULL: the kernel doesn't know it */
struct g57m_fence *g57m_fence_make(void);

/* ---- a queue ---- */

/* One submission that the kernel hasn't ended */
struct g57m_sent {
    uint64_t serial;
    struct g57m_commands *commands;
    struct g57k_submission *request; /* NULL once the kernel has it. Its lists lie behind it */
    uint32_t unit;                   /* its item 0 */
    bool main, last;                 /* has the part's items; is the last one of the command buffer */
};
/* Of a queue that is alone: the newest work that wrote and that read */
struct g57m_own { const struct g57m_resource *root; uint64_t writer, reader, items[2]; };
/* Called without a lock, in the order of the queue, once each for every command buffer, on any thread. They must not wait */
struct g57m_queue_calls {
    void (*scheduled)(struct g57m_commands *c);
    void (*ended)(struct g57m_commands *c); /* c->end says how. The order lets go of it afterwards */
};
struct g57m_queue {
    struct g57m_object object;
    struct g57m_device *device;
    const struct g57m_queue_calls *calls;
    void *user;
    pthread_mutex_t opening;         /* while the kernel's queue is made */
    _Atomic uint32_t priority;       /* enum g57_priority, and G57M_FIXED */
    bool alone;                      /* no order between this queue and others by resources */
    /* Under the order's lock */
    uint32_t id, handle;             /* id % G57M_QUEUES is its place. 0: there is no kernel's queue yet */
    const volatile struct g57_queue_page *page;
    struct g57m_sent *ring;          /* numbers read + 1 to given, at number % room */
    uint32_t room;
    uint64_t given, sent, read, scheduled; /* numbers: the last that has one; that the kernel has; whose end is read; that is known as admitted */
    uint64_t waited[G57M_QUEUES];    /* for each place: number of that queue for which a submission of ours waits already, ... */
    uint32_t waited_id[G57M_QUEUES]; /* ... and that queue's id */
    struct g57m_vec own;             /* struct g57m_own */
    uint64_t watch_end, watch_admitted; /* what the waiting thread sleeps on. 0: nothing */
    uint64_t full_since;             /* the kernel had no room, in microseconds */
    bool sending, telling;
    struct g57m_news *news, **news_end;
};
enum { G57M_FIXED = 0x100 };

struct g57m_queue *g57m_queue_make(struct g57m_device *d, const struct g57m_queue_calls *calls, void *user, bool alone);
bool g57m_queue_priority(struct g57m_queue *q, enum g57_priority p); /* false: too late */
/* In the order in which the queue has them. Each has its end told later, whatever happens. By one thread at a time for each queue */
void g57m_submit(struct g57m_queue *q, struct g57m_commands *const *c, uint32_t count);

/* ---- the device's order ---- */

struct g57m_reader { const struct g57m_resource *root; uint64_t serial; uint32_t queue; uint64_t items; };
/* A wait for an event, or a signal, of a submission that hasn't ended. Its number is 0 until it has one */
struct g57m_promise { uint32_t timeline, queue; uint64_t value, number, serial; bool signal; };
struct g57m_highest { uint32_t timeline; uint64_t value; }; /* timeline 0: an empty place */
/* The part that is being made */
struct g57m_part {
    bool open;
    uint64_t serial;
    uint32_t items, waits, signals, surfaces, unit, parts; /* 'parts': submissions of this command buffer so far */
    struct g57_item item[G57_ITEMS];
    struct g57_point wait[G57_POINTS + G57M_QUEUES], signal[G57_POINTS];
    struct g57_surface surface[G57_SURFACES];
    struct g57m_vec range, trial;
    struct g57m_vec read_before;     /* roots that this part reads, and an earlier submission of its queue, too, which may not have ended */
};
struct g57m_waiter {
    struct g57m_order *order;
    uint32_t index, kick;            /* 'kick': a timeline that wakes it */
    uint64_t kicks;
    pthread_t thread;
    bool runs, stop, sleeps;         /* awake it looks at everything once more before it sleeps */
};
struct g57m_order {
    struct g57m_device *device;
    pthread_mutex_t lock;
    _Atomic uint64_t given, ended;
    struct g57m_queue *queue[G57M_QUEUES];
    uint32_t ids;
    bool gone;
    struct g57m_part part;
    struct g57m_vec readers;         /* struct g57m_reader: of more than four queues at a time */
    struct g57m_vec loose;           /* struct g57m_reader: earlier work, also writes, that a later write did not wait for. Whoever comes behind waits for it itself */
    struct g57m_vec promises;        /* struct g57m_promise: signals, and the waits that aren't certain to end */
    struct g57m_vec highest;         /* struct g57m_highest, by a hash: only within look_at_promises() */
    bool looked, asked;              /* 'stuck' is as the promises say now; the kernel was asked as well */
    uint64_t stuck[G57M_QUEUES];     /* from this number on a queue's submissions aren't certain to end. ~0: all are */
    struct g57m_waiter waiter[G57M_WAITERS];
};

/* submit.c for waiter.c. look(): with the lock; what the kernel has done since. The others without */
void g57m_queue_look(struct g57m_queue *q);
void g57m_queue_send(struct g57m_queue *q);
void g57m_queue_tell(struct g57m_queue *q);
uint64_t g57m_now_us(void);
/* waiter.c. start(): without the lock. kick(): with it; so many points are to be signalled then without it */
bool g57m_waiter_start(struct g57m_order *o, uint32_t place);
uint32_t g57m_waiter_kick(struct g57m_queue *q, struct g57_point kick[G57M_WAITERS]);
void g57m_waiters_stop(struct g57m_order *o);
