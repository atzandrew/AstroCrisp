// SPDX-License-Identifier: MIT
/* Tests g57_sched.hpp with the real g57_hw.hpp, g57_space.hpp and g57_submit.hpp on the GPU of model.hpp.
 *
 *   sched_test              cases, then seeds 1 to 250 (with -DTHREADS: real threads for 30 s)
 *   sched_test short        cases, then a few seeds (with -DTHREADS: 4 s)
 *   sched_test random A B   seeds A to B - 1
 *   sched_test case WORDS   the cases with these words in their name
 *
 * What a submission has done is read from memory: each task of a chain adds 1 to a place of its own, so one that is done twice or never is seen. A
 * pass reads in its fragment chain what its first chain has left in the heap, and who uses a surface looks at it twice, so nobody can come between. */
#include "../g57_sched.hpp"
#include "test_os.hpp"
#include <algorithm>
#include <deque>
#pragma clang diagnostic ignored "-Wmissing-field-initializers" /* zeros */

using namespace g57test;
#ifndef THREADS
/* The model gives pages back all the time. Without these nine tenths of the time go to the sanitizer's own memory */
extern "C" const char *__asan_default_options() { return "detect_leaks=0:detect_stack_use_after_return=0:quarantine_size_mb=16"; }
#endif

#ifdef THREADS
using BaseOs = ThreadOs;
#else
using BaseOs = TestOs;
#endif
struct Os : BaseOs {
    using BaseOs::BaseOs;
    uint64_t slow_pieces = 0;            /* how long the grower takes for one */
    std::atomic<bool> in_piece{false};
    bool refuse_off = false;
    std::function<void(Object &)> before_destroy;
    void destroy(Object &o) {
        if (before_destroy) before_destroy(o);
        BaseOs::destroy(o);
    }
    std::function<void()> meanwhile;     /* what another thread does while one is in submit() */
    void surface_begins(SurfaceUse &u) {
        BaseOs::surface_begins(u);
        if (meanwhile) std::exchange(meanwhile, nullptr)();
    }
    bool heap_piece(Heap &h, uint32_t n, uint64_t pages[128]) {
        in_piece = true;
        if (slow_pieces) nap(slow_pieces);
        const bool good = BaseOs::heap_piece(h, n, pages);
        in_piece = false;
        return good;
    }
    /* Refused: nobody knows, so the model punishes whoever still touches a register */
    bool power(bool on) { return BaseOs::power(on) && (on || !refuse_off); }
};
using Hw = Hardware<Os::Region, Os>;
using Sp = Space<Os>;
using Sched = Scheduler<Hw, Sp, Os>;
using Rng = std::mt19937_64;

static constexpr uint64_t kKernel = 0x2000000, kMB = 1 << 20, kSecond = 1'000'000;
static constexpr uint32_t kWork = 2 * kPageBytes, kJobs = 16, kTasks = 256, kSurfaceBytes = 4 * kPageBytes;

/* Looks often at first, and then not so often */
template <class Ready> static void until(Os &os, Ready ready, uint64_t limit_us, uint64_t most, const char *what) {
    uint64_t nap = 20;
    for (const uint64_t end = os.now() + limit_us; !ready(); nap = std::min(nap + nap / 4, most)) {
        if (os.now() > end) die("%s has not happened after %llu us", what, (unsigned long long)limit_us);
        os.nap(nap);
    }
}

struct World;
struct Counted { uint32_t job, tasks; };
/* What the test knows of an accepted submission */
struct Track {
    g57_queue_page *page = nullptr;
    uint64_t number = 0;
    uint32_t expect = G57_OK, status = 0;
    bool heap = false, surfaces = false, compare = false, retired = false, continues = false;
    Memory *work = nullptr; /* with a reference of the test's */
    std::vector<Counted> counted;
    std::vector<std::pair<uint64_t *, uint64_t>> signals, waits; /* waits: of timelines that only go up */
};
struct Kit {
    std::vector<Item> items{};
    std::vector<Point> waits{}, signals{};
    std::vector<SurfaceUse> surfaces{};
    std::vector<CacheRange> ranges{};
    bool continues = false;
};

static SurfaceUse use(Memory *m, uint32_t access) {
    SurfaceUse u{};
    return u.memory = m, u.access = access, u;
}
static Point at(Queue *q, uint64_t number, bool admitted = false) { return {reinterpret_cast<Timeline *>(q), number, admitted}; }

struct Program {
    World &w;
    Connection c{};
    Sp space{};
    std::vector<Queue *> queues;
    std::vector<Timeline *> timelines;
    std::vector<Memory *> memories;
    std::vector<Heap *> heaps;
    std::vector<Memory *> surfaces;
    std::deque<Track> tracks;
    uint64_t place = 0x10000000;
    std::atomic<bool> gone{false};
    bool open = false, closing = false;

    explicit Program(World &world) : w(world) {}
    Error start(uintptr_t task, uint32_t rights = G57_DRAW);
    Queue *queue(uint32_t level, Error *e = nullptr);
    Timeline *timeline();
    Memory *memory(uint64_t bytes, uint32_t cpu = G57_WRITE_COMBINED);
    Heap *heap(uint64_t bytes);
    Memory *surface(uint32_t n);
    void retire(Range &r);
    void drop(Memory *m);
    void drop(Queue *q);
    Submission *make(Queue *q, const Kit &k);
    Error submit(Submission *s, uint64_t *number = nullptr);
    /* A submission of one compute chain. Returns its place in `tracks` */
    Track &chain(Queue *q, const Script &s, Kit k = {}, bool cached = false);
    Error wait(Queue *q, uint64_t number, uint64_t us = ~0ull, bool admitted = false);
    /* A timeline that is an event */
    Timeline *timeline(Os::Shared *e, Error *error = nullptr);
    /* One without items */
    uint64_t empty(Queue *q, Kit k = {});
    void done(Track &t, uint64_t us = 60 * kSecond);
    void close_all_but_left();
    void close(bool late_left = false);
};
static Error wait(World &w, Program &p, const Point *points, uint32_t n, bool all, uint64_t us);
static uint32_t result(const Track &t) { return t.page->record[t.number % G57_RECORDS].result; }
static const g57_record &record(const Track &t) { return t.page->record[t.number % G57_RECORDS]; }

struct World {
    Chooser choose;
    Model model{choose};
    Os os{model};
    Hw hw{os.region, os};
    PlainSpace kernel{model};
    std::unique_ptr<Sched> sched_ = std::make_unique<Sched>(hw, os);
    Sched &sched = *sched_;
    uint64_t dummy_page;
    std::deque<g57_queue_page> pages;
    std::deque<uint64_t> values;
    std::deque<Program> programs;
    std::vector<Memory *> surface_memory;
    std::deque<Surface> surfaces;
    std::vector<Os::Shared *> events;
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER; /* for the deques, which ThreadSanitizer knows */
    bool halted = false;

    explicit World(uint64_t seed, uint64_t rest = ~0ull, uint64_t all = 1ull << 40, uint64_t one = 1ull << 39) : choose(seed) {
        dummy_page = kernel.add(kKernel);
        Job j = job_header(kFragmentJob, 0);
        j[10] = uint32_t(kKernel + 0x1000);
        model.cpu_write(dummy_page, j.data(), sizeof j);
        sched.work.rank = 2;
        MUST(sched.init(all, one, kernel.root(), kKernel, rest));
        os.before_destroy = [this](Object &o) {
            if (o.kind == Kind::Timeline) sched.event_close(reinterpret_cast<Timeline &>(o));
        };
        os.on_connection_gone = [this](Connection &c) {
            MUST(c.left && c.life == Life::Gone && !c.place && !c.serials);
            for (Program &p : programs)
                if (&p.c == &c) p.gone = true;
        };
    }
    template <class T> T &more(std::deque<T> &d) {
        pthread_mutex_lock(&mutex);
        T &t = d.emplace_back();
        pthread_mutex_unlock(&mutex);
        return t;
    }
    Program &program() { return programs.emplace_back(*this); }
    void make_surfaces(uint32_t n) {
        for (uint32_t i = 0; i < n; ++i) surface_memory.push_back(os.make_memory(kSurfaceBytes, G57_WRITE_COMBINED)), surfaces.emplace_back().id = i + 1;
    }
    /* `test` is the main program. Everything that it has opened has to be closed by it or is closed here, and nothing may be left */
    void run(std::function<void()> test, bool clean = true) {
        os.run([&] {
            os.threads(sched);
            test();
            for (Program &p : programs)
                if (p.open && !p.closing) p.close();
            if (!clean) return;
            for (Program &p : programs)
                if (p.open) os.wait_for([&] { return p.gone.load(); }, 60 * kSecond, "the end of a connection");
            os.wait_for([&] { return !os.events_left(); }, kSecond, "the end of the events");
            g57_counters c{};
            sched.counters(c);
            MUST(!c.programs && !c.connections && !c.queues && !c.bytes);
            sched.halt();
        });
        if (!clean) return;
        for (Memory *m : surface_memory) release(os, m->object);
        for (Program &p : programs)
            for (Track &t : p.tracks)
                if (t.work) release(os, t.work->object), t.work = nullptr;
        MUST(model.dark());
        kernel.destroy();
        model.give_back(dummy_page);
        os.nothing_left();
    }
};

Error Program::start(uintptr_t task, uint32_t rights) {
    MUST(space.init(w.os, 40));
    space.lock.rank = 1;
    c.task = task, c.space = &space, c.rights = rights;
    const Error e = w.sched.connect(c);
    if (e != Error::Ok) space.destroy();
    open = e == Error::Ok;
    return e;
}
Queue *Program::queue(uint32_t level, Error *error) {
    Queue *const q = w.os.make<Queue>(Kind::Queue, sizeof(Queue));
    q->level = level, q->page = &w.more(w.pages);
    const Error e = w.sched.queue_open(c, *q);
    if (error) *error = e;
    if (e != Error::Ok) return release(w.os, q->object), nullptr;
    return queues.push_back(q), q;
}
Timeline *Program::timeline() {
    Timeline *const t = w.os.make<Timeline>(Kind::Timeline, sizeof(Timeline));
    t->copy = &w.more(w.values);
    if (w.sched.timeline_open(c, *t) != Error::Ok) return release(w.os, t->object), nullptr;
    return timelines.push_back(t), t;
}
Memory *Program::memory(uint64_t bytes, uint32_t cpu) {
    Memory *const m = w.os.make_memory(bytes, cpu);
    MUST(space.reserve(m->range, place, bytes, false) == Error::Ok);
    place += bytes + kPageBytes; /* a page without anything between all */
    const auto pages = w.os.pages_of(m->object);
    if (space.enter(m->range, 0, pages.data(), uint32_t(pages.size()), Access::Write) != Error::Ok) return space.cancel(m->range) ? release(w.os, m->object) : w.os.wake_finisher(), nullptr;
    w.os.belongs(m->range, c);
    return memories.push_back(m), m;
}
Heap *Program::heap(uint64_t bytes) {
    Heap *const h = w.os.make_heap(bytes);
    place = (place + 2 * kMB - 1) & ~(2 * kMB - 1);
    MUST(space.reserve(h->range, place, bytes, true) == Error::Ok);
    place += bytes;
    w.os.belongs(h->range, c);
    return heaps.push_back(h), h;
}
Memory *Program::surface(uint32_t n) {
    Memory *const m = w.os.make<Memory>(Kind::Memory, sizeof(Memory));
    m->type = G57_DATA, m->cpu = G57_NO_CPU, m->gpu_writes = true, m->surface = &w.surfaces[n];
    MUST(space.reserve(m->range, place, kSurfaceBytes, false) == Error::Ok);
    place += kSurfaceBytes + kPageBytes;
    const auto pages = w.os.pages_of(w.surface_memory[n]->object);
    MUST(space.enter(m->range, 0, pages.data(), uint32_t(pages.size()), Access::Write) == Error::Ok);
    w.os.belongs(m->range, c);
    return surfaces.push_back(m), m;
}
void Program::retire(Range &r) {
    w.os.lock(w.sched.work);
    const uint64_t after = c.accepted;
    w.os.unlock(w.sched.work);
    space.retire(r, after);
    w.os.wake_finisher();
}
void Program::drop(Memory *m) {
    std::erase(memories, m);
    retire(m->range);
}
void Program::drop(Queue *q) {
    std::erase(queues, q);
    w.sched.queue_close(*q);
    release(w.os, q->object);
}
Submission *Program::make(Queue *q, const Kit &k) {
    const uint64_t size = sizeof(Submission) + k.items.size() * sizeof(Item) + (k.waits.size() + k.signals.size()) * sizeof(Point) +
                          k.surfaces.size() * sizeof(SurfaceUse) + k.ranges.size() * sizeof(CacheRange);
    Submission *const s = static_cast<Submission *>(w.os.allocate(size));
    s->bytes = size, s->connection = &c, s->queue = q, s->continues = k.continues;
    s->items = uint32_t(k.items.size()), s->waits = uint32_t(k.waits.size()), s->signals = uint32_t(k.signals.size());
    s->surfaces = uint32_t(k.surfaces.size()), s->ranges = uint32_t(k.ranges.size());
    s->item = reinterpret_cast<Item *>(s + 1), s->wait = reinterpret_cast<Point *>(s->item + s->items), s->signal = s->wait + s->waits;
    s->surface = reinterpret_cast<SurfaceUse *>(s->signal + s->signals), s->range = reinterpret_cast<CacheRange *>(s->surface + s->surfaces);
    std::copy(k.items.begin(), k.items.end(), s->item), std::copy(k.waits.begin(), k.waits.end(), s->wait);
    std::copy(k.signals.begin(), k.signals.end(), s->signal), std::copy(k.surfaces.begin(), k.surfaces.end(), s->surface);
    std::copy(k.ranges.begin(), k.ranges.end(), s->range);
    retain(q->object);
    for (const Item &i : k.items)
        if (i.heap) retain(i.heap->object);
    for (const Point &p : k.waits) retain(p.timeline->object);
    for (const Point &p : k.signals) retain(p.timeline->object);
    for (uint32_t i = 0; i < s->surfaces; ++i) s->surface[i].submission = s, s->surface[i].surface = s->surface[i].memory->surface, retain(s->surface[i].memory->object);
    for (const CacheRange &r : k.ranges) retain(r.memory->object);
    return s;
}
Error Program::submit(Submission *s, uint64_t *number) {
    uint64_t n = 0;
    const Error e = w.sched.submit(s, n);
    if (e != Error::Ok) drop_submission(w.os, s);
    if (number) *number = n;
    return e;
}
/* Writes the jobs of a submission into memory of its own: jobs in the first page, places to count in the second */
struct Writer {
    Program &p;
    Track t;
    uint32_t jobs = 0;
    Writer(Program &program, bool cached) : p(program) {
        t.work = p.memory(kWork, cached ? G57_CACHED : G57_WRITE_COMBINED);
        MUST(t.work);
        retain(t.work->object);
    }
    /* One chain of these, and its head */
    uint64_t chain(std::vector<Script> scripts) {
        const uint64_t head = t.work->range.first + jobs * kJobBytes;
        for (size_t i = 0; i < scripts.size(); ++i, ++jobs) {
            MUST(jobs < kJobs);
            Script s = scripts[i];
            if (s.tasks <= kTasks) s.count = t.work->range.first + kPageBytes + jobs * kTasks * 4, t.counted.push_back({jobs, s.tasks});
            const Job j = script_job(s, i + 1 < scripts.size() ? t.work->range.first + (jobs + 1) * kJobBytes : 0);
            p.w.os.write(*t.work, jobs * kJobBytes, j.data(), sizeof j);
        }
        return head;
    }
    Error submit(Queue *q, Kit k) {
        if (t.work->cpu == G57_CACHED) k.ranges.push_back({t.work, 0, kWork, G57_READS | G57_WRITES});
        for (const Point &s : k.signals) t.signals.push_back({s.timeline->event ? &static_cast<Os::Shared *>(s.timeline->event->of)->value : const_cast<uint64_t *>(s.timeline->copy), s.value});
        for (const Point &s : k.waits)
            if (s.timeline->object.kind == Kind::Timeline && !s.timeline->event) t.waits.push_back({const_cast<uint64_t *>(s.timeline->copy), s.value});
        t.surfaces = !k.surfaces.empty(), t.page = q->page, t.continues = k.continues;
        return p.submit(p.make(q, k), &t.number);
    }
    void give_up() { p.drop(t.work), release(p.w.os, t.work->object); }
};
Track &Program::chain(Queue *q, const Script &s, Kit k, bool cached) {
    Writer wr(*this, cached);
    k.items.push_back({G57_COMPUTE, false, ItemState::Blocked, false, nullptr, wr.chain({s}), 0, 0, 0});
    MUST(wr.submit(q, k) == Error::Ok);
    return tracks.emplace_back(std::move(wr.t));
}
/* The call makes its own copy */
static Error wait(World &w, Program &p, const Point *points, uint32_t n, bool all, uint64_t us) {
    std::vector<Point> copy(points, points + n);
    return w.sched.wait(p.c, copy.data(), n, all, us);
}
Error Program::wait(Queue *q, uint64_t number, uint64_t us, bool admitted) {
    const Point p = at(q, number, admitted);
    return ::wait(w, *this, &p, 1, true, us);
}
Timeline *Program::timeline(Os::Shared *e, Error *error) {
    Timeline *const t = w.os.make<Timeline>(Kind::Timeline, sizeof(Timeline));
    const Error r = w.sched.event_open(c, *t, w.os.retain_event(e));
    if (error) *error = r;
    if (r != Error::Ok) return release(w.os, t->object), nullptr;
    return timelines.push_back(t), t;
}
uint64_t Program::empty(Queue *q, Kit k) {
    uint64_t n = 0;
    MUST(submit(make(q, k), &n) == Error::Ok);
    return n;
}
/* What the record says, and each task once if it went well and at most once if not */
static void verify(World &w, Track &t, bool good_only = false) {
    const g57_record &r = record(t);
    MUST(__atomic_load_n(&r.number, __ATOMIC_ACQUIRE) == t.number);
    w.os.lock(w.sched.work), w.os.unlock(w.sched.work); /* the signals come in the same section, a moment later */
    if (good_only && r.result != t.expect) die("submission %llu ended with %u and not %u", (unsigned long long)t.number, r.result, t.expect);
    const bool turn = __atomic_load_n(&t.page->finished, __ATOMIC_ACQUIRE) >= t.number; /* signals wait for the earlier ones */
    w.os.lock(w.sched.work), w.os.unlock(w.sched.work);
    for (const auto &[value, least] : t.signals) MUST(!turn || __atomic_load_n(value, __ATOMIC_ACQUIRE) >= least);
    for (const Counted c : t.counted)
        for (uint32_t k = 0; t.work && k < c.tasks; ++k) {
            const uint32_t n = w.os.read<uint32_t>(*t.work, kPageBytes + (c.job * kTasks + k) * 4);
            if (r.result == G57_OK ? n != 1 : n > 1) die("task %u of job %u was done %u times (result %u)", k, c.job, n, r.result);
        }
    if (r.result == G57_OK) MUST(r.gpu_start <= r.gpu_end);
}
void Program::done(Track &t, uint64_t us) {
    until(w.os, [&] { return __atomic_load_n(&t.page->finished, __ATOMIC_ACQUIRE) >= t.number; }, us, 200, "the end of a submission");
    verify(w, t, true);
}
void Program::close_all_but_left() {
    closing = true;
    w.sched.close(c);
    for (Queue *q : queues) w.sched.queue_close(*q), release(w.os, q->object);
    for (Timeline *t : timelines) w.sched.timeline_close(*t), release(w.os, t->object);
    for (Memory *m : memories) retire(m->range);
    for (Memory *m : surfaces) retire(m->range);
    for (Heap *h : heaps) retire(h->range);
    queues.clear(), timelines.clear(), memories.clear(), surfaces.clear(), heaps.clear();
}
void Program::close(bool late_left) {
    close_all_but_left();
    if (late_left) w.os.nap(kSecond);
    w.sched.left(c);
}

/* ---- Cases ---- */

static Item compute(uint64_t head, uint64_t after = 0, bool after_earlier = false) { return {G57_COMPUTE, after_earlier, ItemState::Blocked, false, nullptr, head, 0, after, 0}; }
static constexpr uint32_t kHeapStep = 512 << 10;
/* A pass whose first chain writes into `tasks` places of the heap and whose fragment chain has to find just that */
static Item pass(Writer &wr, Heap *h, uint32_t tasks, uint32_t value, uint32_t us = 20) {
    Script first{.tasks = tasks, .us = us, .heap = h->range.first, .value = value, .heap_step = kHeapStep};
    Script fragment{.tasks = tasks, .us = us, .flags = Script::Expect, .step = kHeapStep, .read = h->range.first, .value = value};
    const uint64_t a = wr.chain({first}), b = wr.chain({fragment});
    return {G57_PASS, false, ItemState::Blocked, false, h, a, b, 0, 0};
}
static Script work(uint32_t tasks, uint32_t us, uint32_t flags = 0, uint32_t at = 0) { return {.tasks = tasks, .us = us, .at = at, .flags = flags}; }
#ifndef THREADS
static g57_counters counters(World &w) {
    g57_counters c{};
    return w.sched.counters(c), c;
}

static const char *g_only = ""; /* sched_test case WORDS */
static void each(const char *what, std::function<void(World &)> test, uint32_t seeds = 8, uint64_t rest = ~0ull) {
    if (!std::strstr(what, g_only)) return;
    for (uint32_t s = 1; s <= seeds; ++s) {
        World w(s, rest);
        g_repeat = std::string(what) + ", seed " + std::to_string(s);
        test(w);
    }
    check(true, what);
}

static void cases() {
    each("chains of one queue, an empty submission, signals and records", [](World &w) {
        w.run([&] {
            Program &p = w.program();
            MUST(p.start(1) == Error::Ok);
            Queue *q = p.queue(G57_NORMAL);
            Timeline *t = p.timeline();
            Track &a = p.chain(q, work(5, 10), {}, true), &b = p.chain(q, work(7, 10), {.signals = {{t, 5}}});
            uint64_t n = 0;
            MUST(p.submit(p.make(q, {.waits = {{t, 5}}, .signals = {{t, 9}}}), &n) == Error::Ok && n == 3);
            const Point end{t, 9};
            MUST(wait(w, p, &end, 1, true, ~0ull) == Error::Ok);
            MUST(t->value == 9 && *t->copy == 9 && q->page->finished == 3 && q->page->admitted == 3);
            p.done(a), p.done(b);
            MUST(q->page->record[3].number == 3 && q->page->record[3].result == G57_OK);
        });
    });
    each("parts of a submission wait for those that they name, 64 of them", [](World &w) {
        w.run([&] {
            Program &p = w.program();
            MUST(p.start(1) == Error::Ok);
            Queue *q = p.queue(G57_NORMAL);
            Memory *out = p.memory(kPageBytes);
            std::vector<Writer> wr;
            Kit k;
            for (uint32_t i = 0; i < 64; ++i) {
                if (i % 16 == 0) wr.emplace_back(p, false);
                Script s = work(1, 10);
                s.value = 77, s.write = out->range.first + i * 64;
                if (i) s.read = out->range.first + (i - 1) * 64, s.flags = Script::Expect;
                k.items.push_back(compute(wr.back().chain({s}), i ? 1ull << (i - 1) : 0));
            }
            MUST(wr[0].submit(q, k) == Error::Ok);
            p.done(p.tracks.emplace_back(wr[0].t));
            for (uint32_t i = 1; i < 4; ++i) wr[i].give_up();
        });
    });
    each("tiler memory comes piece by piece, and a heap is in one pass at a time, also within one submission", [](World &w) {
        w.run([&] {
            Program &p = w.program();
            MUST(p.start(1) == Error::Ok);
            Queue *q = p.queue(G57_NORMAL), *q2 = p.queue(G57_NORMAL);
            Heap *h = p.heap(8 * kMB);
            for (uint32_t round = 0; round < 3; ++round) {
                Writer a(p, false), b(p, true);
                Kit k, l;
                for (uint32_t i = 0; i < 4; ++i) k.items.push_back(pass(a, h, 16, 1000 * i + 1));
                for (uint32_t i = 0; i < 2; ++i) l.items.push_back(pass(b, h, 12, 7000 * i + 1));
                MUST(a.submit(q, k) == Error::Ok && b.submit(q2, l) == Error::Ok);
                p.tracks.push_back(a.t), p.tracks.push_back(b.t);
            }
            for (Track &t : p.tracks) p.done(t);
            MUST(!h->holder && w.os.pieces == 4 && counters(w).pieces == 4);
        });
    });
    each("a better level stops a chain, which goes on where it was", [](World &w) {
        w.run([&] {
            Program &p = w.program(), &d = w.program();
            MUST(p.start(1) == Error::Ok && d.start(2, G57_DISPLAY) == Error::Ok);
            Queue *q = p.queue(G57_BACKGROUND), *n = p.queue(G57_NORMAL), *hi = d.queue(G57_HIGHEST_PRIORITY);
            Track &slow = p.chain(q, work(200, 1000));
            for (uint32_t i = 0; i < 6; ++i) {
                w.os.nap(20000);
                const uint64_t from = w.os.now();
                Program &who = i & 1 ? d : p;
                Track &t = who.chain(i & 1 ? hi : n, work(3, 100));
                who.done(t);
                MUST(record(t).gpu_start < from + 8000); /* up to five tasks may come first */
            }
            MUST(!record(slow).number);
            p.done(slow);
            MUST(counters(w).stopped >= 6 && !counters(w).resets && !counters(w).hard_stops);
        });
    });
    each("a stopped chain goes on at the job where it was, and not at its first", [](World &w) {
        w.run([&] {
            Program &p = w.program();
            MUST(p.start(1) == Error::Ok);
            Writer wr(p, false);
            MUST(wr.submit(p.queue(G57_BACKGROUND), {.items = {compute(wr.chain({work(3, 100), work(200, 100)}))}}) == Error::Ok);
            Track &t = p.tracks.emplace_back(wr.t);
            w.os.nap(2000);
            Track &u = p.chain(p.queue(G57_NORMAL), work(20, 1000));
            w.os.nap(5000);
            MUST(counters(w).stopped == 1 && !record(u).number);
            const Job nothing{}; /* who reads the first one again finds no job */
            w.os.write(*wr.t.work, 0, nothing.data(), sizeof nothing);
            p.done(t), p.done(u);
        });
    });
    each("a stopped chain whose next job is nowhere ends, and the GPU never gets that address", [](World &w) {
        w.run([&] {
            Program &p = w.program();
            MUST(p.start(1) == Error::Ok);
            Queue *q = p.queue(G57_BACKGROUND), *n = p.queue(G57_NORMAL);
            uint32_t stopped_there = 0;
            for (uint32_t i = 0; i < 40; ++i) {
                Writer wr(p, false);
                const uint64_t head = wr.chain({work(3, 100)});
                Job j = script_job(work(3, 100), 0x81910dd74aee1596);
                w.os.write(*wr.t.work, 0, j.data(), sizeof j);
                MUST(wr.submit(q, {.items = {compute(head)}}) == Error::Ok);
                Track &t = p.tracks.emplace_back(wr.t);
                t.counted.clear();
                w.os.nap(250 + i * 2);
                p.done(p.chain(n, work(1, 10)));
                until(w.os, [&] { return record(t).number == t.number; }, kSecond, 200, "the end of a submission");
                MUST(result(t) == G57_JOB_FAULT || result(t) == G57_PAGE_FAULT);
                stopped_there += result(t) == G57_JOB_FAULT && record(t).status == 3;
            }
            MUST(stopped_there);
        });
    }, 4);
    each("equals take turns of 100 ms", [](World &w) {
        w.run([&] {
            Program *p[3];
            Track *t[3];
            for (uint32_t i = 0; i < 3; ++i) {
                p[i] = &w.program();
                MUST(p[i]->start(i + 1) == Error::Ok);
                t[i] = &p[i]->chain(p[i]->queue(G57_NORMAL), work(250, 2000));
            }
            for (uint32_t i = 0; i < 3; ++i) p[i]->done(*t[i]);
            uint64_t first = ~0ull, last = 0;
            for (Track *x : t) {
                first = std::min(first, record(*x).gpu_end), last = std::max(last, record(*x).gpu_end);
                MUST(record(*x).gpu_start < 1'000'000 + 260'000);
            }
            MUST(last - first < 300'000 && counters(w).stopped >= 9 && counters(w).stopped <= 15);
        });
    });
    each("turns go by time and not by number: short chains against a long one, 20 queues against one", [](World &w) {
        w.run([&] {
            Program &a = w.program(), &b = w.program();
            MUST(a.start(1) == Error::Ok && b.start(2) == Error::Ok);
            std::vector<std::pair<Queue *, uint64_t>> q;
            for (uint32_t i = 0; i < 20; ++i) {
                Queue *const x = a.queue(G57_NORMAL);
                for (uint32_t k = 0; k < 12; ++k) a.chain(x, work(40, 1000));
            }
            b.chain(b.queue(G57_NORMAL), work(2000, 1000));
            w.os.nap(3 * kSecond);
            /* By what has ended, as the account's time is also moved on for who comes late */
            double one = 0;
            for (Queue *x : a.queues) one += double(x->finished) * 40'000;
            const double two = 3 * kSecond - one;
            if (one / two > 1.4 || two / one > 1.4) die("%f against %f", one, two);
        });
    }, 3);
    each("who has waited long gets on, and holds up the display level by one short piece at a time", [](World &w) {
        w.run([&] {
            Program &d = w.program();
            MUST(d.start(100, G57_DISPLAY) == Error::Ok);
            Queue *hi = d.queue(G57_HIGHEST_PRIORITY);
            std::vector<Program *> low;
            for (uint32_t i = 0; i < 12; ++i) {
                low.push_back(&w.program());
                MUST(low.back()->start(i + 1) == Error::Ok);
                low.back()->chain(low.back()->queue(G57_BACKGROUND), work(4000, 500));
            }
            std::vector<Track *> t;
            uint64_t done = 0, before = ~0ull;
            const auto end = [&] { /* there is always a next one that is ready, so only an aged piece can come between */
                d.done(*t[done]);
                const g57_record &x = record(*t[done++]);
                if (x.gpu_start > before && x.gpu_start - before > 8000 + 5 * 500 + 1500) die("the display level waited %llu us", (unsigned long long)(x.gpu_start - before));
                before = x.gpu_end;
            };
            for (uint32_t i = 0; i < 700; ++i) {
                if (t.size() >= done + 40) end();
                t.push_back(&d.chain(hi, work(10, 500)));
            }
            while (done < t.size()) end();
            const uint64_t all = w.os.now() - 1'000'000;
            if (d.c.account->gpu_us * 100 < all * 85) die("the display level got %llu of %llu us", (unsigned long long)d.c.account->gpu_us, (unsigned long long)all);
            for (Program *p : low) MUST(p->c.account->gpu_us >= 4000);
            for (Program *p : low) p->close();
        });
    }, 2);
    each("5 s of GPU time count over all turns", [](World &w) {
        w.run([&] {
            Program &a = w.program(), &b = w.program();
            MUST(a.start(1) == Error::Ok && b.start(2) == Error::Ok);
            Track &t = a.chain(a.queue(G57_NORMAL), work(1 << 20, 1000)), &u = b.chain(b.queue(G57_NORMAL), work(2000, 1000));
            t.expect = G57_TOO_LONG;
            a.done(t), b.done(u);
            const uint64_t took = record(t).gpu_end - record(t).gpu_start;
            MUST(took > 6'800'000 && took < 7'400'000 && counters(w).stopped >= 20 && counters(w).hard_stops == 1 && !counters(w).resets);
        });
    }, 3);
    each("a submission of many chains that never end has 5 s in all", [](World &w) {
        w.run([&] {
            Program &a = w.program();
            MUST(a.start(1) == Error::Ok);
            Writer wr(a, false);
            Kit k;
            for (uint32_t i = 0; i < 16; ++i) k.items.push_back(compute(wr.chain({work(2000, 1000)})));
            MUST(wr.submit(a.queue(G57_NORMAL), k) == Error::Ok);
            Track &t = a.tracks.emplace_back(wr.t);
            t.expect = G57_TOO_LONG, a.done(t);
            MUST(record(t).gpu_end - record(t).gpu_start < 5'100'000 && record(t).item == 2);
        });
    }, 2);
    each("a chain that no stop ends: the GPU starts again after 5.5 s, and the next one is well", [](World &w) {
        w.run([&] {
            Program &a = w.program();
            MUST(a.start(1) == Error::Ok);
            Queue *q = a.queue(G57_NORMAL);
            Track &t = a.chain(q, work(9, 10, Script::Deaf, 4)), &u = a.chain(q, work(9, 10));
            t.expect = G57_TOO_LONG;
            a.done(t), a.done(u);
            MUST(counters(w).resets == 1 && record(t).gpu_end - record(t).gpu_start < 5'600'000);
        });
    });
    for (const uint32_t how : {uint32_t(Script::Endless), uint32_t(Script::Deaf)})
        each(how == Script::Deaf ? "the display level waits 2.5 s at most for a chain that no stop ends" : "the display level waits 2 s at most for an endless chain", [how](World &w) {
            w.run([&] {
                Program &a = w.program(), &d = w.program();
                MUST(a.start(1) == Error::Ok && d.start(2, G57_DISPLAY) == Error::Ok);
                Track &t = a.chain(a.queue(G57_NORMAL), work(9, 10, how, 4));
                t.expect = G57_TOO_LONG;
                w.os.nap(300'000);
                const uint64_t from = w.os.now();
                Track &u = d.chain(d.queue(G57_HIGHEST_PRIORITY), work(9, 10));
                d.done(u), a.done(t);
                MUST(record(u).gpu_start - from < (how == Script::Deaf ? 2'520'000 : 2'010'000) && record(u).gpu_start - from > 1'990'000);
            });
        });
    each("the display level waits 2 s at most for who writes its surface, and for who reads it", [](World &w) {
        w.make_surfaces(1);
        w.run([&] {
            Program &a = w.program(), &d = w.program();
            MUST(a.start(1) == Error::Ok && d.start(2, G57_DISPLAY) == Error::Ok);
            Memory *x = a.surface(0), *y = d.surface(0);
            Queue *q = a.queue(G57_NORMAL), *hi = d.queue(G57_HIGHEST_PRIORITY);
            for (const uint32_t access : {G57_WRITES, G57_READS}) {
                Track &t = a.chain(q, work(1 << 20, 1000), {.surfaces = {use(x, access)}});
                t.expect = G57_TOO_LONG;
                w.os.nap(300'000);
                const uint64_t from = w.os.now();
                Track &u = d.chain(hi, work(9, 10), {.surfaces = {use(y, G57_READS | (access ^ 3u))}});
                d.done(u), a.done(t);
                MUST(record(u).gpu_start - from < 2'020'000 && record(u).gpu_start - from > 1'990'000);
            }
        });
    }, 4);
    each("a good writer behind an endless chain is not blamed when the display level waits for it", [](World &w) {
        w.make_surfaces(1);
        w.run([&] {
            Program &a = w.program(), &b = w.program(), &d = w.program();
            MUST(a.start(1) == Error::Ok && b.start(3) == Error::Ok && d.start(2, G57_DISPLAY) == Error::Ok);
            Track &t = a.chain(a.queue(G57_NORMAL), work(9, 10, Script::Endless, 4));
            t.expect = G57_TOO_LONG;
            w.os.nap(1000);
            Track &v = b.chain(b.queue(G57_NORMAL), work(9, 1000), {.surfaces = {use(b.surface(0), G57_WRITES)}});
            Track &u = d.chain(d.queue(G57_HIGHEST_PRIORITY), work(9, 10), {.surfaces = {use(d.surface(0), G57_READS)}});
            d.done(u, 2'200'000), b.done(v), a.done(t);
        });
    });
    each("who waits for a point has no surface yet, so nobody waits for it", [](World &w) {
        w.make_surfaces(1);
        w.run([&] {
            Program &a = w.program(), &d = w.program();
            MUST(a.start(1) == Error::Ok && d.start(2) == Error::Ok);
            Timeline *t = a.timeline();
            Track &x = a.chain(a.queue(G57_NORMAL), work(3, 10), {.waits = {{t, 1}}, .surfaces = {use(a.surface(0), G57_WRITES)}}, true);
            w.os.nap(1000);
            Track &y = d.chain(d.queue(G57_NORMAL), work(3, 10), {.surfaces = {use(d.surface(0), G57_READS)}});
            d.done(y, 10'000);
            MUST(!x.page->admitted && !record(x).number);
            MUST(w.sched.signal(*t, 1) == Error::Ok);
            a.done(x, 10'000);
        });
    });
    each("faults hit only who makes them", [](World &w) {
        w.run([&] {
            Program &a = w.program(), &b = w.program();
            MUST(a.start(1) == Error::Ok && b.start(2) == Error::Ok);
            Queue *q = a.queue(G57_NORMAL), *r = b.queue(G57_NORMAL);
            uint64_t resets = 0;
            struct Kind { Script s; uint32_t result, status; };
            Script hole = work(9, 10);
            hole.read = 0x40, hole.step = 1 << 20;
            Script dead = work(9, 10);
            dead.end = 0x42, dead.at = 3;
            Script bus = dead, full = dead;
            bus.end = 0x48, full.end = 0x60;
            const Kind kinds[] = {{hole, G57_PAGE_FAULT, 0}, {work(9, 10, Script::Bus, 2), G57_PAGE_FAULT, 0}, {dead, G57_JOB_FAULT, 0x42}, {bus, G57_JOB_FAULT, 0x48}, {full, G57_HEAP_FULL, 0x60}};
            for (const Kind &k : kinds) {
                Track &t = a.chain(q, k.s), &next = a.chain(q, work(5, 10)), &other = b.chain(r, work(50, 100));
                t.expect = k.result;
                a.done(t), a.done(next), b.done(other);
                if (k.status) MUST(record(t).status == k.status);
                if (k.s.read) MUST(record(t).address == 0x40);
                resets += k.status == 0x48;
            }
            const g57_counters c = counters(w);
            MUST(c.resets >= resets && c.resets == c.bus_faults && c.faults >= 5);
        });
    }, 20);
    each("a fault left over from a chain that is gone is nobody's", [](World &w) {
        w.run([&] {
            Program &a = w.program(), &b = w.program();
            MUST(a.start(1) == Error::Ok && b.start(2) == Error::Ok);
            a.done(a.chain(a.queue(G57_NORMAL), work(5, 10)));
            Track &t = b.chain(b.queue(G57_NORMAL), work(20, 1000));
            w.os.nap(2000);
            MUST(a.c.place && b.c.place && !record(t).number);
            w.model.late_fault(a.c.place, 0x40);
            b.done(t), a.done(a.chain(a.queues[0], work(5, 10)));
            MUST(!counters(w).faults && !counters(w).resets);
        });
    });
    each("no memory for the tiler: an error after 100 ms, nobody else waits longer, and the heap can be used again", [](World &w) {
        w.run([&] {
            Program &a = w.program(), &b = w.program();
            MUST(a.start(1) == Error::Ok && b.start(2) == Error::Ok);
            Queue *q = a.queue(G57_NORMAL), *r = b.queue(G57_NORMAL);
            for (const bool slow : {true, false}) {
                Heap *h = a.heap(4 * kMB);
                slow ? void(w.os.slow_pieces = 300'000) : void(w.os.pieces_fail_at = 1);
                Writer wr(a, false), again(a, false);
                MUST(wr.submit(q, {.items = {pass(wr, h, 8, 1)}}) == Error::Ok);
                Track &t = a.tracks.emplace_back(wr.t);
                t.expect = G57_NO_MEMORY;
                w.os.nap(5000);
                Track &other = b.chain(r, work(5, 10));
                b.done(other, 110'000), a.done(t);
                w.os.nap(400'000), w.os.slow_pieces = 0;
                MUST(again.submit(q, {.items = {pass(again, h, 8, 1)}}) == Error::Ok);
                a.done(a.tracks.emplace_back(again.t));
            }
        });
    });
    each("a connection closes while the grower is busy for it, with left() before and after the end on the GPU", [](World &w) {
        w.run([&] {
            for (uint32_t i = 0; i < 6; ++i) {
                Program &a = w.program();
                MUST(a.start(1) == Error::Ok);
                Heap *h = a.heap(4 * kMB);
                w.os.slow_pieces = 30'000;
                Writer wr(a, false);
                MUST(wr.submit(a.queue(G57_NORMAL), {.items = {pass(wr, h, 8, 1)}}) == Error::Ok);
                a.tracks.push_back(wr.t);
                w.os.wait_for([&] { return w.os.in_piece.load(); }, kSecond);
                w.os.nap(i * 7000);
                a.close(i & 1);
                w.os.wait_for([&] { return a.gone.load(); }, 2 * kSecond);
                MUST(!w.os.in_piece);
            }
        });
    });
    each("closing stops what runs, wakes who waits, and lets others have the surface only after that", [](World &w) {
        w.make_surfaces(1);
        w.run([&] {
            Program &a = w.program(), &b = w.program();
            MUST(a.start(1) == Error::Ok && b.start(2) == Error::Ok);
            Queue *q = a.queue(G57_NORMAL);
            Timeline *t = a.timeline();
            Track &x = a.chain(q, work(9, 10, Script::Deaf, 4), {.signals = {{t, 3}}, .surfaces = {use(a.surface(0), G57_WRITES)}});
            Track &y = b.chain(b.queue(G57_NORMAL), work(9, 10), {.surfaces = {use(b.surface(0), G57_READS)}});
            Error e = Error::Ok;
            retain(q->object);
            const uint32_t waiter = w.os.spawn("waiter", [&] { e = a.wait(q, 1); });
            w.os.nap(50'000);
            const uint64_t from = w.os.now();
            w.sched.close(a.c);
            w.os.join(waiter);
            MUST(e == Error::Closed && w.os.now() - from < 1000);
            release(w.os, q->object);
            uint64_t n;
            MUST(a.submit(a.make(q, {}), &n) == Error::Closed && w.sched.signal(*t, 7) == Error::Closed);
            a.close();
            b.done(y);
            MUST(record(y).gpu_start > from + 499'000 && record(y).gpu_start < from + 510'000);
            w.os.wait_for([&] { return a.gone.load(); }, kSecond);
            MUST(result(x) == G57_CANCELLED && *x.signals[0].first == 3);
        });
    });
    each("a closed queue cancels what waits for a point, and the rest runs to its end", [](World &w) {
        w.run([&] {
            Program &a = w.program();
            MUST(a.start(1) == Error::Ok);
            Queue *q = a.queue(G57_NORMAL);
            Timeline *t = a.timeline(), *u = a.timeline();
            Track &x = a.chain(q, work(50, 1000)), &y = a.chain(q, work(5, 10), {.waits = {{t, 1}}, .signals = {{u, 1}}}, true), &z = a.chain(q, work(5, 10));
            y.expect = z.expect = G57_CANCELLED;
            w.os.nap(1000);
            a.drop(q);
            const Point p{u, 1};
            w.os.nap(10'000);
            MUST(record(y).number == 2 && !u->value && !record(x).number); /* over at once, but its signal has to wait for the first */
            MUST(wait(w, a, &p, 1, true, 100'000) == Error::Ok && record(x).number);
            a.done(x), a.done(y), a.done(z);
        });
    });
    each("a queue or a connection that closes while another thread is in submit() takes nothing more", [](World &w) {
        w.make_surfaces(1);
        w.run([&] {
            for (const bool all : {false, true}) {
                Program &a = w.program();
                MUST(a.start(1) == Error::Ok);
                Queue *q = a.queue(G57_NORMAL);
                Writer wr(a, false);
                SurfaceUse u{};
                u.memory = a.surface(0), u.access = G57_WRITES;
                Submission *const s = a.make(q, {.items = {compute(wr.chain({work(5, 10)}))}, .surfaces = {u}});
                w.os.meanwhile = [&] { all ? w.sched.close(a.c) : w.sched.queue_close(*q); };
                MUST(a.submit(s) == Error::Closed && !q->accepted);
                release(w.os, wr.t.work->object);
            }
        });
    });
    each("what the CPU has written stays if the GPU never began", [](World &w) {
        w.run([&] {
            Program &a = w.program();
            MUST(a.start(1) == Error::Ok);
            Queue *q = a.queue(G57_NORMAL);
            Memory *m = a.memory(4 * kMB, G57_CACHED);
            Track &x = a.chain(q, work(5, 10), {.waits = {{a.timeline(), 1}}, .ranges = {{m, 0, 4 * kMB, G57_READS | G57_WRITES}}});
            x.expect = G57_CANCELLED;
            const uint64_t forgets = w.os.forgets;
            a.drop(q), a.done(x);
            MUST(w.os.forgets == forgets);
        });
    });
    each("waiting: any, all, time, a signal to the thread", [](World &w) {
        w.run([&] {
            Program &a = w.program();
            MUST(a.start(1) == Error::Ok);
            Timeline *t = a.timeline(), *u = a.timeline();
            const Point p[] = {{t, 1}, {u, 1}};
            MUST(wait(w, a, p, 2, false, 0) == Error::TimedOut);
            const uint64_t from = w.os.now();
            MUST(wait(w, a, p, 2, false, 5000) == Error::TimedOut && w.os.now() - from >= 5000 && w.os.now() - from < 6000);
            Error any = Error::Busy, all = Error::Busy, killed = Error::Busy;
            const uint32_t one = w.os.spawn("any", [&] { any = wait(w, a, p, 2, false, ~0ull); });
            const uint32_t two = w.os.spawn("all", [&] { all = wait(w, a, p, 2, true, ~0ull); });
            const uint32_t three = w.os.spawn("killed", [&] { killed = wait(w, a, p, 2, true, ~0ull); });
            w.os.nap(100), w.os.abort(three), w.os.join(three);
            MUST(killed == Error::Aborted);
            MUST(w.sched.signal(*u, 1) == Error::Ok);
            w.os.join(one);
            MUST(any == Error::Ok && all == Error::Busy);
            MUST(w.sched.signal(*u, 0) == Error::Ok && u->value == 1 && w.sched.signal(*t, 4) == Error::Ok);
            w.os.join(two);
            MUST(all == Error::Ok);
        });
    });
    each("limits and rights", [](World &w) {
        w.run([&] {
            Program &a = w.program();
            MUST(a.start(1) == Error::Ok);
            Error e;
            MUST(!a.queue(G57_HIGHEST_PRIORITY, &e) && e == Error::NotAllowed);
            Queue *q = a.queue(G57_NORMAL);
            Timeline *t = a.timeline();
            uint64_t n = 0;
            const uint64_t before = counters(w).bytes;
            for (uint32_t k = 0; k < kQueues; ++k, q = a.queues.size() < kQueues ? a.queue(G57_BACKGROUND) : q) {
                for (uint32_t i = 0; i < G57_UNFINISHED; ++i) MUST(a.submit(a.make(q, {.waits = {{t, 1}}}), &n) == Error::Ok && n == i + 1);
                MUST(a.submit(a.make(q, {})) == Error::NoResources);
            }
            MUST(counters(w).bytes - before == G57_UNFINISHED_ALL * (sizeof(Submission) + sizeof(Point)));
            MUST(w.sched.signal(*t, 1) == Error::Ok);
            w.os.wait_for([&] { return counters(w).bytes == before; }, kSecond);
            MUST(a.submit(a.make(q, {})) == Error::Ok);
            while (a.queues.size() < kQueues) MUST(a.queue(G57_BACKGROUND));
            MUST(!a.queue(G57_NORMAL, &e) && e == Error::NoResources);
            for (uint32_t i = 1; i < kConnections; ++i) MUST(w.program().start(1) == Error::Ok);
            const uint64_t asked = w.os.now();
            MUST(w.program().start(1) == Error::NoResources && w.program().start(2) == Error::Ok);
            MUST(w.os.now() - asked < 10'000); /* none of them is closing, so nobody waits */
            MUST(w.programs[1].c.account == a.c.account && !w.programs[1].queue(G57_NORMAL));
            const g57_counters c = counters(w);
            MUST(c.programs == 2 && c.connections == 9 && c.queues == 64);
            const uint64_t one = 1ull << 39;
            Account &acc = *a.c.account, &other = *w.programs.back().c.account;
            MUST(w.sched.charge(acc, one + 1) == Error::NoResources && w.sched.charge(acc, ~0ull) == Error::NoResources);
            MUST(w.sched.charge(acc, one) == Error::Ok && w.sched.charge(acc, 1) == Error::NoResources && w.sched.charge(other, one) == Error::Ok);
            MUST(w.sched.charge(*w.programs.back().c.account, 1) == Error::NoResources);
            w.sched.discharge(acc, one), w.sched.discharge(other, one);
            Program &theirs = *std::find_if(w.programs.begin(), w.programs.end(), [](Program &p) { return p.open && p.c.task == 2; });
            theirs.close_all_but_left();
            const uint64_t again = w.os.now();
            MUST(w.program().start(1) == Error::NoResources && w.os.now() - again < 10'000); /* it isn't ours that closes */
            w.sched.left(theirs.c);
        });
    }, 2);
    for (const int how : {0, 1, 2, 3, 4})
        each(how == 0   ? "a connection opens as soon as a closed one is gone"
             : how == 1 ? "for two threads at once there is only one place"
             : how == 2 ? "opening ends with the thread"
             : how == 3 ? "and with the GPU"
                        : "and after two seconds", [=](World &w) {
            w.run([&] {
                for (uint32_t i = 0; i < kConnections; ++i) MUST(w.program().start(1) == Error::Ok);
                Program &old = w.programs[3], &a = w.program(), &b = w.program();
                (void)old.chain(old.queue(G57_NORMAL), work(100, 1000));
                w.os.nap(500);
                old.close_all_but_left();
                Error got[2] = {Error::Busy, Error::Busy};
                const uint64_t began = w.os.now();
                const uint32_t one = w.os.spawn("opens", [&] { got[0] = a.start(1); }), two = how == 1 ? w.os.spawn("opens too", [&] { got[1] = b.start(1); }) : 0;
                w.os.nap(30'000);
                MUST(!a.open && !b.open);
                if (how < 2) w.sched.left(old.c);
                if (how == 2) w.os.abort(one);
                if (how == 3) w.sched.halt();
                if (how == 1) {
                    w.os.join(two); /* all eight are open again, and nobody is closing */
                }
                w.os.join(one);
                const uint64_t took = w.os.now() - began;
                if (how == 1 && got[0] != Error::Ok) std::swap(got[0], got[1]);
                MUST(got[0] == (how < 2 ? Error::Ok : how == 2 ? Error::Aborted : how == 3 ? Error::Gone : Error::Busy) && (how != 1 || got[1] == Error::NoResources));
                MUST(how == 4 ? took >= 2'000'000 && took < 2'200'000 : took < 200'000);
                if (how >= 2) w.sched.left(old.c);
            });
        }, 4);
    each("an account stays until its last byte is given back", [](World &w) {
        w.run([&] {
            Program &a = w.program();
            MUST(a.start(1) == Error::Ok && w.sched.charge(*a.c.account, 100) == Error::Ok);
            Account &acc = *a.c.account;
            a.close();
            w.os.wait_for([&] { return a.gone.load(); }, kSecond);
            MUST(w.program().start(1) == Error::Ok && w.programs.back().c.account != &acc);
            w.sched.discharge(acc, 100);
        });
    });
    each("an address space gives no answer: the chain of somebody else stops, the GPU starts again, and it goes on", [](World &w) {
        w.run([&] {
            Program &a = w.program(), &b = w.program();
            MUST(a.start(1) == Error::Ok && b.start(2) == Error::Ok);
            Memory *m = b.memory(kPageBytes);
            b.done(b.chain(b.queue(G57_NORMAL), work(2, 10)));
            Track &t = a.chain(a.queue(G57_NORMAL), work(250, 1000));
            w.os.nap(5000);
            w.model.silent_commands = 1;
            b.drop(m);
            a.done(t);
            MUST(counters(w).resets == 1 && counters(w).stopped == 1 && !w.model.silent_commands);
        });
    });
    each("and if that one doesn't stop it is lost", [](World &w) {
        w.run([&] {
            Program &a = w.program(), &b = w.program();
            MUST(a.start(1) == Error::Ok && b.start(2) == Error::Ok);
            Memory *m = b.memory(kPageBytes);
            b.done(b.chain(b.queue(G57_NORMAL), work(2, 10)));
            Track &t = a.chain(a.queue(G57_NORMAL), work(9, 10, Script::Endless, 3));
            t.expect = G57_LOST;
            w.os.nap(5000);
            w.model.silent_commands = 1;
            b.drop(m);
            a.done(t, 400'000);
            MUST(counters(w).resets == 1);
        });
    });
    each("shutdown while a chain runs that no stop ends", [](World &w) {
        w.run([&] {
            Program &a = w.program();
            MUST(a.start(1) == Error::Ok);
            Queue *q = a.queue(G57_NORMAL);
            Timeline *t = a.timeline();
            Track &x = a.chain(q, work(9, 10, Script::Deaf, 4));
            x.expect = G57_GPU_GONE;
            Error e = Error::Ok;
            const uint32_t waiter = w.os.spawn("waiter", [&] { const Point p{t, 1}; e = wait(w, a, &p, 1, true, ~0ull); });
            w.os.nap(1000);
            const uint64_t from = w.os.now();
            w.sched.halt();
            MUST(w.model.dark() && w.os.now() - from < 700'000);
            w.os.join(waiter), a.done(x);
            MUST(e == Error::Gone && a.submit(a.make(q, {})) == Error::Gone && w.program().start(5) == Error::Gone);
        });
    });
    each("no reset gets an answer: everything ends, and without power everything is given back", [](World &w) {
        w.run([&] {
            Program &a = w.program(), &b = w.program();
            MUST(a.start(1) == Error::Ok && b.start(2) == Error::Ok);
            Timeline *t = b.timeline();
            Track &x = a.chain(a.queue(G57_NORMAL), work(9, 10, Script::Deaf, 4)), &y = b.chain(b.queue(G57_NORMAL), work(9, 10), {.waits = {{t, 1}}, .signals = {{t, 2}}}, true);
            x.expect = G57_TOO_LONG, y.expect = G57_GPU_GONE;
            w.os.nap(1000);
            w.model.silent_resets[1] = w.model.silent_resets[2] = 2;
            a.done(x), b.done(y);
            MUST(w.model.dark() && b.submit(b.make(b.queues[0], {})) == Error::Gone);
        });
    });
    each("the power can't go off either: everything ends, and no page that the GPU may reach is given back", [](World &w) {
        w.run([&] {
            Program &a = w.program(), &b = w.program();
            MUST(a.start(1) == Error::Ok && b.start(2) == Error::Ok);
            Track &y = b.chain(b.queue(G57_NORMAL), work(9, 10));
            b.done(y);
            Track &x = a.chain(a.queue(G57_NORMAL), work(9, 10, Script::Deaf, 4));
            x.expect = G57_TOO_LONG;
            w.model.silent_resets[1] = w.model.silent_resets[2] = 9, w.os.refuse_off = true;
            w.os.wait_for([&] { return __atomic_load_n(&x.page->finished, __ATOMIC_ACQUIRE) == 1; }, 10 * kSecond);
            MUST(result(x) == x.expect);
            Memory *m = a.memories[0];
            retain(m->object);
            a.close(), b.close();
            w.os.nap(kSecond);
            MUST(!a.gone && !b.gone && m->object.references == 3); /* two are ours, and its handle's is still there */
            w.sched.halt();
        }, false);
    }, 4);
    each("the power goes when there is nothing to do, and comes again", [](World &w) {
        w.run([&] {
            Program &a = w.program(), &b = w.program();
            MUST(a.start(1) == Error::Ok && b.start(2) == Error::Ok);
            MUST(w.model.dark());
            for (uint32_t i = 0; i < 10; ++i) {
                Program &p = i & 1 ? a : b;
                p.done(p.chain(p.queue(G57_NORMAL), work(5, 10)));
                MUST(!w.model.dark());
                w.os.nap(9000);
                MUST(!w.model.dark());
                w.os.nap(3000);
                MUST(w.model.dark() && !w.os.is_busy);
                p.drop(p.memories[0]);
            }
            MUST(counters(w).power_offs == 10 && !counters(w).resets);
        });
    }, 8, 10'000);
    each("the power comes at the second try", [](World &w) {
        w.run([&] {
            Program &a = w.program();
            MUST(a.start(1) == Error::Ok);
            w.os.power_fails = 1;
            a.done(a.chain(a.queue(G57_NORMAL), work(5, 10)));
        });
    });
    each("a connection closes while the finisher is in the middle of a large range", [](World &w) {
        w.run([&] {
            for (uint32_t i = 0; i < 24; ++i) {
                Program &a = w.program();
                MUST(a.start(1) == Error::Ok);
                Queue *q = a.queue(G57_NORMAL);
                Timeline *t = a.timeline();
                Memory *m = a.memory(4 * kMB, G57_CACHED);
                Kit k{.waits = {{t, 1}}, .ranges = {{m, 64, 4 * kMB - 64, G57_READS | G57_WRITES}}};
                Track &x = a.chain(q, work(5, 10), k);
                MUST(w.sched.signal(*t, 1) == Error::Ok);
                const uint64_t cleans = w.os.cleans, forgets = w.os.forgets;
                if (i < 12) w.os.wait_for([&] { return w.os.cleans >= cleans + i; }, kSecond);
                else w.os.wait_for([&] { return w.os.forgets >= forgets + i - 11; }, kSecond);
                a.close();
                w.os.wait_for([&] { return a.gone.load(); }, kSecond);
                verify(w, x);
            }
        });
    }, 4);
    each("forget() from another thread, with and without a place in the GPU", [](World &w) {
        w.run([&] {
            Program &a = w.program();
            MUST(a.start(1) == Error::Ok);
            MUST(w.sched.forget(a.c, a.place, a.place + 99) == Error::Ok);
            a.chain(a.queue(G57_NORMAL), work(100, 100));
            w.os.nap(2000);
            MUST(a.c.place && w.sched.forget(a.c, a.place, a.place + 99) == Error::Ok);
        });
    });
    each("twelve programs in seven address spaces, and pages that come and go", [](World &w) {
        w.run([&] {
            for (uint32_t i = 0; i < 12; ++i) MUST(w.program().start(i + 1) == Error::Ok && w.programs.back().queue(i % 2));
            for (uint32_t round = 0; round < 4; ++round) {
                for (Program &p : w.programs) p.chain(p.queues[0], work(4, 50), {}, round & 1);
                for (Program &p : w.programs) p.done(p.tracks.back()), p.drop(p.memories[0]);
            }
        });
    });

    each("a queue is a point: who waits for a number begins after all before it have ended", [](World &w) {
        w.make_surfaces(1);
        w.run([&] {
            Program &o = w.program(), &p = w.program();
            MUST(o.start(1) == Error::Ok && p.start(2) == Error::Ok);
            Queue *q = p.queue(G57_NORMAL), *r = p.queue(G57_NORMAL);
            Track &other = o.chain(o.queue(G57_NORMAL), work(1000, 1000), {.surfaces = {use(o.surface(0), G57_WRITES)}});
            Track &c = p.chain(r, work(5, 10), {.waits = {at(q, 2)}}); /* before the queue has given that number */
            Track &a = p.chain(q, work(50, 1000), {.surfaces = {use(p.surface(0), G57_READS)}});
            Track &b = p.chain(q, work(5, 10));
            until(w.os, [&] { return __atomic_load_n(&record(b).number, __ATOMIC_ACQUIRE) == 2; }, kSecond, 200, "the second");
            w.os.nap(20'000);
            MUST(!a.page->finished && !c.page->admitted);
            p.done(c);
            MUST(record(c).gpu_start >= record(a).gpu_end && record(c).gpu_start >= record(b).gpu_end);
            p.done(a), p.done(b), o.done(other);
        });
    }, 4);
    each("signals come in the order of the queue, and with them nothing else is held back", [](World &w) {
        w.make_surfaces(1);
        w.run([&] {
            Program &o = w.program(), &p = w.program();
            MUST(o.start(1) == Error::Ok && p.start(2) == Error::Ok);
            Queue *q = p.queue(G57_NORMAL);
            Timeline *t = p.timeline(), *u = p.timeline();
            Track &other = o.chain(o.queue(G57_NORMAL), work(300, 1000), {.surfaces = {use(o.surface(0), G57_WRITES)}});
            Track &a = p.chain(q, work(5, 10), {.signals = {{t, 1}}, .surfaces = {use(p.surface(0), G57_READS)}});
            Track &b = p.chain(q, work(5, 10), {.signals = {{t, 2}, {u, 1}}}), &c = p.chain(q, work(5, 10), {.signals = {{t, 3}}});
            Memory *const held = b.work;
            until(w.os, [&] { return __atomic_load_n(&record(c).number, __ATOMIC_ACQUIRE) == 3; }, kSecond, 200, "the third");
            MUST(record(b).number == 2 && !t->value && !u->value && !a.page->finished);
            p.drop(held); /* its pages can go already */
            w.os.nap(20'000);
            MUST(!record(a).number);
            uint64_t seen = 0;
            while (seen < 3) {
                const Point next{t, seen + 1};
                MUST(wait(w, p, &next, 1, true, ~0ull) == Error::Ok);
                w.os.lock(w.sched.work);
                const uint64_t value = t->value, finished = q->finished;
                w.os.unlock(w.sched.work);
                MUST(value > seen && finished >= value);
                seen = value;
            }
            MUST(u->value == 1);
            p.done(a), p.done(c), o.done(other);
            MUST(result(b) == G57_OK);
        });
    });
    each("a signal is never there before its submission and all before it are", [](World &w) {
        w.run([&] {
            Program &p = w.program();
            MUST(p.start(1) == Error::Ok);
            Queue *q = p.queue(G57_NORMAL);
            Timeline *t = p.timeline();
            Memory *m = p.memory(8 * kMB, G57_CACHED);
            Track &a = p.chain(q, work(20, 100), {.signals = {{t, 1}}, .ranges = {{m, 0, 8 * kMB, G57_WRITES}}});
            Writer wr(p, false);
            MUST(wr.submit(q, {.items = {compute(wr.chain({work(1, 1)}), 0, true)}, .signals = {{t, 2}}}) == Error::Ok);
            Track &b = p.tracks.emplace_back(wr.t);
            const Point one{t, 1};
            MUST(wait(w, p, &one, 1, true, ~0ull) == Error::Ok && __atomic_load_n(&q->page->finished, __ATOMIC_ACQUIRE) >= 1);
            p.done(a), p.done(b);
        });
    }, 6);
    each("a submission without items empties the caches of what those before it wrote", [](World &w) {
        w.make_surfaces(1);
        w.run([&] {
            Program &p = w.program();
            MUST(p.start(1) == Error::Ok);
            Queue *q = p.queue(G57_NORMAL);
            Memory *m = p.memory(kPageBytes, G57_CACHED);
            w.os.write(*m, 192, uint32_t{1});
            p.empty(q, {.ranges = {{m, 192, 64, G57_READS}}});
            Script s = work(4, 1000); /* the fourth task writes there */
            s.write = m->range.first, s.value = 77;
            Memory *const both = p.surface(0);
            Track &other = p.chain(p.queue(G57_NORMAL), work(2, 1000), {.surfaces = {use(both, G57_WRITES)}}), &a = p.chain(q, s, {.surfaces = {use(both, G57_READS)}}); /* which has to wait */
            const uint64_t last = p.empty(q, {.ranges = {{m, 0, kPageBytes, G57_WRITES}}});
            w.os.nap(500);
            MUST(w.os.read<uint32_t>(*m, 192) == 1 && a.page->finished < a.number); /* so the CPU has it in its cache again while the GPU works */
            MUST(p.wait(q, last) == Error::Ok);
            MUST(w.os.read<uint32_t>(*m, 192) == 80);
            p.done(other), p.done(a);
        });
    });
    each("waiting until a submission is admitted", [](World &w) {
        w.run([&] {
            Program &p = w.program();
            MUST(p.start(1) == Error::Ok);
            Queue *q = p.queue(G57_NORMAL);
            Timeline *t = p.timeline();
            Track &a = p.chain(q, work(100, 1000)), &b = p.chain(q, work(5, 10), {.waits = {{t, 1}}}), &c = p.chain(q, work(5, 10));
            MUST(p.wait(q, 1, 0, true) == Error::Ok && p.wait(q, 2, 2000, true) == Error::TimedOut);
            Error e = Error::Busy;
            const uint32_t waiter = w.os.spawn("waiter", [&] { e = p.wait(q, 3, ~0ull, true); });
            w.os.nap(2000);
            MUST(w.sched.signal(*t, 1) == Error::Ok);
            w.os.join(waiter);
            MUST(e == Error::Ok && !a.page->finished);
            e = Error::Busy; /* and of one that comes later, when nothing else happens */
            const uint32_t early = w.os.spawn("early", [&] { e = p.wait(q, 4, ~0ull, true); });
            p.done(a), p.done(b), p.done(c);
            w.os.nap(2000);
            MUST(e == Error::Busy);
            Track &d = p.chain(q, work(100, 1000));
            w.os.nap(2000);
            MUST(e == Error::Ok && !record(d).number);
            w.os.join(early), p.done(d);
        });
    });
    each("a further part begins after the one before it, and a queue's others don't wait for that", [](World &w) {
        w.make_surfaces(1);
        w.run([&] {
            Program &o = w.program(), &p = w.program();
            MUST(o.start(1) == Error::Ok && p.start(2) == Error::Ok);
            Queue *q = p.queue(G57_NORMAL);
            Track &other = o.chain(o.queue(G57_NORMAL), work(300, 1000), {.surfaces = {use(o.surface(0), G57_WRITES)}});
            Track &a = p.chain(q, work(20, 100), {.surfaces = {use(p.surface(0), G57_READS)}, .continues = true}); /* the first of a queue is a good one */
            Track &b = p.chain(q, work(20, 100), {.continues = true}), &c = p.chain(q, work(20, 100));
            p.done(c), p.done(a), p.done(b), o.done(other);
            MUST(record(b).gpu_start >= record(a).gpu_end && record(c).gpu_start < record(a).gpu_start);
            Track &d = p.chain(q, work(5, 10), {.continues = true}); /* long after */
            p.done(d);
        });
    });
    each("what continues one that failed is cancelled, and its signals come all the same", [](World &w) {
        w.run([&] {
            Program &p = w.program();
            MUST(p.start(1) == Error::Ok);
            Queue *q = p.queue(G57_NORMAL);
            Timeline *t = p.timeline();
            Script bad = work(9, 1000);
            bad.end = 0x42, bad.at = 8;
            Track &a = p.chain(q, bad), &b = p.chain(q, work(5, 10), {.signals = {{t, 1}}, .continues = true});
            Track &c = p.chain(q, work(5, 10), {.signals = {{t, 2}}, .continues = true}, true);
            a.expect = G57_JOB_FAULT, b.expect = c.expect = G57_CANCELLED;
            p.done(a, 20'000), p.done(b, 1000), p.done(c, 1000);
            MUST(t->value == 2 && p.wait(q, 3, 0, true) == Error::Ok);
            Track &d = p.chain(q, work(5, 10), {.signals = {{t, 3}}, .continues = true}), &e = p.chain(q, work(5, 10));
            d.expect = G57_CANCELLED;
            p.done(d), p.done(e), p.done(p.chain(q, work(5, 10), {.continues = true}));
        });
    });
    for (const bool gone : {false, true})
        each(gone ? "what continues one that failed waits for its points all the same, also if that one is long gone" : "what continues one that failed waits for its points all the same", [=](World &w) {
            w.make_surfaces(1);
            w.run([&] {
                Program &p = w.program(), &o = w.program();
                MUST(p.start(1) == Error::Ok && o.start(2) == Error::Ok);
                Queue *q = p.queue(G57_NORMAL), *q2 = p.queue(G57_NORMAL);
                Timeline *first = p.timeline(), *second = p.timeline(), *t = p.timeline();
                Script bad = work(9, 1000);
                bad.end = 0x42, bad.at = 8;
                Track &a = p.chain(q, bad);
                a.expect = G57_JOB_FAULT;
                if (gone) p.done(a), w.os.nap(1000);
                Track &b = p.chain(q, work(5, 10), {.waits = {{first, 1}}, .signals = {{t, 1}}, .surfaces = {use(p.surface(0), G57_WRITES)}, .continues = true}, true);
                Track &c = p.chain(q, work(5, 10), {.continues = true}), &d = p.chain(q, work(5, 10), {.waits = {{second, 1}}, .signals = {{t, 2}}, .continues = true});
                Track &after = p.chain(q, work(5, 10)), &other = p.chain(q2, work(5, 10), {.waits = {at(q, b.number)}});
                b.expect = c.expect = d.expect = G57_CANCELLED;
                p.done(a), o.done(o.chain(o.queue(G57_NORMAL), work(5, 10), {.surfaces = {use(o.surface(0), G57_WRITES)}}), 20'000); /* who waits has no surface yet */
                w.os.nap(20'000);
                MUST(q->page->finished == a.number && q->page->admitted == a.number && !t->value && !record(other).number && !record(after).number);
                MUST(w.sched.signal(*first, 1) == Error::Ok);
                p.done(c, 5000), p.done(b), p.done(other);
                w.os.nap(20'000);
                MUST(q->page->finished == c.number && q->page->admitted == c.number && t->value == 1 && !record(after).number);
                MUST(w.sched.signal(*second, 1) == Error::Ok);
                p.done(d, 5000), p.done(after);
                MUST(t->value == 2);
            });
        });
    for (const int how : {0, 1, 2})
        each(how == 0 ? "a connection that closes doesn't wait for what is to be cancelled" : how == 1 ? "nor does a queue" : "nor a GPU that is gone", [=](World &w) {
            w.make_surfaces(1);
            w.run([&] {
                Program &p = w.program();
                MUST(p.start(1) == Error::Ok);
                Queue *q = p.queue(G57_NORMAL);
                Timeline *never = p.timeline();
                Script bad = work(9, 1000);
                bad.end = 0x42, bad.at = 8;
                Track &a = p.chain(q, bad);
                a.expect = G57_JOB_FAULT, p.done(a);
                Track &b = p.chain(q, work(5, 10), {.waits = {{never, 1}}, .surfaces = {use(p.surface(0), G57_WRITES)}, .continues = true}, true);
                Track &c = p.chain(q, work(5, 10), {.continues = true}), &d = p.chain(q, work(5, 10));
                b.expect = c.expect = G57_CANCELLED, d.expect = how == 2 ? G57_GPU_GONE : G57_CANCELLED;
                w.os.nap(5000);
                MUST(q->page->finished == a.number);
                retain(q->object); /* its page is looked at below */
                how == 0 ? p.close() : how == 1 ? p.drop(q) : w.sched.halt();
                if (how == 0) until(w.os, [&] { return p.gone.load(); }, 50'000, 200, "the end of a connection");
                if (how != 0) p.done(b, 50'000), p.done(c), p.done(d);
                release(w.os, q->object);
            });
        }, 4);
    each("an event of IOSurface's lets submissions of two programs go on, and wakes who waits in a call", [](World &w) {
        w.run([&] {
            Program &a = w.program(), &b = w.program();
            MUST(a.start(1) == Error::Ok && b.start(2) == Error::Ok);
            Os::Shared *const e = w.os.make_event();
            Timeline *x = a.timeline(e), *y = b.timeline(e), *again = a.timeline(e);
            Track &s = a.chain(a.queue(G57_NORMAL), work(5, 10), {.waits = {{x, 3}}, .signals = {{again, 5}}}, true);
            Track &r = b.chain(b.queue(G57_NORMAL), work(5, 10), {.waits = {{y, 5}}, .signals = {{y, 6}}});
            Error got = Error::Busy;
            const uint32_t waiter = w.os.spawn("waiter", [&] { const Point p{y, 6}; got = wait(w, b, &p, 1, true, ~0ull); });
            w.os.nap(1000);
            w.os.event_signal(e, 1), w.os.nap(1000), w.os.event_signal(e, 2), w.os.nap(1000);
            MUST(!s.page->admitted && !r.page->admitted);
            w.os.event_signal(e, 3);
            a.done(s, 10'000), b.done(r, 10'000), w.os.join(waiter);
            MUST(got == Error::Ok && w.os.event_value(e) == 6);
            MUST(w.sched.signal(*x, 9) == Error::Ok && w.sched.signal(*x, 7) == Error::Ok && w.os.event_value(e) == 9);
            const Point there{x, 9}, later{x, 10};
            MUST(wait(w, a, &there, 1, true, 0) == Error::Ok && wait(w, a, &later, 1, true, 1000) == Error::TimedOut);
            w.os.drop_event(e);
        });
    });
    each("a program that goes leaves no one waiting for its event, and one that waits for an event can go", [](World &w) {
        w.run([&] {
            Program &a = w.program(), &b = w.program();
            MUST(a.start(1) == Error::Ok && b.start(2) == Error::Ok);
            Os::Shared *const e = w.os.make_event(), *const f = w.os.make_event();
            Track &s = a.chain(a.queue(G57_NORMAL), work(5, 10), {.waits = {{a.timeline(e), 3}}});
            Track &r = b.chain(b.queue(G57_NORMAL), work(5, 10), {.waits = {{b.timeline(f), 3}}});
            w.os.nap(w.choose.pick(300));
            b.close();
            w.os.wait_for([&] { return b.gone.load(); }, kSecond);
            MUST(result(r) == G57_CANCELLED);
            w.os.nap(w.choose.pick(300));
            w.os.drop_event(f), w.os.drop_event(e);
            a.done(s);
        });
    }, 40);
    each("an event that goes back has still been there", [](World &w) {
        w.run([&] {
            Program &a = w.program();
            MUST(a.start(1) == Error::Ok);
            Os::Shared *const e = w.os.make_event();
            Timeline *x = a.timeline(e), *t = a.timeline();
            Track &s = a.chain(a.queue(G57_NORMAL), work(5, 10), {.waits = {{x, 3}, {t, 1}}});
            Error got = Error::Busy;
            const uint32_t waiter = w.os.spawn("waiter", [&] { const Point p[] = {{x, 3}, {t, 1}}; got = wait(w, a, p, 2, true, ~0ull); });
            w.os.nap(1000), w.os.event_signal(e, 3), w.os.nap(1000);
            __atomic_store_n(&e->value, 0u, __ATOMIC_RELEASE);
            MUST(w.sched.signal(*t, 1) == Error::Ok);
            a.done(s, 10'000), w.os.join(waiter);
            MUST(got == Error::Ok);
            w.os.drop_event(e);
        });
    });
    each("no memory to be told of an event: an error at first, and later another try", [](World &w) {
        w.run([&] {
            Program &a = w.program();
            MUST(a.start(1) == Error::Ok);
            Os::Shared *const e = w.os.make_event();
            Timeline *x = a.timeline(e);
            Queue *q = a.queue(G57_NORMAL);
            const Point p{x, 2};
            w.os.listens_fail_at = 1;
            MUST(a.submit(a.make(q, {.waits = {p}})) == Error::NoMemory && !q->accepted);
            w.os.listens_fail_at = 1;
            MUST(wait(w, a, &p, 1, true, 1000) == Error::NoMemory);
            Track &s = a.chain(q, work(5, 10), {.waits = {p}});
            w.os.nap(1000), w.os.listens_fail_at = 1;
            w.os.event_signal(e, 1), w.os.nap(1000);
            MUST(!w.os.listens_fail_at);
            w.os.event_signal(e, 2);
            a.done(s, 30'000);
            w.os.drop_event(e);
        });
    });
    each("one request at a time for an event, however many wait and come and go", [](World &w) {
        w.run([&] {
            Program &a = w.program();
            MUST(a.start(1) == Error::Ok);
            Os::Shared *const e = w.os.make_event();
            for (uint32_t i = 0; i < 50; ++i) {
                Timeline *const x = a.timeline(e);
                const Point p{x, 100};
                MUST(wait(w, a, &p, 1, true, 10) == Error::TimedOut);
                a.timelines.clear(), w.sched.timeline_close(*x), release(w.os, x->object);
            }
            MUST(w.os.listens == 1);
            w.os.drop_event(e);
        });
    });
    for (uint32_t place = 0; place < 4; ++place)
        each(place == 0   ? "an event that moves while somebody is told of it"
             : place == 1 ? "an event that moves while the finisher looks after it"
             : place == 2 ? "an event that moves while a call begins to wait"
                          : "an event that moves while a submission comes that waits for it", [place](World &w) {
            w.run([&] {
                Program &a = w.program();
                MUST(a.start(1) == Error::Ok);
                Queue *const q = a.queue(G57_NORMAL);
                for (uint32_t at = 1; at < 8; ++at) { /* somewhere between all looks. Nothing else comes, so one that is missed is missed for good */
                    Os::Shared *const e = w.os.make_event();
                    Timeline *const x = a.timeline(e);
                    Error got = Error::Busy;
                    const uint64_t value = place < 2 ? 2 : 1;
                    if (place >= 2) w.os.move_at = at;
                    uint32_t waiter = 0;
                    Track *t = nullptr;
                    if (place != 2) t = &a.chain(q, work(1, 10), {.waits = {{x, value}}});
                    if (place != 3) waiter = w.os.spawn("waiter", [&] { const Point p{x, value}; got = wait(w, a, &p, 1, true, ~0ull); });
                    w.os.nap(1000);
                    if (place == 0) w.os.move_at = at;
                    if (place == 1) w.os.listens_fail_at = 1, w.os.listens_fail_more = 1; /* the finisher looks at once, and then only after 10 ms */
                    if (place < 2) w.os.event_signal(e, 1), w.os.nap(1000);
                    if (place == 1) MUST(!w.os.listens_fail_at), w.os.move_at = at;
                    w.os.nap(30'000);
                    if (w.os.move_at) w.os.move_at = 0, w.os.event_signal(e, value); /* there were not so many looks */
                    w.os.nap(1000);
                    MUST(w.os.event_value(e) == value && (place == 3 || got == Error::Ok));
                    if (t) a.done(*t, 10'000);
                    if (place != 3) w.os.join(waiter);
                    w.os.drop_event(e);
                }
            });
        }, 4);
    each("an event that goes back tells of values below the one that was asked for", [](World &w) {
        w.run([&] {
            Program &a = w.program();
            MUST(a.start(1) == Error::Ok);
            Os::Shared *const e = w.os.make_event(true);
            Timeline *x = a.timeline(e);
            w.os.event_signal(e, 5);
            Error high = Error::Busy, low = Error::Busy;
            const uint32_t one = w.os.spawn("waits for 7", [&] { const Point p{x, 7}; high = wait(w, a, &p, 1, true, ~0ull); });
            w.os.nap(1000), w.os.event_signal(e, 0);
            const uint32_t two = w.os.spawn("waits for 3", [&] { const Point p{x, 3}; low = wait(w, a, &p, 1, true, ~0ull); });
            Track &s = a.chain(a.queue(G57_NORMAL), work(5, 10), {.waits = {{x, 3}}});
            w.os.nap(1000), w.os.event_signal(e, 1), w.os.nap(1000), w.os.event_signal(e, 0), w.os.nap(1000);
            MUST(low == Error::Busy && high == Error::Busy);
            w.os.event_signal(e, 3), w.os.nap(1000);
            MUST(low == Error::Ok && high == Error::Busy);
            a.done(s, 10'000);
            w.os.event_signal(e, 7), w.os.nap(1000);
            MUST(high == Error::Ok);
            w.os.join(one), w.os.join(two), w.os.drop_event(e);
        });
    }, 20);
    each("setting an event back and forth piles up no requests, and who waits goes on all the same", [](World &w) {
        w.run([&] {
            Program &a = w.program();
            MUST(a.start(1) == Error::Ok);
            Os::Shared *const e = w.os.make_event(true);
            Timeline *x = a.timeline(e);
            for (uint64_t v = 100; v; --v) { /* each time a lower value is wanted than all that were asked for */
                w.os.event_signal(e, v);
                const Point p{x, v + 1};
                MUST(wait(w, a, &p, 1, true, 10) == Error::TimedOut);
            }
            MUST(w.os.listens == kAsked && e->asked.size() == kAsked);
            Error got = Error::Busy;
            w.os.event_signal(e, 0);
            const uint32_t waiter = w.os.spawn("waiter", [&] { const Point p{x, 2}; got = wait(w, a, &p, 1, true, ~0ull); });
            Track &s = a.chain(a.queue(G57_NORMAL), work(5, 10), {.waits = {{x, 2}}});
            w.os.nap(30'000);
            MUST(got == Error::Busy);
            w.os.event_signal(e, 2), w.os.nap(15'000);
            MUST(got == Error::Ok);
            w.os.join(waiter), a.done(s, 10'000);
            w.os.nap(20'000);
            const uint64_t turns = w.os.finisher_turns;
            w.os.nap(kSecond);
            MUST(w.os.finisher_turns - turns < 5); /* nobody waits, so nobody looks */
            w.os.drop_event(e);
        });
    }, 4);
    each("no memory to be told of an event that is gone soon after: nobody looks for it for ever", [](World &w) {
        w.run([&] {
            Program &a = w.program();
            MUST(a.start(1) == Error::Ok);
            Os::Shared *const e = w.os.make_event();
            Timeline *x = a.timeline(e);
            Error got = Error::Busy;
            const uint32_t waiter = w.os.spawn("waiter", [&] { const Point p{x, 9}; got = wait(w, a, &p, 1, true, 3000); });
            w.os.nap(1000), w.os.listens_fail_at = 1, w.os.listens_fail_more = 1, w.os.event_signal(e, 1);
            w.os.join(waiter);
            MUST(got == Error::TimedOut && !w.os.listens_fail_at);
            a.timelines.clear(), w.sched.timeline_close(*x), release(w.os, x->object);
            w.os.drop_event(e);
            MUST(!w.os.events_left()); /* before the finisher has looked again */
            w.os.nap(50'000);
            const uint64_t turns = w.os.finisher_turns;
            w.os.nap(kSecond);
            MUST(w.os.finisher_turns - turns < 5);
        });
    }, 4);
    for (const uint32_t more : {0, 1})
        each(more ? "an event goes while the finisher asks in vain" : "an event goes while who was told of it asks in vain", [more](World &w) {
            w.run([&] {
                Program &a = w.program();
                MUST(a.start(1) == Error::Ok);
                Os::Shared *const e = w.os.make_event();
                Timeline *const x = a.timeline(e);
                Error got = Error::Busy;
                const uint32_t waiter = w.os.spawn("waiter", [&] { const Point p{x, 9}; got = wait(w, a, &p, 1, true, ~0ull); });
                w.os.on_last_failure = [&] {
                    w.os.abort(waiter), w.os.join(waiter);
                    a.timelines.clear(), w.sched.timeline_close(*x), release(w.os, x->object);
                };
                w.os.nap(1000), w.os.listens_fail_at = 1, w.os.listens_fail_more = more, w.os.event_signal(e, 1);
                w.os.nap(20'000);
                MUST(got == Error::Aborted);
                w.os.on_last_failure = nullptr, w.os.drop_event(e);
                w.os.nap(1000);
                MUST(!w.os.events_left()); /* and the driver has nothing of it any more */
            });
        }, 4);
    for (const bool back : {false, true})
        each(back ? "events that go back and forth while many wait" : "an event that only goes up while many wait", [back](World &w) {
            w.run([&] {
                Program &a = w.program(), &b = w.program();
                MUST(a.start(1) == Error::Ok && b.start(2) == Error::Ok);
                Os::Shared *const e = w.os.make_event(back);
                Timeline *t[2] = {a.timeline(e), b.timeline(e)};
                uint64_t last = 0;
                for (uint32_t round = 0; round < 30; ++round) {
                    uint64_t want[3];
                    Error got[3] = {Error::Busy, Error::Busy, Error::Busy};
                    uint32_t thread[3];
                    if (back) w.os.event_signal(e, last = w.choose.pick(20));
                    for (uint32_t i = 0; i < 3; ++i) {
                        want[i] = last + 1 + w.choose.pick(6);
                        thread[i] = w.os.spawn("waiter", [&, i] { const Point p{t[i % 2], want[i]}; got[i] = wait(w, i % 2 ? b : a, &p, 1, true, kSecond); });
                    }
                    if (w.choose.pick(6) == 0) w.os.listens_fail_at = 1 + w.choose.pick(4);
                    const uint64_t top = *std::max_element(want, want + 3);
                    while (last < top) {
                        w.os.nap(w.choose.pick(60));
                        if (back && w.choose.pick(4) == 0) w.os.event_signal(e, last - std::min<uint64_t>(last, w.choose.pick(8)));
                        w.os.event_signal(e, last += 1 + w.choose.pick(3));
                    }
                    for (uint32_t i = 0; i < 3; ++i) w.os.join(thread[i]), MUST(got[i] == Error::Ok || got[i] == Error::NoMemory);
                    w.os.listens_fail_at = 0;
                }
                w.os.drop_event(e);
            });
        }, 60);
    each("256 surfaces: who writes is alone, readers go together, in the order in which they came", [](World &w) {
        w.make_surfaces(64);
        w.run([&] {
            Program *p[3];
            std::vector<Track *> t;
            for (uint32_t i = 0; i < 3; ++i) {
                p[i] = &w.program();
                MUST(p[i]->start(i + 1) == Error::Ok && p[i]->queue(G57_NORMAL));
                for (uint32_t k = 0; k < 64; ++k) p[i]->surface(k);
            }
            const auto add = [&](uint32_t who, uint32_t access) {
                Kit k;
                for (Memory *m : p[who]->surfaces) k.surfaces.push_back(use(m, access));
                t.push_back(&p[who]->chain(p[who]->queues[0], work(10, 1000), k));
            };
            add(0, G57_WRITES), add(1, G57_READS), add(2, G57_READS), add(0, G57_WRITES), add(1, G57_READS), add(2, G57_WRITES);
            for (uint32_t i = 0; i < 6; ++i) p[i % 3]->done(*t[i]);
            const auto behind = [&](uint32_t a, uint32_t b) { return record(*t[a]).gpu_start >= record(*t[b]).gpu_end; };
            MUST(behind(1, 0) && behind(2, 0) && behind(3, 1) && behind(3, 2) && behind(4, 3) && behind(5, 4));
        });
    }, 4);
    each("the memory of submissions is the program's", [](World &w) {
        w.run([&] {
            Program &a = w.program();
            MUST(a.start(1) == Error::Ok);
            Queue *q = a.queue(G57_NORMAL);
            MUST(w.sched.charge(*a.c.account, (1ull << 39) - sizeof(Submission)) == Error::Ok);
            Memory *m = a.memory(kPageBytes, G57_CACHED);
            MUST(a.submit(a.make(q, {.ranges = {{m, 0, 64, G57_READS}}})) == Error::NoMemory);
            MUST(a.wait(q, a.empty(q)) == Error::Ok);
            w.sched.discharge(*a.c.account, (1ull << 39) - sizeof(Submission));
        });
    });
}
#endif

/* ---- Many programs that do anything at any time ---- */

struct Rules {
    bool commands = false, resets = false, pieces = false, slow = false, allocations = false, halt = false, display = false;
};
struct Tally { uint64_t accepted, result[9], stopped, ended_first, resets, hard_stops, pieces, power_offs, chains; } g_tally;
static pthread_mutex_t g_tally_lock = PTHREAD_MUTEX_INITIALIZER;

/* What may have happened to it, whoever else was there */
static void judge(World &w, const Rules &r, Track &t, bool closed) {
    verify(w, t);
    const uint32_t got = result(t);
    pthread_mutex_lock(&g_tally_lock), ++g_tally.result[got], pthread_mutex_unlock(&g_tally_lock);
    bool good = got == t.expect;
    if (const g57_record &before = t.page->record[(t.number - 1) % G57_RECORDS]; t.continues && t.number > 1 && __atomic_load_n(&before.number, __ATOMIC_ACQUIRE) == t.number - 1) { /* its record may come later */
        if (before.result != G57_OK && got != G57_CANCELLED && !(r.display && got == G57_TOO_LONG && !record(t).gpu_start)) die("submission %llu ended with %u, and it continues one that failed", (unsigned long long)t.number, got);
        good |= before.result != G57_OK;
        if (got == G57_OK && record(t).gpu_start) MUST(record(t).gpu_start >= before.gpu_end);
    }
    for (const auto &[value, least] : t.waits) /* also if it was cancelled, as later ones count on that. Only who closes and a GPU that is gone don't wait */
        if (!closed && got != G57_GPU_GONE && !r.halt && !r.resets && !r.commands && __atomic_load_n(value, __ATOMIC_ACQUIRE) < least) die("submission %llu ended and has not waited for its points", (unsigned long long)t.number);
    good |= closed && got == G57_CANCELLED;
    good |= r.display && t.surfaces && got == G57_TOO_LONG;       /* was in the way of the display level */
    good |= r.commands && (got == G57_LOST || got == G57_CANCELLED);
#ifdef THREADS
    const bool late = true; /* 100 ms of the GPU are 2 ms here, and the computer has others to serve */
#else
    const bool late = r.slow;
#endif
    good |= (r.pieces || late) && t.heap && got == G57_NO_MEMORY;
    good |= (r.halt || r.resets || r.commands) && got == G57_GPU_GONE; /* it gave no answer twice */
    if (!good) die("submission %llu ended with %u (status %#x) and not %u", (unsigned long long)t.number, got, record(t).status, t.expect);
}

/* A program of its own thread. `life`: how much it does */
static void live(World &w, Program &p, uint64_t seed, const Rules &r, uint32_t life, uint32_t task) {
    Rng random(seed);
    const auto below = [&](uint64_t n) { return uint64_t(random() % n); };
    const bool display = r.display && task == 1;
    if (p.start(task, display ? G57_DISPLAY : G57_DRAW) != Error::Ok) return;
    const auto new_queue = [&] { return p.queue(display ? G57_HIGHEST_PRIORITY : uint32_t(below(2))); };
    std::vector<Timeline *> t;
    std::vector<uint64_t> next;
    for (uint32_t i = 0; i < 2; ++i)
        if (Timeline *const x = p.timeline()) t.push_back(x), next.push_back(1);
    if (!w.events.empty()) /* of everybody: what it waits for may come from somebody else */
        if (Timeline *const x = p.timeline(w.events[below(w.events.size())])) t.push_back(x), next.push_back(1 + below(20));
    for (uint64_t i = 0, n = 1 + below(3); i < n; ++i) new_queue();
    std::vector<Heap *> heaps;
    for (uint64_t i = 0, n = 1 + below(2); i < n; ++i) heaps.push_back(p.heap((1 + below(4)) * 2 * kMB));
    for (uint32_t i = 0; i < w.surfaces.size(); ++i) p.surface(i);

    std::vector<size_t> open;
    uint32_t waiter = ~0u;
    std::vector<std::pair<Memory *, Track *>> compare;
    const auto submit = [&] {
        if (p.queues.empty() && !new_queue()) return;
        Queue *const q = p.queues[below(p.queues.size())];
        Writer wr(p, below(2));
        Kit k;
        Track &tr = wr.t;
        const uint64_t bad = below(100), us = below(5) ? 1 + below(60) : 500 + below(3000);
        const uint32_t value = uint32_t(random());
        const auto tasks = [&] { return uint32_t(1 + below(below(6) ? 12 : 100)); };
        for (uint64_t i = 0, n = below(4); i < n; ++i) {
            const uint64_t after = i ? random() & random() & ((1ull << i) - 1) : 0;
            if (below(3) == 0) {
                Heap *const h = heaps[below(heaps.size())];
                Item x = pass(wr, h, uint32_t(1 + below(h->range.bytes / kHeapStep)), uint32_t(random()), uint32_t(us));
                x.after = after, x.after_earlier = below(2), k.items.push_back(x), tr.heap = true;
            } else if (below(5) == 0) {
                Item x{G57_PASS, below(2) != 0, ItemState::Blocked, false, nullptr, 0, wr.chain({work(tasks(), uint32_t(us))}), after, 0};
                k.items.push_back(x);
            } else {
                std::vector<Script> s{work(tasks(), uint32_t(us))};
                if (below(2)) s.push_back(work(tasks(), uint32_t(us)));
                k.items.push_back(compute(wr.chain(s), after, below(2)));
            }
        }
        if (!p.surfaces.empty() && below(3) == 0) { /* twice, one after the other: what it finds there has to be the same */
            const uint32_t n = uint32_t(below(p.surfaces.size())), first = uint32_t(k.items.size());
            const bool writes = below(2);
            Script a = work(40, uint32_t(us)), b = a;
            a.value = b.value = value;
            (writes ? a.write : a.read) = p.surfaces[n]->range.first;
            b.read = a.write ? a.write : 0;
            if (writes) b.flags = Script::Expect;
            k.items.push_back(compute(wr.chain({a}), 0)), k.items.push_back(compute(wr.chain({b}), 1ull << first));
            k.surfaces.push_back(use(p.surfaces[n], writes ? uint32_t(G57_READS | G57_WRITES) : uint32_t(G57_READS)));
        }
        if (bad < 14) {
            Script s = work(9, 10);
            s.at = uint32_t(below(9));
            switch (bad) {
            case 0: s.flags = Script::Endless, tr.expect = G57_TOO_LONG; break;
            case 1: s.flags = Script::Deaf, tr.expect = G57_TOO_LONG; break;
            case 2: case 3: case 4: s.end = 0x48, tr.expect = G57_JOB_FAULT; break;
            case 5: case 6: s.end = 0x42, tr.expect = G57_JOB_FAULT; break;
            case 7: s.end = 0x60, tr.expect = G57_HEAP_FULL; break;
            case 8: case 9: s.flags = Script::Bus, tr.expect = G57_PAGE_FAULT; break;
            default: s.at %= 3; /* only its own two pages, and then the hole: others may not be clean */
                s.read = wr.t.work->range.first + kWork - s.at * kPageBytes, s.step = kPageBytes, tr.expect = G57_PAGE_FAULT, s.at = 99; break;
            }
            uint64_t all = (1ull << k.items.size()) - 1;
            k.items.push_back(compute(wr.chain({s}), all)); /* the last, so that the others end well */
        }
        for (size_t i = 0; i < t.size(); ++i) {
            if (below(3) == 0) k.waits.push_back({t[i], next[i] > 1 ? next[i] - below(2) : 1});
            if (below(3) == 0) k.signals.push_back({t[i], ++next[i]});
        }
        if (Queue *const other = p.queues[below(p.queues.size())]; other != q && below(4) == 0) k.waits.push_back(at(other, other->accepted));
        k.continues = below(5) == 0;
        const Error e = wr.submit(q, k);
        if (e != Error::Ok) return wr.give_up();
        p.tracks.push_back(std::move(tr));
        Track &kept = p.tracks.back();
        open.push_back(p.tracks.size() - 1);
        if (below(3) == 0) p.drop(kept.work), kept.retired = true; /* freed while the GPU uses it */
    };
    const auto settle = [&](bool closed) { /* looks at those that have ended, and lets their pages go */
        std::erase_if(open, [&](size_t n) {
            Track &x = p.tracks[n];
            if (__atomic_load_n(&record(x).number, __ATOMIC_ACQUIRE) != x.number) return false;
            /* What it continues may still be cleaning up while it is cancelled already. Only that one's record says why */
            if (x.continues && __atomic_load_n(&x.page->finished, __ATOMIC_ACQUIRE) + 1 < x.number) return false;
            judge(w, r, x, closed);
            if (!x.retired && !closed) p.drop(x.work);
            return release(w.os, x.work->object), x.work = nullptr, true;
        });
    };
    bool closed_queue = false;
    for (uint32_t i = 0; i < life; ++i) {
        switch (below(20)) {
        default: submit(); break;
        case 10: case 11: case 12: w.os.nap(below(below(2) ? 300 : 30000)); break;
        case 13: case 14:
            if (!p.queues.empty()) {
                Queue *const q = p.queues[below(p.queues.size())];
                (void)p.wait(q, __atomic_load_n(&q->page->finished, __ATOMIC_ACQUIRE) + below(3), below(50000), below(2));
            }
            break;
        case 15: case 16: {
            const size_t n = below(std::max<size_t>(t.size(), 1));
            if (n < t.size()) (void)w.sched.signal(*t[n], next[n]);
            break;
        }
        case 17:
            if (!p.queues.empty() && below(3) == 0) p.drop(p.queues[below(p.queues.size())]), closed_queue = true;
            break;
        case 18: settle(closed_queue); break;
        case 19:
            if (waiter == ~0u && t.size()) {
                retain(t[0]->object);
                waiter = w.os.spawn("waiter", [&w, &p, x = t[0]] {
                    const Point end{x, ~0ull};
                    const Error e = wait(w, p, &end, 1, true, ~0ull);
                    MUST(e == Error::Closed || e == Error::Gone || e == Error::Ok);
                    release(w.os, x->object);
                });
            }
            break;
        }
    }
    if (below(4)) { /* ends well: everything that it has asked for comes */
        for (size_t i = 0; i < t.size(); ++i) (void)w.sched.signal(*t[i], ~0ull >> 1);
        until(w.os, [&] { settle(closed_queue); return open.empty(); }, 2000 * kSecond, 5000, "the end of a program's work");
    }
    w.sched.close(p.c);
    if (waiter != ~0u) w.os.join(waiter);
    p.close(below(4) == 0);
    until(w.os, [&] { return p.gone.load(); }, 100 * kSecond, 5000, "the end of a connection");
    settle(true);
    MUST(open.empty()); /* every one that was accepted has a record */
}

static void one_world(uint64_t seed) {
    Rng random(seed * 7919);
    const auto below = [&](uint64_t n) { return uint64_t(random() % n); };
    Rules r;
    r.display = below(2);
    switch (below(8)) {
    case 0: r.commands = true; break;
    case 1: r.resets = true; break;
    case 2: r.pieces = true; break;
    case 3: r.slow = true; break;
    case 4: r.halt = true; break;
    default: break;
    }
    World w(seed, below(3) ? ~0ull : below(5000));
    g_repeat = "sched_test random " + std::to_string(seed) + " " + std::to_string(seed + 1);
    w.os.switch_odds = 2 + uint32_t(below(8)), w.os.speed = 50;
    w.make_surfaces(uint32_t(below(3)));
    for (uint64_t i = below(3); i; --i) w.events.push_back(w.os.make_event());
    const uint32_t n = uint32_t(1 + below(below(3) ? 5 : 12));
    for (uint32_t i = 0; i < n; ++i) w.program();
    if (r.slow) w.os.slow_pieces = below(200'000);
    g57_counters c{};
    w.run([&] {
        std::vector<uint32_t> all;
        for (uint32_t i = 0; i < n; ++i) {
            const uint64_t s = random();
            const uint32_t life = uint32_t(5 + below(30)), task = 1 + i * 2 / 3;
            all.push_back(w.os.spawn("program", [&w, &r, i, s, life, task] { live(w, w.programs[i], s, r, life, task); }));
        }
#ifndef THREADS
        for (uint32_t i = 0; i < 4; ++i) {
            w.os.nap(below(40'000));
            if (r.commands) w.model.loud_commands = uint32_t(below(30)), w.model.silent_commands = uint32_t(1 + below(2));
            if (r.resets) w.model.silent_resets[1] = uint32_t(below(3)), w.model.silent_resets[2] = uint32_t(below(3));
            if (r.pieces) w.os.pieces_fail_at = uint32_t(1 + below(4)), w.os.listens_fail_at = uint32_t(1 + below(4));
        }
#endif
        if (r.halt) w.os.nap(below(600'000)), w.sched.halt();
        for (const uint32_t x : all) w.os.join(x);
        for (Os::Shared *e : w.events) w.os.drop_event(e);
        w.sched.counters(c);
    });
    uint64_t accepted = 0;
    for (const Program &p : w.programs) accepted += p.tracks.size();
    MUST(c.submissions == accepted);
    g_tally.accepted += accepted, g_tally.stopped += c.stopped, g_tally.ended_first += c.ended_first, g_tally.resets += c.resets;
    g_tally.hard_stops += c.hard_stops, g_tally.pieces += c.pieces, g_tally.power_offs += c.power_offs, g_tally.chains += c.chains;
}
static void tell(const char *what) {
    const Tally &t = g_tally;
    std::printf("     %llu submissions, %llu chains; ended with", (unsigned long long)t.accepted, (unsigned long long)t.chains);
    for (const uint64_t n : t.result) std::printf(" %llu", (unsigned long long)n);
    std::printf("\n     soft stops %llu, too late %llu; hard %llu, resets %llu, pieces %llu, power off %llu\n", (unsigned long long)t.stopped, (unsigned long long)t.ended_first,
                (unsigned long long)t.hard_stops, (unsigned long long)t.resets, (unsigned long long)t.pieces, (unsigned long long)t.power_offs);
    check(true, what);
}
static void random_runs(uint64_t from, uint64_t to) {
    for (uint64_t s = from; s < to; ++s) one_world(s);
    tell(("seeds " + std::to_string(from) + " to " + std::to_string(to - 1)).c_str());
}
#ifdef THREADS
static void threads_for(uint32_t seconds) {
    const time_t end = time(nullptr) + seconds;
    uint64_t n = 0;
    while (time(nullptr) < end) one_world(++n);
    tell((std::to_string(n) + " worlds with real threads").c_str());
}
#endif

int main(int n, char **a) {
    const bool brief = n > 1 && !std::strcmp(a[1], "short");
    if (n > 3 && !std::strcmp(a[1], "random")) return random_runs(std::strtoull(a[2], nullptr, 0), std::strtoull(a[3], nullptr, 0)), 0;
#ifdef THREADS
    threads_for(brief ? 4 : 30);
#else
    if (n > 2 && !std::strcmp(a[1], "case")) return g_only = a[2], cases(), 0;
    cases();
    random_runs(1, brief ? 60 : 251);
#endif
    return 0;
}
