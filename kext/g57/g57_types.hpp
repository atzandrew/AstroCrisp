// SPDX-License-Identifier: MIT
/* What the parts of the Mali-G57's driver share: objects, submissions, and what they want from the outside (Os). No macOS in here.
 *
 * Locks, outermost first: Space::lock (one for each connection: handles, ranges, tables), then Scheduler::work (queues, timelines, surfaces, slots).
 * Nobody holds one while getting memory, wiring, cleaning caches, or waiting for the GPU or another thread. Interrupt handlers take none.
 *
 * Threads: the GPU thread, the only one that touches registers; the finisher, for the CPU's caches, results and giving back; the grower, which gets
 * memory for the tiler; and those of programs, in calls. */
#pragma once
#include "g57_calls.h"

namespace astro::g57 {

enum class Error : uint32_t { Ok, BadArgument, NoHandle, NoResources, NoMemory, NotAllowed, Closed, TimedOut, Aborted, Gone, Busy };

enum class Kind : uint8_t { None, Memory, Heap, Queue, Timeline };

/* Everything that a handle can mean begins with this. Freed by Os::destroy() when the last reference goes, on whatever thread that is, without a lock */
struct Object {
    uint32_t references; /* atomic. The handle has one, and each submission that names it */
    Kind kind;
};

/* A program: all connections of one task. Under Scheduler::work */
struct Account {
    uintptr_t task;
    uint64_t bytes, gpu_us; /* the time decides whose turn it is */
    uint64_t served;        /* when a chain of it last left the GPU. From then on it ages */
    uint32_t connections, queues, timelines;
    Account *next;
};
inline constexpr uint32_t kConnections = 8, kQueues = 64, kTimelines = 2048; /* of a task */
static_assert(kQueues * G57_UNFINISHED == G57_UNFINISHED_ALL);              /* a queue that closes counts until it is empty */

/* A piece of GPU addresses, in Space's tree. What is behind it belongs to the macOS side */
struct Range {
    uint64_t first, bytes;    /* `behind` included */
    Range *child[2], *parent; /* for Space */
    uint32_t state;           /* for Space */
    bool heap;
    uint64_t after; /* when it was freed: the last submission that was accepted */
    Range *next;
    uint32_t behind; /* bytes at its end that are not the object's: nothing, or a page of zeros to read */

    uint64_t size() const noexcept { return bytes - behind; }
};

/* `range` has to stay the first member behind `object` for both kinds */
struct Memory {
    Object object;
    Range range;
    uint8_t type, cpu; /* g57_kind, g57_cpu */
    bool gpu_writes;
    bool imported;           /* the pages are the program's own */
    struct Surface *surface; /* if it is an IOSurface's */
    void *backing;           /* the macOS side's */
};
struct Heap {
    Object object;
    Range range;
    struct Item *holder; /* under work: the pass that has it, from its first chain to the end of its fragment chain */
};

/* One for each IOSurface, however many programs have it. Found and counted under work.
 *
 * Its uses are in the order of their admission. Those that may go on are the oldest: one that writes, or any number that only read */
struct Surface {
    uint32_t references;
    uint32_t id;
    struct SurfaceUse *newest, *waiting; /* of the uses that have not ended; the oldest of them that has to wait */
    uint32_t going;
    bool written; /* by the one that is going */
    void *backing;
};
struct SurfaceUse {
    Surface *surface;
    Memory *memory; /* has the reference, and keeps the surface */
    struct Submission *submission;
    uint32_t access;
    SurfaceUse *older;
    void *fence; /* the macOS side's: IOSurface's own fence, for one that writes */
    SurfaceUse *newer;
    bool waits;
};
/* One for each of IOSurface's shared events that a timeline stands for. It has the value itself, and anybody may change it. Most only go up. But a program
 * can make one that takes every value, also a lower one. Under work. Stays as long as somebody was asked to tell us of a value, as that can't be taken
 * back. One request is enough until a lower value than that one is wanted. However often a program sets the event back, there are never more than kAsked,
 * and for the rest the finisher looks now and then */
inline constexpr uint32_t kAsked = 4;
struct Event {
    struct Timeline *timelines;
    uint32_t waits; /* points that are not reached: of submissions that are not admitted yet, and of calls */
    uint32_t requests;
    uint64_t asked[kAsked]; /* their values, all different */
    bool late;              /* there was no memory to ask, or too much was asked already: the finisher looks */
    void *of;       /* the macOS side's */
    Event *next;
};

enum class ItemState : uint8_t { Blocked, First, Between, Fragment, Ended };
struct Item {
    uint8_t kind;        /* g57_item_kind */
    bool after_earlier;
    ItemState state;
    bool stopped;        /* goes on at `head` and not at its beginning */
    Heap *heap;
    uint64_t first, fragment, after;
    uint64_t head;
};
struct Point {
    struct Timeline *timeline; /* or a Queue: Object::kind says so */
    uint64_t value;
    bool admitted;             /* of a queue: that number is admitted, and not finished */
};
struct CacheRange {
    Memory *memory;
    uint64_t offset, bytes;
    uint32_t access; /* g57_access */
};

enum class SubmissionState : uint8_t { New, Queued, Admitted, Finishing, Done };
enum class Before : uint8_t { Good, Open, Bad }; /* what a submission that continues another one knows of that */
/* One allocation with its lists behind it, made and checked before any lock. Has a reference on every object that it names, until it is done. Then only
 * its signals are left, until all earlier ones of its queue are done as well */
struct Submission {
    struct Connection *connection;
    struct Queue *queue;
    uint64_t number, serial; /* in its queue, and in its connection */
    SubmissionState state;
    bool continues;
    Before before;
    bool clean_late; /* had to wait for a point, so the finisher cleans the caches when that is reached */
    uint32_t items, waits, signals, surfaces, ranges;
    Item *item;
    Point *wait, *signal;
    SurfaceUse *surface;
    CacheRange *range;
    uint64_t gpu_us, gpu_start, gpu_end, blocked_since;
    struct g57_record record;
    uint32_t open_waits;
    Submission *next, *next_serial, *last_serial, *next_done;
    uint32_t at_range; /* how far the finisher is with the CPU's caches: it takes turns between programs */
    uint64_t at_byte;
    uint64_t bytes; /* of this allocation */
};

struct Queue {
    Object object;
    struct Connection *connection;
    uint32_t level; /* g57_priority */
    uint64_t accepted, admitted, finished;
    Submission *first, *last; /* not done */
    Submission *held;         /* done, but not all before them. In their order */
    Before newest;            /* how the last accepted one ended */
    bool broken;              /* some have to end because the one that they continue has failed */
    g57_queue_page *page;     /* written by the finisher, and never read back */
    bool closing;
    Queue *next;
};
/* The value here is what counts, and programs read a copy. One that is an event has neither */
struct Timeline {
    Object object;
    uint64_t value;
    volatile uint64_t *copy;
    struct Connection *connection;
    Event *event;
    Timeline *next; /* of the same event */
};

enum class Life : uint8_t { Open, Dying, Gone };
struct Connection {
    uintptr_t task; /* set before connect(), which finds or makes the account */
    Account *account;
    struct SpaceBase *space; /* its addresses and tables */
    Life life;               /* under work. Calls look at it in the same locked section in which they change something */
    bool left;               /* no call is inside it any more: Scheduler::left() */
    uint32_t rights;         /* g57_connection */
    uint64_t accepted, done_to; /* submissions: how many, and up to which all have ended and left nothing behind */
    Queue *queues;
    Submission *serials, *newest; /* unfinished ones, oldest first */
    uint32_t for_admission;  /* calls that wait for one */
    uint64_t told;           /* of which change of an event */
    uint32_t place;          /* its address space in the GPU, 0: none */
    uint64_t used;           /* when its last chain began */
    Connection *next;
};

/* What a part wants from the outside. The kernel's is in g57_driver.cpp, the tests' in g57_test_os.hpp. Every function is a member, none is virtual:
 *
 *   Lock                                     a type; lock(Lock &), unlock(Lock &)
 *   uint64_t now()                           microseconds
 *   void delay(uint32_t us)                  busy. Only for what the GPU has no interrupt for
 *   bool until(raw, bits, us)                GPU thread: sleeps until one of `bits` is set in the interrupt register `raw`.
 *                                            Unmasks only those, and leaves that mask 0
 *   bool power(bool on)                      GPU thread: power and clock. Around Hardware::start() and stop(); while off, nobody touches a register
 *   void busy(bool on)                       GPU thread: before the first chain begins, and after the last has ended, when the clock may go down
 *   Woken sleep(const void *on, Lock &, uint64_t until_us)   for programs' threads: gives the lock away, sleeps, has it again. ~0: no end
 *   void wake(const void *on)                all that sleep on it
 *   void wake_gpu(), wake_finisher(), wake_grower()
 *   void *allocate(uint64_t bytes), void release(void *, uint64_t bytes)       zeroed. Never with a lock held
 *   bool table_page(TablePage &), void release_table_page(const TablePage &)   16 KB for page tables. Never with a lock held
 *   bool heap_piece(Heap &, uint32_t n, uint64_t pages[128])                   2 MB for the tiler, zeroed and out of the CPU's caches. Grower only
 *   void clean(Memory &, offset, bytes)      the CPU's caches to memory, before the GPU reads or writes
 *   void forget(Memory &, offset, bytes)     and written back and emptied, after it has written
 *   void surface_begins(SurfaceUse &), surface_ends(SurfaceUse &, bool good)   IOSurface's use count and fence. Finisher or the caller, no lock held
 *   uint64_t event_value(void *event)        also with `work` held
 *   void event_signal(void *event, uint64_t) as macOS does it: raises it, if it is lower, or sets it if it is one that can go back. May call others that
 *                                            wait for it. No lock held
 *   bool event_listen(void *event, uint64_t) Scheduler::event_moved() will be called once with this value, when the event has reached it or at once, on
 *                                            a thread of macOS's and not from in here. False: no memory. No lock held
 *   void event_release(void *event)          no lock held
 *   void destroy(Object &)                   the last reference has gone
 *   void retired(Range &)                    the GPU has forgotten it, and its addresses are free. The handle's reference goes here. Finisher, no lock held
 *   void connection_gone(Connection &)       nothing of it is left anywhere. Finisher, no lock held
 *   void log(const char *format, ...) */
enum class Woken : uint8_t { Yes, TimedOut, Aborted };
struct TablePage {
    volatile uint64_t *cpu; /* not cached, or cached nowhere else */
    uint64_t pa;
    void *backing; /* the macOS side's. Goes back unchanged */
};

inline void retain(Object &o) noexcept { (void)__atomic_fetch_add(&o.references, 1u, __ATOMIC_RELAXED); }
template <class Os> void release(Os &os, Object &o) noexcept {
    if (__atomic_fetch_sub(&o.references, 1u, __ATOMIC_ACQ_REL) == 1u) os.destroy(o);
}

} // namespace astro::g57
