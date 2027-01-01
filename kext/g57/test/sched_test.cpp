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
#include <deque>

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
    bool heap = false, surfaces = false, compare = false, retired = false;
    Memory *work = nullptr; /* with a reference of the test's */
    std::vector<Counted> counted;
    std::vector<std::pair<uint64_t *, uint64_t>> signals;
};
struct Kit {
    std::vector<Item> items{};
    std::vector<Point> waits{}, signals{};
    std::vector<SurfaceUse> surfaces{};
    std::vector<CacheRange> ranges{};
};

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
    uint64_t at = 0x10000000;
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
    Error wait(Queue *q, uint64_t number, uint64_t us = ~0ull);
    void done(Track &t, uint64_t us = 60 * kSecond);
    void close(bool late_left = false);
};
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
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER; /* for the deques, which ThreadSanitizer knows */
    bool halted = false;

    explicit World(uint64_t seed, uint64_t rest = ~0ull, uint64_t all = 1ull << 40, uint64_t one = 1ull << 39) : choose(seed) {
        dummy_page = kernel.add(kKernel);
        Job j = job_header(kFragmentJob, 0);
        j[10] = uint32_t(kKernel + 0x1000);
        model.cpu_write(dummy_page, j.data(), sizeof j);
        sched.work.rank = 2;
        MUST(sched.init(all, one, kernel.root(), kKernel, rest));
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
    MUST(space.reserve(m->range, at, bytes, false) == Error::Ok);
    at += bytes + kPageBytes; /* a page without anything between all */
    const auto pages = w.os.pages_of(m->object);
    if (space.enter(m->range, 0, pages.data(), uint32_t(pages.size()), Access::Write) != Error::Ok) return space.cancel(m->range) ? release(w.os, m->object) : w.os.wake_finisher(), nullptr;
    w.os.belongs(m->range, c);
    return memories.push_back(m), m;
}
Heap *Program::heap(uint64_t bytes) {
    Heap *const h = w.os.make_heap(bytes);
    at = (at + 2 * kMB - 1) & ~(2 * kMB - 1);
    MUST(space.reserve(h->range, at, bytes, true) == Error::Ok);
    at += bytes;
    w.os.belongs(h->range, c);
    return heaps.push_back(h), h;
}
Memory *Program::surface(uint32_t n) {
    Memory *const m = w.os.make<Memory>(Kind::Memory, sizeof(Memory));
    m->type = G57_DATA, m->cpu = G57_NO_CPU, m->gpu_writes = true, m->surface = &w.surfaces[n];
    MUST(space.reserve(m->range, at, kSurfaceBytes, false) == Error::Ok);
    at += kSurfaceBytes + kPageBytes;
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
    s->bytes = size, s->connection = &c, s->queue = q;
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
        for (const Point &s : k.signals) t.signals.push_back({const_cast<uint64_t *>(s.timeline->copy), s.value});
        t.surfaces = !k.surfaces.empty(), t.page = q->page;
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
Error Program::wait(Queue *q, uint64_t number, uint64_t us) {
    const Point p{reinterpret_cast<Timeline *>(q), number};
    return w.sched.wait(c, &p, 1, true, us);
}
/* What the record says, and each task once if it went well and at most once if not */
static void verify(World &w, Track &t, bool good_only = false) {
    const g57_record &r = record(t);
    MUST(__atomic_load_n(&r.number, __ATOMIC_ACQUIRE) == t.number);
    w.os.lock(w.sched.work), w.os.unlock(w.sched.work); /* the signals come in the same section, a moment later */
    if (good_only && r.result != t.expect) die("submission %llu ended with %u and not %u", (unsigned long long)t.number, r.result, t.expect);
    for (const auto &[value, least] : t.signals) MUST(__atomic_load_n(value, __ATOMIC_ACQUIRE) >= least);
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
void Program::close(bool late_left) {
    closing = true;
    w.sched.close(c);
    for (Queue *q : queues) w.sched.queue_close(*q), release(w.os, q->object);
    for (Timeline *t : timelines) w.sched.timeline_close(*t), release(w.os, t->object);
    for (Memory *m : memories) retire(m->range);
    for (Memory *m : surfaces) retire(m->range);
    for (Heap *h : heaps) retire(h->range);
    queues.clear(), timelines.clear(), memories.clear(), surfaces.clear(), heaps.clear();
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
            MUST(w.sched.wait(p.c, &end, 1, true, ~0ull) == Error::Ok);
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
                Track &t = a.chain(q, work(1 << 20, 1000), {.surfaces = {{nullptr, x, nullptr, access, nullptr, nullptr}}});
                t.expect = G57_TOO_LONG;
                w.os.nap(300'000);
                const uint64_t from = w.os.now();
                Track &u = d.chain(hi, work(9, 10), {.surfaces = {{nullptr, y, nullptr, G57_READS | (access ^ 3u), nullptr, nullptr}}});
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
            Track &v = b.chain(b.queue(G57_NORMAL), work(9, 1000), {.surfaces = {{nullptr, b.surface(0), nullptr, G57_WRITES, nullptr, nullptr}}});
            Track &u = d.chain(d.queue(G57_HIGHEST_PRIORITY), work(9, 10), {.surfaces = {{nullptr, d.surface(0), nullptr, G57_READS, nullptr, nullptr}}});
            d.done(u, 2'200'000), b.done(v), a.done(t);
        });
    });
    each("who waits for a point has no surface yet, so nobody waits for it", [](World &w) {
        w.make_surfaces(1);
        w.run([&] {
            Program &a = w.program(), &d = w.program();
            MUST(a.start(1) == Error::Ok && d.start(2) == Error::Ok);
            Timeline *t = a.timeline();
            Track &x = a.chain(a.queue(G57_NORMAL), work(3, 10), {.waits = {{t, 1}}, .surfaces = {{nullptr, a.surface(0), nullptr, G57_WRITES, nullptr, nullptr}}}, true);
            w.os.nap(1000);
            Track &y = d.chain(d.queue(G57_NORMAL), work(3, 10), {.surfaces = {{nullptr, d.surface(0), nullptr, G57_READS, nullptr, nullptr}}});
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
            Track &x = a.chain(q, work(9, 10, Script::Deaf, 4), {.signals = {{t, 3}}, .surfaces = {{nullptr, a.surface(0), nullptr, G57_WRITES, nullptr, nullptr}}});
            Track &y = b.chain(b.queue(G57_NORMAL), work(9, 10), {.surfaces = {{nullptr, b.surface(0), nullptr, G57_READS, nullptr, nullptr}}});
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
            MUST(w.sched.wait(a.c, &p, 1, true, 10'000) == Error::Ok && !record(x).number);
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
            MUST(w.sched.wait(a.c, p, 2, false, 0) == Error::TimedOut);
            const uint64_t from = w.os.now();
            MUST(w.sched.wait(a.c, p, 2, false, 5000) == Error::TimedOut && w.os.now() - from >= 5000 && w.os.now() - from < 6000);
            Error any = Error::Busy, all = Error::Busy, killed = Error::Busy;
            const uint32_t one = w.os.spawn("any", [&] { any = w.sched.wait(a.c, p, 2, false, ~0ull); });
            const uint32_t two = w.os.spawn("all", [&] { all = w.sched.wait(a.c, p, 2, true, ~0ull); });
            const uint32_t three = w.os.spawn("killed", [&] { killed = w.sched.wait(a.c, p, 2, true, ~0ull); });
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
            for (uint32_t k = 0; k < 4; ++k, q = a.queue(G57_NORMAL)) {
                for (uint32_t i = 0; i < G57_UNFINISHED; ++i) MUST(a.submit(a.make(q, {.waits = {{t, 1}}}), &n) == Error::Ok && n == i + 1);
                MUST(a.submit(a.make(q, {})) == Error::NoResources);
            }
            MUST(a.submit(a.make(q, {})) == Error::NoResources); /* 256 of a program */
            MUST(w.sched.signal(*t, 1) == Error::Ok);
            w.os.wait_for([&] { return a.c.account->submissions == 0; }, kSecond);
            MUST(a.submit(a.make(q, {})) == Error::Ok);
            while (a.queues.size() < kQueues) MUST(a.queue(G57_BACKGROUND));
            MUST(!a.queue(G57_NORMAL, &e) && e == Error::NoResources);
            for (uint32_t i = 1; i < kConnections; ++i) MUST(w.program().start(1) == Error::Ok);
            MUST(w.program().start(1) == Error::NoResources && w.program().start(2) == Error::Ok);
            MUST(w.programs[1].c.account == a.c.account && !w.programs[1].queue(G57_NORMAL));
            const g57_counters c = counters(w);
            MUST(c.programs == 2 && c.connections == 9 && c.queues == 64);
            const uint64_t one = 1ull << 39;
            Account &acc = *a.c.account, &other = *w.programs.back().c.account;
            MUST(w.sched.charge(acc, one + 1) == Error::NoResources && w.sched.charge(acc, ~0ull) == Error::NoResources);
            MUST(w.sched.charge(acc, one) == Error::Ok && w.sched.charge(acc, 1) == Error::NoResources && w.sched.charge(other, one) == Error::Ok);
            MUST(w.sched.charge(*w.programs.back().c.account, 1) == Error::NoResources);
            w.sched.discharge(acc, one), w.sched.discharge(other, one);
        });
    }, 2);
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
            const uint32_t waiter = w.os.spawn("waiter", [&] { const Point p{t, 1}; e = w.sched.wait(a.c, &p, 1, true, ~0ull); });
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
            MUST(w.sched.forget(a.c, a.at, a.at + 99) == Error::Ok);
            a.chain(a.queue(G57_NORMAL), work(100, 100));
            w.os.nap(2000);
            MUST(a.c.place && w.sched.forget(a.c, a.at, a.at + 99) == Error::Ok);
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
            k.surfaces.push_back({nullptr, p.surfaces[n], nullptr, writes ? uint32_t(G57_READS | G57_WRITES) : uint32_t(G57_READS), nullptr, nullptr});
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
            default: s.read = wr.t.work->range.first + kWork - s.at * kPageBytes, s.step = kPageBytes, tr.expect = G57_PAGE_FAULT, s.at = 99; break;
            }
            uint64_t all = (1ull << k.items.size()) - 1;
            k.items.push_back(compute(wr.chain({s}), all)); /* the last, so that the others end well */
        }
        for (size_t i = 0; i < t.size(); ++i) {
            if (below(3) == 0) k.waits.push_back({t[i], next[i] > 1 ? next[i] - below(2) : 1});
            if (below(3) == 0) k.signals.push_back({t[i], ++next[i]});
        }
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
                (void)p.wait(q, __atomic_load_n(&q->page->finished, __ATOMIC_ACQUIRE) + below(3), below(50000));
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
                    const Error e = w.sched.wait(p.c, &end, 1, true, ~0ull);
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
            if (r.pieces) w.os.pieces_fail_at = uint32_t(1 + below(4));
        }
#endif
        if (r.halt) w.os.nap(below(600'000)), w.sched.halt();
        for (const uint32_t x : all) w.os.join(x);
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
