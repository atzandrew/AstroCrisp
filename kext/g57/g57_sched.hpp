// SPDX-License-Identifier: MIT
/* Who uses the GPU, and when: queues, timelines, surfaces, turns, limits, faults, and what happens when a program or the GPU itself goes away.
 *
 * What always holds:
 *  - An accepted submission ends exactly once. Its record says how, and its signals are raised also when it failed, but after those of all earlier ones
 *    of its queue.
 *  - It ends only when no chain of it is on the GPU. For one that faulted or whose connection closes, its address space is closed as well, or the GPU
 *    has started again, or has no power. So whatever it lets go of can't be reached any more.
 *  - An admitted submission waits only for ones admitted before it, so nothing waits in a circle, and each has a limit of GPU time, so every wait ends.
 *  - One chain is on the GPU at a time.
 *
 * IOSurface's shared events have locks of their own, and call us from a thread of macOS's. So nothing of them but their value is used with `work` held.
 *
 * `work` guards everything that more than one thread sees. What ends with _ under "GPU thread" and "Finisher" below belongs to that thread alone. Only
 * the GPU thread ends submissions, and only the finisher lets go of them and of connections, so each may use them without the lock in between. */
#pragma once
#include "g57_hw.hpp"
#include "g57_space.hpp"
#include "g57_submit.hpp"
#include "g57_types.hpp"

namespace astro::g57 {

/* Our choice, all in microseconds */
namespace limit {
inline constexpr uint64_t kHeldUp = 2'000'000;   /* the display level, by a submission of a lower one */
inline constexpr uint64_t kGpuTime = 5'000'000;  /* of a submission, over all its turns */
inline constexpr uint64_t kHardStop = 500'000;   /* until a chain has to be gone after one. Else the GPU starts again */
inline constexpr uint64_t kTurn = 100'000;       /* if another program of the same level waits */
inline constexpr uint64_t kGrowth = 100'000;     /* to get memory for the tiler */
inline constexpr uint64_t kAgeing = 100'000;     /* each makes one level better */
inline constexpr uint64_t kAgedTurn = 8'000;     /* of a chain that is only on the GPU because of its age */
inline constexpr uint64_t kDeaf = 10'000;        /* until we look again at an event, if nobody could be asked to tell us of it */
inline constexpr uint64_t kDrain = 200'000;      /* for a good chain to stop before the GPU starts again */
inline constexpr uint64_t kClosing = 2'000'000;  /* to open a connection while others of the program are going */
inline constexpr uint64_t kHalt = 1'500'000;
} // namespace limit

/* Which of the parts that could all begin goes first: the oldest. Programs must not rely on it, and a test can put another rule here to see that */
struct OldestFirst {
    static constexpr bool kNewest = false;
};

template <class Hardware, class Space, class Os, class Order = OldestFirst> class Scheduler {
  public:
    typename Os::Lock work{};

  private:
    static constexpr uint32_t kLevels = 3u;
    static constexpr uint64_t kNever = ~0ull, kPiece = 256u << 10, kCallerPiece = 4u << 20;

    /* The chain on the GPU */
    struct Running {
        Submission *s;
        Item *item;
        uint32_t slot, level;
        uint64_t head, since;
        uint64_t began;       /* the same, but moves on by the time that it waited for memory */
        uint64_t growing;     /* since when it waits for memory, 0: it doesn't */
        uint32_t piece;
        bool asked;           /* the grower for that */
        bool aged;            /* a better level was ready as well */
        bool closed;          /* its address space is, which goes to somebody else once the chain is gone */
        uint64_t soft, hard;  /* when it was told to stop */
        uint32_t result;      /* why it must not go on */
    };
    /* What the grower does. Under work */
    struct Growth {
        enum State : uint8_t { None, Asked, Taken, Good, Bad } state;
        bool wanted;
        Connection *connection;
        Heap *heap;
        uint32_t piece;
    };
    /* Addresses that the GPU has to forget. Under work */
    struct Flush {
        Connection *connection;
        uint64_t first, last;
        bool done;
        Error answer;
        Flush *next;
    };
    struct Pick {
        Submission *s;
        Item *item;
        uint32_t level;
        uint64_t rank, time, since;
    };
    struct List {
        Submission *first, *last;
    };

    Hardware &hw_;
    Os &os_;
    uint64_t root_ = 0u, dummy_ = 0u, rest_ = kNever;

    /* Under work */
    Connection *connections_ = nullptr;
    Account *accounts_ = nullptr;
    uint64_t all_ = 0u, one_ = 0u, bytes_ = 0u;
    Growth growth_{};
    Flush *flushes_ = nullptr;
    Event *events_ = nullptr;
    uint64_t told_ = 0u;
    bool deaf_ = false;
    List done_[kLevels]{}; /* for the finisher: ended, or admitted and not cleaned yet */
    bool dead_ = false, halting_ = false;
    g57_counters count_{};

    /* GPU thread */
    Running run_{};
    Connection *place_[kSpaces]{};  /* changed under work */
    enum class Power : uint8_t { Off, On, Stuck } power_ = Power::Off; /* Stuck: it did not go when it should, so nobody knows what is left of it */
    bool on_ = false;               /* the GPU has started. Only then, and while it starts, its registers are touched */
    bool busy_ = false;
    bool broken_ = false;           /* it has to start again before anything else */
    uint64_t drain_ = 0u, idle_ = 0u, aged_ = 0u;
    uint64_t clock_[kLevels]{};     /* GPU time of the program that was picked last */

    /* Finisher */
    const Account *last_ = nullptr; /* only compared */
    Range *list_ = nullptr;         /* taken out of the tables of flush_'s connection */
    Flush flush_{};
    uint64_t lines_from_ = 0u;
    uint32_t lines_ = 0u;

    static Space &space(Connection &c) noexcept { return *static_cast<Space *>(c.space); }
    static bool conflict(const SurfaceUse &a, const SurfaceUse &b) noexcept { return ((a.access | b.access) & G57_WRITES) != 0u; }
    static bool ended(const Submission &s) noexcept { return s.state >= SubmissionState::Finishing; }

    /* ---- With the lock: points and admission ---- */

    uint64_t value_of(const Point &p) noexcept {
        if (p.timeline->object.kind == Kind::Timeline) return p.timeline->event ? os_.event_value(p.timeline->event->of) : p.timeline->value;
        const auto &q = *reinterpret_cast<const Queue *>(p.timeline);
        return p.admitted ? q.admitted : q.finished;
    }
    /* What was reached once stays so, as some events can also go back (struct Event) */
    bool reached(Submission &s) noexcept {
        for (uint32_t i = 0u; i < s.waits; ++i) {
            if (value_of(s.wait[i]) < s.wait[i].value) return false;
            s.wait[i].value = 0u;
        }
        return true;
    }
    static void raise(Timeline &t, uint64_t value) noexcept {
        if (t.event || value <= t.value) return;
        t.value = value;
        __atomic_store_n(t.copy, value, __ATOMIC_RELEASE);
    }
    static Event *event_of(const Point &p) noexcept { return p.timeline->object.kind == Kind::Timeline ? p.timeline->event : nullptr; }
    /* Whether somebody waits for an event decides whether we want to be told of it */
    static void hold(const Point *p, uint32_t n, bool on) noexcept {
        for (uint32_t i = 0u; i < n; ++i)
            if (Event *const e = event_of(p[i])) on ? ++e->waits : --e->waits;
    }
    /* Whether we'll be told before or when it reaches this value */
    static bool asked(const Event &e, uint64_t value) noexcept {
        for (uint32_t i = 0u; i < e.requests; ++i)
            if (e.asked[i] <= value) return true;
        return false;
    }
    static bool answered(Event &e, uint64_t value) noexcept {
        for (uint32_t i = 0u; i < e.requests; ++i)
            if (e.asked[i] == value) return e.asked[i] = e.asked[--e.requests], true;
        return false;
    }
    void look_later(Event &e) noexcept { e.late = deaf_ = true, os_.wake_finisher(); }
    enum class Ask : uint8_t { Known, Sent, Later, NoMemory };
    /* Asks to be told when it gets over `seen`, the value with which its points were compared: if it is there by now, we are told at once. For Sent and
     * NoMemory the lock was given away. Unless the caller has a reference on a timeline of it, after Sent the event may be gone, and after NoMemory
     * nobody may need it any more */
    Ask listen(Event &e, uint64_t seen) noexcept {
        const uint64_t value = seen == kNever ? seen : seen + 1u;
        if (asked(e, value)) return Ask::Known;
        if (e.requests == kAsked) return Ask::Later;
        e.asked[e.requests++] = value;
        os_.unlock(work);
        const bool good = os_.event_listen(e.of, value);
        os_.lock(work);
        return good ? Ask::Sent : (answered(e, value), Ask::NoMemory);
    }
    /* The same for all that these points still wait for. They are held */
    bool listen(const Point *p, uint32_t n) noexcept {
        for (uint32_t i = 0u; i < n; ++i)
            while (Event *const e = event_of(p[i])) {
                const uint64_t seen = os_.event_value(e->of);
                if (seen >= p[i].value || asked(*e, p[i].value)) break;
                const Ask a = listen(*e, seen);
                if (a == Ask::NoMemory) return false;
                if (a == Ask::Later) look_later(*e);
                if (a != Ask::Sent) break;
            }
        return true;
    }
    /* Whoever waits for it looks again */
    void tell(const Event &e) noexcept {
        ++told_;
        for (Timeline *t = e.timelines; t; t = t->next)
            if (Connection &c = *t->connection; c.told != told_) c.told = told_, admit_all(c), os_.wake(&c);
    }
    /* Nobody needs it, and nobody will call. Then the caller drops it without the lock */
    bool unused(Event &e) noexcept {
        if (e.timelines || e.requests) return false;
        unlink(events_, e, &Event::next);
        return true;
    }
    void drop(Event &e) noexcept {
        os_.event_release(e.of);
        os_.release(&e, sizeof e);
    }
    /* The oldest uses of a surface go on, as many as can */
    static void go_on(Surface &f) noexcept {
        while (SurfaceUse *const u = f.waiting) {
            const bool writes = u->access & G57_WRITES;
            if (f.going && (writes || f.written)) return;
            f.waiting = u->newer, ++f.going, f.written = writes, u->waits = false;
            if (!--u->submission->open_waits) u->submission->blocked_since = 0u;
        }
    }
    static void join(SurfaceUse &u) noexcept {
        Surface &f = *u.surface;
        u.newer = nullptr, u.older = f.newest, u.waits = true;
        if (f.newest) f.newest->newer = &u;
        f.newest = &u;
        if (!f.waiting) f.waiting = &u;
        ++u.submission->open_waits;
        go_on(f);
    }
    static void part(SurfaceUse &u) noexcept {
        Surface &f = *u.surface;
        if (!u.waits) --f.going;
        if (f.waiting == &u) f.waiting = u.newer;
        (u.newer ? u.newer->older : f.newest) = u.older;
        if (u.older) u.older->newer = u.newer;
        go_on(f);
    }
    void put(List &l, Submission &s) noexcept {
        s.next_done = nullptr;
        (l.last ? l.last->next_done : l.first) = &s;
        l.last = &s;
    }
    void pass(Queue &q, uint64_t number) noexcept {
        q.admitted = number;
        __atomic_store_n(&q.page->admitted, number, __ATOMIC_RELEASE);
        if (q.connection->for_admission) os_.wake(q.connection);
    }
    /* Takes its place at its surfaces: behind everybody who is there. Only now, when it waits for no point any more, or a program could hold a surface
     * for ever, and two could wait for each other */
    void admit(Submission &s) noexcept {
        Queue &q = *s.queue;
        s.state = SubmissionState::Admitted;
        hold(s.wait, s.waits, false);
        for (uint32_t i = 0u; i < s.surfaces; ++i)
            join(s.surface[i]);
        pass(q, s.number);
        if (s.before == Before::Bad) q.broken = true;
        if (s.clean_late) put(done_[q.level], s), os_.wake_finisher();
    }
    /* Whatever can be admitted now. In the order of each queue. Points are the connection's own, or events, and then tell() sees to the others */
    void admit_all(Connection &c) noexcept {
        if (c.life != Life::Open) return;
        bool any = false;
        for (Queue *q = c.queues; q; q = q->next) {
            if (q->closing || q->admitted == q->accepted) continue;
            for (Submission *s = q->first; s; s = s->next) {
                if (s->state != SubmissionState::Queued) continue;
                if (!reached(*s)) break;
                admit(*s), any = true;
            }
        }
        if (any) os_.wake_gpu();
    }
    /* GPU thread. No chain of it is on the GPU, and what the rules above ask for has been done. What continues it ends as well if it failed, but not before it
     * is admitted: whoever comes after it counts on it having waited for its points. Then admit() sees to it */
    void end(Submission &s, uint32_t result) noexcept {
        end_one(s, result);
        for (Submission *n = &s; (n = n->next) && n->before == Before::Bad && n->state == SubmissionState::Admitted;)
            end_one(*n, G57_CANCELLED);
    }
    void end_one(Submission &s, uint32_t result) noexcept {
        Queue &q = *s.queue;
        const bool admitted = s.state == SubmissionState::Admitted, with_finisher = admitted && s.clean_late;
        for (uint32_t i = 0u; admitted && i < s.surfaces; ++i)
            part(s.surface[i]);
        if (!admitted) {
            hold(s.wait, s.waits, false);
            if (q.admitted + 1u == s.number) pass(q, s.number); /* it waits for nothing any more */
        }
        for (uint32_t i = 0u; i < s.items; ++i)
            if (s.item[i].heap && s.item[i].heap->holder == &s.item[i]) s.item[i].heap->holder = nullptr;
        s.state = SubmissionState::Finishing;
        s.record.result = result = s.before == Before::Bad ? uint32_t{G57_CANCELLED} : result; /* also if the GPU is gone: it would not have run */
        s.gpu_end = os_.now();
        const Before how = result == G57_OK ? Before::Good : Before::Bad;
        if (s.number == q.accepted) q.newest = how;
        if (Submission *const n = s.next; n && n->number == s.number + 1u && n->before == Before::Open) n->before = how;
        if (!with_finisher) put(done_[q.level], s);
        os_.wake_finisher();
    }
    /* All of a connection that have not ended. None is on the GPU */
    void end_all(Connection &c, uint32_t result) noexcept {
        for (Submission *s = c.serials; s; s = s->next_serial)
            if (!ended(*s)) end(*s, result);
    }

    /* ---- GPU thread: the chain on the GPU ---- */

    uint64_t ran(uint64_t now) const noexcept {
        const uint64_t to = run_.growing ? run_.growing : now;
        return to > run_.began ? to - run_.began : 0u;
    }
    /* With the lock. The chain has left the GPU */
    Running off(uint64_t now) noexcept {
        const Running r = run_;
        Connection &c = *r.s->connection;
        Account &a = *c.account;
        if (r.closed && c.place) place_[c.place] = nullptr, c.place = 0u;
        if (r.asked) growth_.wanted = false;
        r.s->gpu_us += ran(now), a.gpu_us += ran(now);
        a.served = now;
        if (r.aged) aged_ = now;
        if (r.soft && now - r.soft > count_.longest_stop_us) count_.longest_stop_us = now - r.soft;
        run_ = {};
        idle_ = now;
        return r;
    }
    /* With the lock. It goes on at `head` when it has its turn again */
    static void pause(Item &i, uint64_t head) noexcept { i.stopped = true, i.head = head; }

    /* Nothing is reachable any more for the chain that runs, also if it waits for a page */
    void shut() noexcept {
        (hw_.close(run_.s->connection->place) ? run_.closed : broken_) = true;
    }
    /* It must not go on. Ends with has_ended(), or the GPU starts again */
    void kill(uint32_t result, uint32_t status, uint64_t address, uint64_t now) noexcept {
        if (run_.result) return;
        run_.result = result, run_.hard = now ? now : 1u;
        run_.s->record.status = status, run_.s->record.address = address;
        const bool stalled = run_.growing || result == G57_PAGE_FAULT;
        os_.lock(work);
        ++count_.hard_stops;
        os_.unlock(work);
        const Stop stop = hw_.stop(run_.slot, true);
        if (stalled) shut(); /* only that ends the access which waits */
        if (stop == Stop::TakenBack) has_ended({true, status::kTerminated, 0u}, now);
    }
    void stop_softly(uint64_t now) noexcept {
        run_.soft = now ? now : 1u;
        const Stop stop = hw_.stop(run_.slot, false);
        os_.lock(work);
        ++count_.stops_asked;
        if (stop == Stop::TakenBack) {
            const Running r = off(now);
            pause(*r.item, r.head);
        }
        os_.unlock(work);
    }
    void has_ended(const Ended &e, uint64_t now) noexcept {
        os_.lock(work);
        const Running r = off(now);
        Submission &s = *r.s;
        Item &i = *r.item;
        if (r.soft && !r.result) ++(e.status == status::kStopped ? count_.stopped : count_.ended_first);
        uint32_t result = r.result;
        if (e.status == status::kBusFault) broken_ = true, ++count_.bus_faults; /* erratum TTRX-3076: nothing may run before the GPU has started again */
        if (e.status == status::kDone && (!result || result == G57_TOO_LONG)) {
            const bool late = result || s.gpu_us >= limit::kGpuTime;
            result = G57_OK; /* it was faster than the stop */
            i.stopped = false;
            if (i.state == ItemState::First && i.kind == G57_PASS) {
                i.state = ItemState::Between;
            } else {
                i.state = ItemState::Ended;
                if (i.heap && i.heap->holder == &i) i.heap->holder = nullptr;
            }
            bool all = true;
            for (uint32_t n = 0u; n < s.items; ++n)
                all &= s.item[n].state == ItemState::Ended;
            if (all)
                end(s, G57_OK);
            else if (late)
                result = G57_TOO_LONG;
        } else if (!result && e.status == status::kStopped && (!e.tail || request::chain(e.tail))) { /* its jobs say where the next one is: anything */
            pause(i, e.tail ? e.tail : r.head);
        } else if (!result) {
            result = e.status == status::kOutOfMemory ? G57_HEAP_FULL : G57_JOB_FAULT;
            s.record.status = e.status;
            ++count_.faults;
        } else if (!s.record.status) {
            s.record.status = e.status;
        }
        if (result) s.record.item = uint32_t(&i - s.item), end(s, result);
        os_.unlock(work);
    }

    /* Something in space n has no page, or may not do what it wants. The bit is cleared only when that is settled, so that no fault is lost */
    void fault(uint32_t n, uint64_t now) noexcept {
        const Fault f = hw_.fault(n);
        if (!run_.s || run_.s->connection->place != n) { /* left over from a chain that is gone. Nobody is to blame */
            if (!hw_.flush(n)) broken_ = true;
            hw_.clear_fault(n);
            return;
        }
        if (run_.result) return shut(); /* it is being stopped, and can't while it waits for a page */
        if (run_.growing && !f.bus) return;
        Item &i = *run_.item;
        Range *range = nullptr;
        uint32_t piece = 0u;
        bool there = false;
        if (f.translation() && i.heap && i.state == ItemState::First && space(*run_.s->connection).heap_at(f.address, range, piece, there) &&
            range == &i.heap->range) {
            run_.piece = piece;
            if (there)
                repaired(); /* came in the meantime */
            else
                run_.growing = now ? now : 1u, run_.asked = false;
            return;
        }
        os_.lock(work);
        ++count_.faults;
        os_.unlock(work);
        kill(G57_PAGE_FAULT, f.status, f.address, now);
    }
    void repaired() noexcept {
        const uint64_t first = run_.item->heap->range.first + run_.piece * kHeapPiece;
        if (!hw_.repaired(run_.s->connection->place, first, first + kHeapPiece - 1u)) broken_ = true;
    }
    /* Asks the grower, and takes what it has brought. What is not wanted any more stays with the heap */
    void grow(uint64_t now) noexcept {
        os_.lock(work);
        const bool came = growth_.state == Growth::Good || growth_.state == Growth::Bad, good = growth_.state == Growth::Good;
        const bool mine = came && run_.growing && !run_.result && run_.asked;
        if (came) growth_ = {}, os_.wake_finisher();
        if (run_.growing && !run_.result && !run_.asked && growth_.state == Growth::None) {
            growth_ = {Growth::Asked, true, run_.s->connection, run_.item->heap, run_.piece};
            retain(growth_.heap->object);
            run_.asked = true;
            os_.wake_grower();
        }
        os_.unlock(work);
        if (!mine) return;
        if (!good) return kill(G57_NO_MEMORY, 0u, 0u, now);
        run_.began += now - run_.growing;
        run_.growing = 0u, run_.asked = false;
        repaired();
    }

    /* ---- GPU thread: power, start, and the end ---- */

    bool start_hw() noexcept {
        on_ = false;
        for (uint32_t n = 0u; n < 2u; ++n) { /* the second time from without power, which makes it forget everything */
            if (power_ == Power::Off && os_.power(true)) power_ = Power::On;
            if (power_ == Power::On && hw_.start(root_, dummy_) == Start::Ok) return on_ = true;
            if (power_ == Power::On && !cut()) return false;
        }
        return false;
    }
    bool cut() noexcept {
        on_ = false;
        power_ = os_.power(false) ? Power::Off : Power::Stuck;
        return power_ == Power::Off;
    }
    /* With the lock: the GPU has started again or has no power, so it knows no address of any program */
    void forget_places() noexcept {
        for (Connection *&c : place_)
            c = nullptr;
        for (Connection *c = connections_; c; c = c->next)
            c->place = 0u;
    }
    void rest(bool wanted) noexcept {
        if (busy_ == wanted) return;
        busy_ = wanted;
        os_.busy(wanted);
    }
    /* It gives no answer, or the system shuts down. Everything ends. If its power doesn't go either, what it may reach is never given back */
    void die(uint64_t now) noexcept {
        if (power_ == Power::On) hw_.mask_all(), (void)cut();
        const bool off_now = power_ == Power::Off;
        if (off_now || !run_.s) rest(false); /* else a chain may still run, and the clock stays up */
        on_ = broken_ = false;
        os_.lock(work);
        dead_ = true;
        if (off_now) forget_places();
        if (run_.s) {
            const Running r = off(now);
            end(*r.s, r.result ? r.result : uint32_t{G57_GPU_GONE});
        }
        for (Connection *c = connections_; c; c = c->next)
            end_all(*c, G57_GPU_GONE), os_.wake(c);
        os_.wake(&halting_), os_.wake(&accounts_);
        os_.unlock(work);
    }
    void power_off(uint64_t now) noexcept {
        rest(false);
        if (!hw_.stop() && !(hw_.start(root_, dummy_) == Start::Ok && hw_.stop())) return die(now);
        if (!cut()) return die(now);
        os_.lock(work);
        forget_places();
        ++count_.power_offs;
        os_.unlock(work);
    }
    /* Starts the GPU again. A good chain may stop before that, and goes on later. False: wait until drain_ */
    bool recover(uint64_t now) noexcept {
        if (run_.s && !run_.result) {
            if (!drain_) {
                drain_ = now + limit::kDrain;
                if (!run_.soft) stop_softly(now);
            }
            if (run_.s && now < drain_) return false;
        }
        drain_ = 0u, broken_ = false;
        const bool good = start_hw();
        os_.lock(work);
        ++count_.resets;
        if (good) {
            forget_places();
            if (run_.s) {
                const Running r = off(now);
                r.s->record.item = uint32_t(r.item - r.s->item);
                end(*r.s, r.result ? r.result : uint32_t{G57_LOST});
            }
        }
        os_.unlock(work);
        if (!good) die(now);
        return true;
    }

    /* ---- GPU thread: what others ask for ---- */

    /* Connections that close, and queues. False: something has to end first */
    bool leave(uint64_t now) noexcept {
        os_.lock(work);
        for (Connection *c = connections_; c; c = c->next) { /* stays in the list until its life is Gone, which only this thread says */
            for (Queue *q = c->queues; q && c->life == Life::Open; q = q->next) {
                for (Submission *s = q->closing || q->broken ? q->first : nullptr; s; s = s->next)
                    if (s->state == SubmissionState::Admitted ? s->before == Before::Bad : s->state == SubmissionState::Queued && q->closing) end(*s, G57_CANCELLED);
                q->broken = false;
            }
            if (c->life != Life::Dying) continue;
            if (run_.s && run_.s->connection == c) {
                os_.unlock(work);
                kill(G57_CANCELLED, 0u, 0u, now);
                if (run_.s || broken_) return false;
                os_.lock(work);
            }
            if (c->place && !dead_) {
                os_.unlock(work);
                if (!hw_.close(c->place)) return broken_ = true, false;
                os_.lock(work);
                place_[c->place] = nullptr, c->place = 0u;
            }
            end_all(*c, G57_CANCELLED);
            if (!c->place) c->life = Life::Gone, os_.wake_finisher();
        }
        os_.unlock(work);
        return true;
    }
    void answer_flushes() noexcept {
        os_.lock(work);
        while (Flush *const f = flushes_) {
            const uint32_t place = f->connection->place;
            bool good = true;
            if (place && !dead_) {
                os_.unlock(work);
                good = hw_.removed(place, f->first, f->last);
                os_.lock(work);
            }
            if (!good) { /* the answer comes when it has started again */
                broken_ = true;
                break;
            }
            Flush **at = &flushes_; /* others may have come meanwhile */
            while (*at != f)
                at = &(*at)->next;
            *at = f->next;
            f->answer = place && dead_ ? Error::Gone : Error::Ok;
            f->done = true;
            os_.wake(f); /* from here on it may be gone */
            os_.wake_finisher();
        }
        os_.unlock(work);
    }
    /* With the lock. Puts it in front of the others, and false if it is settled at once */
    bool ask(Flush &f) noexcept {
        f.done = !f.connection->place; /* then the GPU knows nothing of it, and opening a space makes it forget what it knew */
        f.answer = Error::Ok;
        if (f.done) return false;
        f.next = flushes_, flushes_ = &f;
        os_.wake_gpu();
        return true;
    }

    /* ---- GPU thread: whose turn it is ---- */

    /* The first part of it that could begin. `earlier`: one before it in the queue has not ended */
    static Item *ready(Submission &s, bool earlier) noexcept {
        uint64_t done = 0u;
        Item *last = nullptr;
        for (uint32_t n = 0u; n < s.items; ++n) {
            Item &i = s.item[n];
            if (i.state == ItemState::Ended) {
                done |= 1ull << n;
            } else if (i.state != ItemState::Blocked) {
                return &i; /* has begun and waits for nothing */
            } else if (!(i.after & ~done) && !(i.after_earlier && earlier) && !(i.heap && i.heap->holder)) {
                if (!Order::kNewest) return &i;
                last = &i;
            }
        }
        return last;
    }
    static bool before(const Pick &a, const Pick &b) noexcept {
        if (Order::kNewest && a.s->connection == b.s->connection) return a.s->serial > b.s->serial;
        if (a.rank != b.rank) return a.rank > b.rank;
        if (a.level != b.level) return a.level > b.level;
        return a.time != b.time ? a.time < b.time : a.since < b.since;
    }
    /* With the lock: ends what the display level has waited for too long. True: the chain on the GPU has to go.
     * A chain that doesn't stop when it is told to holds up everybody, so those in front of `s` at a surface are then not to blame: only it goes */
    bool free_display(Submission &s, uint64_t now) noexcept {
        const bool lower = run_.s && run_.level < G57_HIGHEST_PRIORITY;
        s.blocked_since = 0u;
        if (lower && (!s.open_waits || (run_.soft && now - run_.soft >= limit::kHeldUp / 2u))) return true;
        bool running = false;
        for (uint32_t i = 0u; s.open_waits && i < s.surfaces; ++i)
            for (SurfaceUse *u = s.surface[i].older, *next; u; u = next) {
                next = u->older; /* a submission is there only once, and what continues it came later */
                if (!conflict(s.surface[i], *u) || u->submission->queue->level == G57_HIGHEST_PRIORITY) continue;
                if (u->submission == run_.s)
                    running = true;
                else
                    end(*u->submission, G57_TOO_LONG);
            }
        return running;
    }
    /* Says when it wants to be called again */
    uint64_t choose(uint64_t now) noexcept {
        Pick best{}, top{}; /* with age, and without */
        bool better = false, other = false, any = false, behind = false, more = false;
        uint64_t next = kNever;
        Submission *late = nullptr;
        os_.lock(work);
        for (Connection *c = connections_; c; c = c->next) {
            Account &a = *c->account;
            for (Queue *q = c->life == Life::Open ? c->queues : nullptr; q; q = q->next) {
                bool earlier = false;
                for (Submission *s = q->first; s; s = s->next) {
                    if (ended(*s)) continue;
                    if (s->state != SubmissionState::Admitted || s == run_.s) break;
                    const bool free = !s->open_waits && !s->clean_late && s->before == Before::Good;
                    if (!s->items && free && !earlier) {
                        end(*s, G57_OK);
                        more = true; /* somebody may have waited for it */
                        continue;
                    }
                    Item *const i = free ? ready(*s, earlier) : nullptr;
                    const bool held = q->level == G57_HIGHEST_PRIORITY && (s->open_waits || (i && run_.s && run_.level < q->level));
                    if (!i && !held)
                        s->blocked_since = 0u;
                    else if (!s->blocked_since)
                        s->blocked_since = now ? now : 1u;
                    behind |= held && s->open_waits;
                    if (held) {
                        /* By a surface since it came there. By a chain since that began: before it, another of the display level was there */
                        const uint64_t from = s->open_waits || s->blocked_since > run_.since ? s->blocked_since : run_.since;
                        const uint64_t until = from + limit::kHeldUp;
                        if (now >= until)
                            late = s;
                        else if (until < next)
                            next = until;
                    }
                    earlier = true;
                    if (!i) continue;
                    any = true;
                    better |= q->level > run_.level;
                    other |= q->level == run_.level && run_.s && run_.s->connection->account != &a;
                    /* Who had nothing to do for long doesn't save that up */
                    const uint64_t clock = clock_[q->level];
                    if (!run_.s && a.gpu_us + limit::kTurn < clock) a.gpu_us = clock - limit::kTurn;
                    const uint64_t since = s->blocked_since > a.served ? s->blocked_since : a.served;
                    const Pick p{s, i, q->level, q->level + (now > since ? (now - since) / limit::kAgeing : 0u), a.gpu_us, s->blocked_since};
                    if (!best.s || before(p, best)) best = p;
                    if (!top.s || p.level > top.level || (p.level == top.level && before(p, top))) top = p;
                    if (!Order::kNewest) break; /* the later ones of a queue come after it */
                }
            }
        }
        const bool kill_it = late && free_display(*late, now);
        os_.unlock(work);
        if (late) {
            if (kill_it) kill(G57_TOO_LONG, 0u, 0u, now);
            return 0u;
        }
        if (more) return 0u;
        if (run_.s) {
            other |= any && behind; /* who the display level waits for may be any of them, and has to get a turn */
            if (run_.result) return sooner(next, run_.hard + limit::kHardStop);
            if (run_.growing) return sooner(next, run_.growing + limit::kGrowth);
            next = sooner(next, run_.began + (limit::kGpuTime - run_.s->gpu_us));
            if (run_.soft || !(better || other)) return next;
            const uint64_t turn = better ? (run_.aged ? run_.began + limit::kAgedTurn : now) : run_.began + limit::kTurn;
            if (now < turn) return sooner(next, turn);
            stop_softly(now);
            return run_.s ? next : 0u;
        }
        if (!best.s) return sooner(next, idle(now));
        /* However many have waited long, a better level lets one pass only now and then */
        const bool aged = best.level < top.level;
        if (aged && aged_ && now - aged_ < limit::kAgeing) return begin(top, false, now);
        return begin(best, aged, now);
    }
    static uint64_t sooner(uint64_t a, uint64_t b) noexcept { return a < b ? a : b; }

    uint64_t idle(uint64_t now) noexcept {
        rest(false);
        if (!on_ || rest_ == kNever) return kNever;
        if (now - idle_ < rest_) return idle_ + rest_;
        power_off(now);
        return kNever;
    }
    uint64_t begin(const Pick &p, bool aged, uint64_t now) noexcept {
        Connection &c = *p.s->connection;
        if (!on_ && !start_hw()) return die(now), 0u;
        rest(true);
        uint32_t n = c.place;
        if (!n) {
            n = 1u;
            for (uint32_t k = 2u; k < kSpaces && place_[n]; ++k)
                if (!place_[k] || place_[k]->used < place_[n]->used) n = k;
            os_.lock(work);
            Connection *const old = place_[n];
            place_[n] = &c, c.place = n; /* before the GPU knows of it, and the old one only loses it afterwards: forget() relies on that */
            os_.unlock(work);
            const bool good = hw_.open(n, space(c).root());
            if (good && old) {
                os_.lock(work);
                old->place = 0u;
                os_.unlock(work);
            }
            if (!good) return broken_ = true, 0u; /* both still count as being there, until it has started again */
        }
        uint64_t first = 0u, last = 0u;
        if (space(c).added(first, last) && !hw_.added(n, first, last)) return broken_ = true, 0u;

        Item &i = *p.item;
        os_.lock(work);
        if (i.state == ItemState::Blocked) {
            i.state = i.first ? ItemState::First : ItemState::Fragment;
            if (i.heap) i.heap->holder = &i;
        } else if (i.state == ItemState::Between) {
            i.state = ItemState::Fragment;
        }
        const uint64_t head = i.stopped ? i.head : i.state == ItemState::First ? i.first : i.fragment;
        const uint64_t began = os_.now();
        run_ = {};
        run_.s = p.s, run_.item = &i, run_.level = p.level, run_.aged = aged, run_.head = head, run_.since = run_.began = began;
        run_.slot = i.state == ItemState::Fragment ? kFragment : kOther;
        if (!p.s->gpu_start) p.s->gpu_start = began ? began : 1u;
        p.s->blocked_since = 0u;
        c.used = began;
        if (!aged && p.time > clock_[p.level]) clock_[p.level] = p.time;
        ++count_.chains;
        os_.unlock(work);
        if (!hw_.begin(run_.slot, n, head)) { /* can't be: there is none on it */
            os_.lock(work);
            pause(i, head);
            (void)off(began);
            os_.unlock(work);
            broken_ = true;
            return 0u;
        }
        return 0u; /* and look once more: who waits, and until when */
    }

    /* What the GPU says. Ends before faults: a chain that is done is not to blame for an old fault */
    void look(uint64_t now) noexcept {
        if (run_.s)
            if (const Ended e = hw_.collect(run_.slot); e.ended) has_ended(e, now);
        const uint32_t bits = hw_.faults();
        for (uint32_t n = 0u; n < kSpaces; ++n)
            if (bits >> n & 0x10001u) fault(n, now);
        uint32_t why = 0u;
        if (const uint32_t seen = hw_.gpu_faults(why)) os_.log("g57: the GPU reports a fault, %x, status %x\n", seen, why);
    }
    void limits(uint64_t now) noexcept {
        if (!run_.s) return;
        if (run_.result) {
            if (now - run_.hard >= limit::kHardStop) broken_ = true;
        } else if (run_.growing) {
            if (now - run_.growing >= limit::kGrowth) kill(G57_NO_MEMORY, 0u, 0u, now);
        } else if (run_.s->gpu_us + ran(now) >= limit::kGpuTime) {
            kill(G57_TOO_LONG, 0u, 0u, now);
        }
    }
    uint64_t step(uint64_t now) noexcept {
        if (on_) look(now);
        grow(now);
        limits(now);
        if (broken_ && !recover(now)) return run_.growing ? sooner(drain_, run_.growing + limit::kGrowth) : drain_;
        os_.lock(work);
        const bool halting = halting_ && !dead_;
        os_.unlock(work);
        if (halting) {
            if (run_.s) kill(G57_GPU_GONE, 0u, 0u, now);
            if (run_.s) return broken_ ? 0u : run_.hard + limit::kHardStop;
            if (on_) power_off(now);
            if (!dead_) die(now);
        }
        const bool left = leave(now);
        if (!broken_) answer_flushes();
        if (broken_) return 0u;
        if (!left) return run_.hard + limit::kHardStop;
        return dead_ ? kNever : choose(now);
    }

    /* ---- Finisher ---- */

    /* With the lock */
    template <class T> static void unlink(T *&list, T &what, T *T::*next) noexcept {
        for (T **at = &list; *at; at = &((*at)->*next))
            if (*at == &what) {
                *at = what.*next;
                return;
            }
    }
    void unlink(Queue &q) noexcept {
        q.closing = true;
        unlink(q.connection->queues, q, &Queue::next);
        --q.connection->account->queues;
    }
    /* The next one of a level, of another program than the last time if there is one */
    Submission *take(List &l) noexcept {
        Submission *s = l.first, *behind = nullptr;
        for (Submission *b = nullptr, *n = s; n; b = n, n = n->next_done)
            if (n->connection->account != last_) {
                s = n, behind = b;
                break;
            }
        if (!s) return nullptr;
        (behind ? behind->next_done : l.first) = s->next_done;
        if (l.last == s) l.last = behind;
        return s;
    }
    /* Some of a submission's work on the CPU's caches: places 0 to ranges - 1 before the GPU gets them, and from `ranges` on after it has written.
     * True: it is at `end` */
    bool caches(Submission &s, uint32_t end, uint64_t bytes) noexcept {
        while (bytes && s.at_range < end) {
            const bool after = s.at_range >= s.ranges;
            const CacheRange &r = s.range[after ? s.at_range - s.ranges : s.at_range];
            uint64_t n = r.bytes - s.at_byte;
            if (!after || r.access & G57_WRITES) {
                n = sooner(n, bytes), bytes -= n;
                after ? os_.forget(*r.memory, r.offset + s.at_byte, n) : os_.clean(*r.memory, r.offset + s.at_byte, n);
            }
            s.at_byte += n;
            if (s.at_byte == r.bytes) ++s.at_range, s.at_byte = 0u;
        }
        return s.at_range >= end;
    }
    bool results() noexcept {
        os_.lock(work);
        Submission *s = nullptr;
        uint32_t level = kLevels;
        while (!s && level)
            s = take(done_[--level]);
        if (!s) {
            os_.unlock(work);
            return false;
        }
        const bool over = ended(*s);
        /* The GPU has written nothing, and to forget would lose what the CPU has. If it began, all was clean, and this goes on behind that. One without
         * items does the work of those before it */
        if (over && !s->gpu_start && (s->items || s->record.result != G57_OK)) s->at_range = 2u * s->ranges;
        last_ = s->connection->account;
        os_.unlock(work);
        const bool all = caches(*s, over ? 2u * s->ranges : s->ranges, kPiece);
        if (all && over) {
            publish(*s);
            return true;
        }
        for (uint32_t i = 0u; all && i < s->surfaces; ++i)
            os_.surface_begins(s->surface[i]);
        os_.lock(work);
        if (all) s->clean_late = false;
        if (!all || ended(*s)) /* it can have been cancelled meanwhile, and then the GPU thread has left it to us */
            put(done_[level], *s);
        else
            os_.wake_gpu();
        os_.unlock(work);
        return true;
    }
    /* Puts it with those of its queue that are done, and takes out the ones whose signals can be raised: all before them are done, too */
    static Submission *due(Submission &s) noexcept {
        Queue &q = *s.queue;
        Submission **at = &q.held;
        while (*at && (*at)->number < s.number)
            at = &(*at)->next_done;
        s.next_done = *at, *at = &s;
        if (q.first != &s) return nullptr;
        for (at = &q.held; *at && !(s.next && (*at)->number > s.next->number); at = &(*at)->next_done) {
        }
        Submission *const list = q.held;
        q.held = *at, *at = nullptr;
        return list;
    }
    /* Everything that a program sees of the end, at one moment; only events come just before it. The caches are right, and the GPU can't reach it */
    void publish(Submission &s) noexcept {
        Connection &c = *s.connection;
        Queue &q = *s.queue;
        Account &a = *c.account;
        const g57_record r{s.number, s.record.result, s.record.status, s.record.item, 0u, s.record.address, s.gpu_start, s.gpu_start ? s.gpu_end : 0u, {}};
        os_.lock(work);
        Submission *list = due(s); /* from now on nobody else has them */
        os_.unlock(work);
        for (const Submission *d = list; d; d = d->next_done)
            for (uint32_t i = 0u; i < d->signals; ++i)
                if (const Event *const e = event_of(d->signal[i])) os_.event_signal(e->of, d->signal[i].value);
        os_.lock(work);
        (s.last_serial ? s.last_serial->next_serial : c.serials) = s.next_serial;
        (s.next_serial ? s.next_serial->last_serial : c.newest) = s.last_serial;
        c.done_to = c.serials ? c.serials->serial - 1u : c.accepted;
        unlink(q.first, s, &Submission::next);
        if (q.last == &s) { /* rare but for the only one */
            q.last = q.first;
            while (q.last && q.last->next)
                q.last = q.last->next;
        }
        g57_record &to = q.page->record[s.number % G57_RECORDS];
        __atomic_store_n(&to.number, 0u, __ATOMIC_RELAXED); /* not the old number with a new content */
        __atomic_thread_fence(__ATOMIC_RELEASE);
        to.result = r.result, to.status = r.status, to.item = r.item, to.address = r.address, to.gpu_start = r.gpu_start, to.gpu_end = r.gpu_end;
        __atomic_store_n(&to.number, r.number, __ATOMIC_RELEASE);
        q.finished = q.first ? q.first->number - 1u : q.accepted;
        __atomic_store_n(&q.page->finished, q.finished, __ATOMIC_RELEASE);
        for (const Submission *d = list; d; d = d->next_done) {
            for (uint32_t i = 0u; i < d->signals; ++i) {
                raise(*d->signal[i].timeline, d->signal[i].value);
                if (const Event *const e = event_of(d->signal[i])) tell(*e);
            }
            a.bytes -= d->bytes, bytes_ -= d->bytes;
        }
        s.state = SubmissionState::Done;
        admit_all(c);
        const uint64_t now = os_.now(), took = now - s.gpu_end;
        if (took > count_.longest_finish_us) count_.longest_finish_us = took;
        if (q.closing && !q.first) unlink(q);
        const uintptr_t task = c.task;
        os_.wake(&c);
        os_.unlock(work);

        for (uint32_t i = 0u; !s.clean_late && i < s.surfaces; ++i) /* of one that was cancelled before that they have not begun */
            os_.surface_ends(s.surface[i], r.result == G57_OK);
        let_go(os_, s);
        while (Submission *const d = list) {
            list = d->next_done;
            drop_submission(os_, d);
        }
        if (r.result != G57_OK && r.result != G57_CANCELLED) failed(r, task, now);
    }
    /* A line in the log, but a program can't fill it */
    void failed(const g57_record &r, uintptr_t task, uint64_t now) noexcept {
        if (now - lines_from_ > 10'000'000u) lines_from_ = now, lines_ = 0u;
        if (lines_++ >= 16u) return;
        os_.log("g57: task %llx: submission %llu ended with error %u, item %u, status %x, address %llx\n", (unsigned long long)task,
                (unsigned long long)r.number, r.result, r.item, r.status, (unsigned long long)r.address);
    }

    /* Memory that programs have freed, and connections that are closed. One batch or one connection at a time */
    bool give_back() noexcept {
        os_.lock(work);
        if (list_) {
            const bool answered = flush_.done, good = flush_.answer == Error::Ok;
            os_.unlock(work);
            if (!answered) return false;
            Range *r = list_;
            list_ = nullptr;
            if (!good) return true; /* the GPU may reach it for ever */
            space(*flush_.connection).forgotten(r);
            while (r) {
                Range *const next = r->next;
                os_.retired(*r);
                r = next;
            }
            return true;
        }
        for (Connection *c = connections_; c; c = c->next) { /* only this thread takes one out */
            const bool over = c->life == Life::Gone && c->left && !c->serials && growth_.connection != c, lost = dead_ && c->place;
            const uint64_t to = over ? kNever : c->done_to;
            os_.unlock(work);
            Flush f{c, 0u, 0u, false, Error::Ok, nullptr};
            if (!lost && space(*c).due(to, f.first, f.last, list_)) {
                os_.lock(work);
                flush_ = f;
                (void)ask(flush_);
                os_.unlock(work);
                return true;
            }
            if (over) {
                remove(*c);
                return true;
            }
            os_.lock(work);
        }
        os_.unlock(work);
        return false;
    }
    void remove(Connection &c) noexcept {
        os_.lock(work);
        unlink(connections_, c, &Connection::next);
        while (c.queues)
            unlink(*c.queues);
        Account *const a = c.account;
        --a->connections;
        os_.wake(&accounts_);
        const bool last = gone(*a);
        if (last) c.account = nullptr;
        os_.unlock(work);
        if (last) os_.release(a, sizeof *a);
        space(c).destroy();
        os_.connection_gone(c);
    }
    /* With the lock: takes it out of the list if nothing needs it any more. Then the caller releases it */
    bool gone(Account &a) noexcept {
        if (a.connections || a.bytes) return false;
        unlink(accounts_, a, &Account::next);
        return true;
    }

    /* ---- Calls of programs, with the lock ---- */

    Error living(const Connection &c) const noexcept { return dead_ ? Error::Gone : c.life != Life::Open ? Error::Closed : Error::Ok; }
    bool closing(const Account &a) const noexcept {
        const Connection *c = connections_;
        while (c && !(c->account == &a && c->life != Life::Open))
            c = c->next;
        return c;
    }
    bool fits(const Account &a, uint64_t bytes) const noexcept { return bytes <= one_ && a.bytes <= one_ - bytes && bytes_ <= all_ - bytes; }
    /* Its memory counts as the program's until it is dropped */
    Error may_submit(const Submission &s) const noexcept {
        const Queue &q = *s.queue;
        const Account &a = *s.connection->account;
        if (const Error e = living(*s.connection); e != Error::Ok) return e;
        if (q.closing) return Error::Closed;
        if (q.accepted - q.finished >= G57_UNFINISHED) return Error::NoResources;
        return fits(a, s.bytes) ? Error::Ok : Error::NoMemory;
    }
    /* Events of which nobody could be asked to tell us. When to look again */
    uint64_t hear() noexcept {
        os_.lock(work);
        bool again = false;
        Event *gone = nullptr;
        for (Event *e = deaf_ ? events_ : nullptr; e;) {
            Event &v = *e;
            e = e->next;
            if (!v.late) continue;
            const uint64_t seen = os_.event_value(v.of);
            tell(v);
            v.late = false;
            const Ask a = v.waits ? listen(v, seen) : Ask::Known;
            if (a == Ask::Sent) e = events_, again = false; /* others may have come or gone meanwhile */
            if (a >= Ask::Later) v.late = again = true;
            if (a != Ask::NoMemory) continue;
            if (unused(v)) gone = &v;
            break;
        }
        deaf_ = again;
        os_.unlock(work);
        if (gone) drop(*gone);
        return again ? os_.now() + limit::kDeaf : kNever;
    }

  public:
    Scheduler(Hardware &hw, Os &os) noexcept : hw_(hw), os_(os) {}
    Scheduler(const Scheduler &) = delete;
    Scheduler &operator=(const Scheduler &) = delete;

    /* Before anything else. `root` and `dummy`: tables and chain of the kernel's own space. `rest_us`: how long the GPU has nothing to do before its
     * power goes, ~0: never */
    bool init(uint64_t all_bytes, uint64_t one_bytes, uint64_t root, uint64_t dummy, uint64_t rest_us) noexcept {
        all_ = all_bytes, one_ = one_bytes, root_ = root, dummy_ = dummy, rest_ = rest_us;
        return one_ <= all_ && root && dummy;
    }

    /* GPU thread: everything that can be done now. Returns when it wants to run again, ~0: only when somebody wakes it */
    uint64_t gpu_step() noexcept {
        const uint64_t next = step(os_.now());
        if (on_) {
            uint32_t spaces = 0xff00ffu;
            if (run_.s && run_.growing) spaces &= ~(0x10001u << run_.s->connection->place); /* its bit stays until the memory is there */
            hw_.listen(kGpuFaults, 0x10001u << kFragment | 0x10001u << kOther, spaces);
        }
        return next;
    }
    /* Finisher: one piece of work. Returns when it wants to run again: 0: there may be more, ~0: only when somebody wakes it */
    uint64_t finisher_step() noexcept {
        const bool some = results(); /* and a little of the other, however many results there are */
        const uint64_t again = hear();
        return give_back() || some ? 0u : again;
    }
    /* Grower: true: look again */
    bool grower_step() noexcept {
        os_.lock(work);
        if (growth_.state != Growth::Asked) {
            os_.unlock(work);
            return false;
        }
        growth_.state = Growth::Taken;
        const Growth g = growth_;
        os_.unlock(work);
        uint64_t pages[128];
        const bool good = g.wanted && os_.heap_piece(*g.heap, g.piece, pages) &&
                          space(*g.connection).enter(g.heap->range, g.piece * kHeapPiece, pages, 128u, Access::Write) == Error::Ok;
        release(os_, g.heap->object);
        os_.lock(work); /* until now the connection has waited for us */
        growth_.state = good ? Growth::Good : Growth::Bad;
        if (good) ++count_.pieces;
        os_.wake_gpu();
        os_.unlock(work);
        return true;
    }

    /* ---- Connections and accounts. The caller sees to it that what it names here stays until the call returns ---- */

    /* A closed connection counts until nothing is left of it, or a program could have any number of them. But it has done its part: so if only those are in
     * the way, this sleeps until one is gone */
    Error connect(Connection &c) noexcept {
        auto *fresh = static_cast<Account *>(os_.allocate(sizeof(Account)));
        if (!fresh) return Error::NoMemory;
        const uint64_t until = os_.now() + limit::kClosing;
        os_.lock(work);
        Account *a;
        Error e = Error::Busy;
        for (Woken w = Woken::Yes;; w = os_.sleep(&accounts_, work, until)) {
            a = accounts_; /* it may be another one after each sleep */
            while (a && !(a->task == c.task && a->connections))
                a = a->next;
            e = dead_ || halting_ ? Error::Gone : !a || a->connections < kConnections ? Error::Ok : !closing(*a) ? Error::NoResources : w == Woken::Aborted ? Error::Aborted : Error::Busy;
            if (e != Error::Busy || w == Woken::TimedOut) break;
        }
        if (e == Error::Ok) {
            if (!a) a = fresh, fresh = nullptr, a->task = c.task, a->next = accounts_, accounts_ = a;
            ++a->connections;
            c.account = a;
            c.life = Life::Open;
            c.next = connections_, connections_ = &c;
        }
        os_.unlock(work);
        if (fresh) os_.release(fresh, sizeof *fresh);
        return e;
    }
    /* Returns at once. What runs is stopped, and after left() the finisher calls Os::connection_gone() when nothing is left */
    void close(Connection &c) noexcept {
        os_.lock(work);
        if (c.life == Life::Open) {
            c.life = Life::Dying;
            os_.wake(&c);
            os_.wake_gpu();
        }
        os_.unlock(work);
    }
    /* Once for each closed connection: no call is inside it any more, and everything that it had mapped is retired. Only then it can go */
    void left(Connection &c) noexcept {
        os_.lock(work);
        c.left = true;
        os_.wake_finisher();
        os_.unlock(work);
    }
    /* Before getting memory for a program, and after giving it back. After discharge() the account may be gone */
    Error charge(Account &a, uint64_t bytes) noexcept {
        os_.lock(work);
        const bool good = fits(a, bytes);
        if (good) a.bytes += bytes, bytes_ += bytes;
        os_.unlock(work);
        return good ? Error::Ok : Error::NoResources;
    }
    void discharge(Account &a, uint64_t bytes) noexcept {
        os_.lock(work);
        a.bytes -= bytes, bytes_ -= bytes;
        const bool last = gone(a);
        os_.unlock(work);
        if (last) os_.release(&a, sizeof a);
    }

    Error queue_open(Connection &c, Queue &q) noexcept {
        if (q.level >= kLevels) return Error::BadArgument;
        if (q.level == G57_HIGHEST_PRIORITY && c.rights != G57_DISPLAY) return Error::NotAllowed;
        os_.lock(work);
        Error e = living(c);
        if (e == Error::Ok && c.account->queues >= kQueues) e = Error::NoResources;
        if (e == Error::Ok) {
            ++c.account->queues;
            q.connection = &c;
            q.next = c.queues, c.queues = &q;
        }
        os_.unlock(work);
        return e;
    }
    /* Its handle is gone. What still waits for a point is cancelled, the rest runs to its end */
    void queue_close(Queue &q) noexcept {
        os_.lock(work);
        if (!q.closing) {
            q.closing = true;
            if (q.first)
                os_.wake_gpu();
            else
                unlink(q);
        }
        os_.unlock(work);
    }
    Error timeline_open(Connection &c, Timeline &t) noexcept {
        os_.lock(work);
        Error e = living(c);
        if (e == Error::Ok && c.account->timelines >= kTimelines) e = Error::NoResources;
        if (e == Error::Ok) ++c.account->timelines, t.connection = &c;
        os_.unlock(work);
        return e;
    }
    /* Its handle is gone. Submissions may still raise it */
    void timeline_close(Timeline &t) noexcept {
        os_.lock(work);
        if (Account *const a = t.connection->account) --a->timelines;
        os_.unlock(work);
    }
    /* A timeline that is one of IOSurface's shared events. Takes the caller's reference on it in any case. Before it is freed event_close() has to come */
    Error event_open(Connection &c, Timeline &t, void *of) noexcept {
        auto *fresh = static_cast<Event *>(os_.allocate(sizeof(Event)));
        if (!fresh) return os_.event_release(of), Error::NoMemory;
        os_.lock(work);
        Error e = living(c);
        if (e == Error::Ok && c.account->timelines >= kTimelines) e = Error::NoResources;
        bool spare = true;
        if (e == Error::Ok) {
            Event *v = events_;
            while (v && v->of != of)
                v = v->next;
            spare = v != nullptr;
            if (!v) v = fresh, fresh = nullptr, v->of = of, v->next = events_, events_ = v;
            t.event = v, t.next = v->timelines, v->timelines = &t;
            t.connection = &c;
            ++c.account->timelines;
        }
        os_.unlock(work);
        if (spare) os_.event_release(of);
        if (fresh) os_.release(fresh, sizeof *fresh);
        return e;
    }
    /* Its last reference is gone. Whoever was asked to tell us of the event still can: he finds only what is left */
    void event_close(Timeline &t) noexcept {
        Event *const e = t.event;
        if (!e) return;
        os_.lock(work);
        unlink(e->timelines, t, &Timeline::next);
        const bool last = unused(*e);
        os_.unlock(work);
        if (last) drop(*e);
    }
    /* The event has reached a value for which we have asked, and may have another one by now. Until this comes the event is known here */
    void event_moved(void *of, uint64_t value) noexcept {
        os_.lock(work);
        Event *e = events_;
        while (e && e->of != of)
            e = e->next;
        bool last = false;
        if (e && answered(*e, value)) {
            const uint64_t seen = os_.event_value(of);
            tell(*e);
            const Ask a = e->waits ? listen(*e, seen) : Ask::Known;
            if (a >= Ask::Later) look_later(*e);
            last = a != Ask::Sent && unused(*e);
        }
        os_.unlock(work);
        if (last) drop(*e);
    }

    /* ---- Submissions and points ---- */

    /* Never waits for the GPU. Ok: it belongs to the scheduler now and may already be gone. Else it is still the caller's */
    Error submit(Submission *s, uint64_t &number) noexcept {
        Connection &c = *s->connection;
        Queue &q = *s->queue;
        os_.lock(work);
        Error e = may_submit(*s);
        const bool now = e == Error::Ok && q.admitted == q.accepted && reached(*s);
        hold(s->wait, s->waits, true);
        if (e == Error::Ok && !listen(s->wait, s->waits)) e = Error::NoMemory;
        os_.unlock(work);
        /* What waits for nothing has its caches cleaned here, by who wants it. Else the CPU may still write: later, by the finisher */
        while (now && e == Error::Ok && !caches(*s, s->ranges, kCallerPiece)) {
            os_.lock(work);
            e = living(c);
            os_.unlock(work);
        }
        const bool begins = now && e == Error::Ok;
        for (uint32_t i = 0u; begins && i < s->surfaces; ++i)
            os_.surface_begins(s->surface[i]);
        s->clean_late = !now && (s->ranges || s->surfaces);

        os_.lock(work);
        if (e == Error::Ok) e = may_submit(*s);
        if (e == Error::Ok) {
            s->state = SubmissionState::Queued;
            number = s->number = ++q.accepted;
            s->serial = ++c.accepted;
            s->next = s->next_serial = nullptr;
            (q.last ? q.last->next : q.first) = s;
            q.last = s;
            s->last_serial = c.newest;
            (c.newest ? c.newest->next_serial : c.serials) = s;
            c.newest = s;
            if (s->continues) s->before = q.newest;
            q.newest = Before::Open;
            Account &a = *c.account;
            a.bytes += s->bytes, bytes_ += s->bytes, ++count_.submissions;
            admit_all(c);
        } else {
            hold(s->wait, s->waits, false);
        }
        os_.unlock(work);
        for (uint32_t i = 0u; e != Error::Ok && begins && i < s->surfaces; ++i)
            os_.surface_ends(s->surface[i], false);
        return e;
    }
    Error signal(Timeline &t, uint64_t value) noexcept {
        Connection &c = *t.connection;
        os_.lock(work);
        const Error e = living(c);
        if (e == Error::Ok && t.event) {
            os_.unlock(work); /* the caller has a reference, so the event stays */
            os_.event_signal(t.event->of, value);
            os_.lock(work);
            tell(*t.event);
        } else if (e == Error::Ok && value > t.value) {
            raise(t, value);
            admit_all(c);
            os_.wake(&c);
        }
        os_.unlock(work);
        return e;
    }
    /* All that wait in a connection sleep at one place. Whoever changes one of its points wakes them. What was reached once stays so */
    Error wait(Connection &c, Point *p, uint32_t n, bool all, uint64_t timeout_us) noexcept {
        const uint64_t now = os_.now(), until = timeout_us > kNever - now ? kNever : now + timeout_us;
        bool admission = false;
        for (uint32_t i = 0u; i < n; ++i)
            admission |= p[i].admitted;
        os_.lock(work);
        hold(p, n, true);
        c.for_admission += admission;
        Error e = Error::Busy;
        for (bool last = false, heard = false; e == Error::Busy;) {
            uint32_t there = 0u;
            for (uint32_t i = 0u; i < n; ++i)
                if (value_of(p[i]) >= p[i].value) p[i].value = 0u, ++there;
            const bool good = all ? there == n : there || !n;
            e = c.life != Life::Open ? Error::Closed : good ? Error::Ok : dead_ ? Error::Gone : last ? Error::TimedOut : Error::Busy;
            if (e != Error::Busy) break;
            if (!heard) { /* once: as long as the points are held event_moved() goes on with it. And then look again, as the lock was away */
                heard = true;
                if (!listen(p, n)) e = Error::NoMemory;
                continue;
            }
            const Woken w = os_.sleep(&c, work, until);
            if (w == Woken::Aborted) e = Error::Aborted;
            last = w == Woken::TimedOut;
        }
        c.for_admission -= admission;
        hold(p, n, false);
        os_.unlock(work);
        return e;
    }

    /* Finisher only. Sleeps until the GPU knows nothing of these addresses, `last` included. Gone: nobody can say, so the pages are never given back */
    Error forget(Connection &c, uint64_t first, uint64_t last) noexcept {
        Flush f{&c, first, last, false, Error::Ok, nullptr};
        os_.lock(work);
        (void)ask(f);
        while (!f.done)
            (void)os_.sleep(&f, work, kNever);
        os_.unlock(work);
        return f.answer;
    }

    /* What the scheduler knows. Interrupts, objects and what is retiring are the macOS side's */
    void counters(g57_counters &out) noexcept {
        os_.lock(work);
        out = count_;
        out.bytes = bytes_;
        for (const Account *a = accounts_; a; a = a->next)
            out.programs += a->connections != 0u, out.connections += a->connections, out.queues += a->queues;
        os_.unlock(work);
    }

    /* Shutdown: everything ends, and the GPU has no power afterwards. Returns after 1.5 s in any case. Not on the GPU thread */
    void halt() noexcept {
        const uint64_t until = os_.now() + limit::kHalt;
        os_.lock(work);
        halting_ = true;
        os_.wake_gpu();
        while (!dead_ && os_.sleep(&halting_, work, until) == Woken::Yes) {
        }
        os_.unlock(work);
    }
};

} // namespace astro::g57
