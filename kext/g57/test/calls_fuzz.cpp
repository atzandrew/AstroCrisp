// SPDX-License-Identifier: MIT
/* Programs that call whatever they like: the input's bytes are calls of up to nine connections, from three threads, beside one honest program. Behind them is
 * the whole driver but for macOS: the checks, handles, addresses, scheduler, and the model of the GPU with all that it watches.
 *
 * Numbers are mostly taken from what makes sense, and from the edges of it, so that calls get deep; sometimes anything is put in. Chains are the model's
 * (model.hpp): loops, faults, jobs that answer no stop. What must hold, whatever they do:
 *   - what the model and TestOs watch: nobody reaches another's pages, or any page that was given back; locks; nothing ends twice
 *   - an accepted submission is as the rules say (judge()), ends, and has a record
 *   - the honest program gets its results, and in bounded time
 *   - at the end nothing is left
 * Run one input again: calls_fuzz FILE. */
#include "../g57_dummy.hpp"
#include "../g57_sched.hpp"
#include "../g57_space.hpp"
#include "../g57_submit.hpp"
#include "test_os.hpp"
#include <sanitizer/asan_interface.h>
#include <sys/syscall.h>

/* A finding of the model ends the process quietly. libFuzzer has to hear of it, or it keeps no file */
extern "C" void _Exit(int how) noexcept {
    if (how == 1) std::abort();
    for (;;) syscall(SYS_exit_group, how);
}

namespace {
using namespace g57test;
using Gpu = Hardware<TestOs::Region, TestOs>;
using Addresses = Space<TestOs>;
using Turns = Scheduler<Gpu, Addresses, TestOs>;

/* The input. At its end there are only zeros */
struct Input {
    const uint8_t *at, *end;
    bool empty() const { return at == end; }
    uint32_t byte() { return at == end ? 0u : *at++; }
    uint32_t below(uint32_t n) { return byte() % n; }
    uint64_t wide() { uint64_t v = 0; for (int i = 0; i < 8; ++i) v = v << 8 | byte(); return v; }
    bool rarely() { return byte() >= 0xf0u; }
    /* `sense`, or something near an edge */
    uint64_t number(uint64_t sense) {
        const uint32_t b = byte();
        if (b < 0xfau) return sense;
        static constexpr uint64_t kEdge[] = {0, 1, 2, 63, 64, 127, 128, G57_PAGE, 2u << 20, G57_LOWEST, 0x7fffffff, 0x80000000, 0xffffffff, 1ull << 32, G57_HIGHEST, 1ull << 63, ~0ull};
        switch (below(8)) {
        case 0: return sense + 1;
        case 1: return sense - 1;
        case 2: return sense + G57_PAGE;
        case 3: return sense | 1ull << (byte() % 64);
        case 4: return wide();
        case 5: return ~0ull - below(200);
        default: return kEdge[below(std::size(kEdge))] + below(3) - 1;
        }
    }
};

/* How deep the calls got, said at the end: a fuzzer that only ever reaches the first check finds nothing either */
struct Depth {
    uint64_t runs, requests, accepted, refused[11], result[9], chains, stopped, hard_stops, faults, pieces, resets, power_offs, retired, purged, honest, given_up;
    ~Depth() {
        if (!runs) return;
        const auto n = [](uint64_t v) { return (unsigned long long)v; };
        std::fprintf(stderr, "calls_fuzz: %llu runs, %llu requests, %llu accepted; ended ok %llu, page fault %llu, job fault %llu, heap full %llu, no memory %llu, too long %llu, "
                     "lost %llu, cancelled %llu, gone %llu\n", n(runs), n(requests), n(accepted), n(result[0]), n(result[1]), n(result[2]), n(result[3]), n(result[4]), n(result[5]),
                     n(result[6]), n(result[7]), n(result[8]));
        std::fprintf(stderr, "calls_fuzz: refused:");
        for (const uint64_t e : refused) std::fprintf(stderr, " %llu", n(e));
        std::fprintf(stderr, " (by Error)\ncalls_fuzz: %llu chains, %llu stopped softly, %llu hard stops, %llu faults, %llu pieces for heaps, %llu resets, %llu times power off, %llu ranges retired, "
                     "%llu purged, %llu honest jobs right, GPU given up %llu times\n", n(chains), n(stopped), n(hard_stops), n(faults), n(pieces), n(resets), n(power_offs), n(retired),
                     n(purged), n(honest), n(given_up));
    }
} depth;

struct Program;
struct Known { uint32_t handle; Kind kind; uint64_t address, bytes; bool chains, cached, writes, surface; };
/* What the macOS side would keep behind an object */
struct Extra {
    Program *program;
    uint64_t charged = 0;
    g57_queue_page *page = nullptr;
    uint64_t *copy = nullptr;
    enum { Here, Leaving, Away } stage = Here; /* of memory that can be purged */
    bool freed = false;
};
struct Program {
    Connection connection{};
    Addresses space;
    Handles handles{};
    uint64_t mark = 0, root = 0;
    uint32_t inside = 0, objects = 0;
    bool closing = false, emptied = false, left = false;
    std::vector<Known> known;
    std::set<uint32_t> freed; /* handles that have been given back. They must never lead to anything again */
};

constexpr uint64_t kCost = 32u << 10, kAll = 64u << 20, kOne = 32u << 20;
constexpr uint64_t kChains = 1ull << 32, kOthers = 1ull << 36, kHeaps = 1ull << 40; /* chains are never where jobs write, or they would become others */
constexpr uint32_t kSlotsOfPrograms = 9; /* more than the GPU has address spaces for */

struct World {
    Input in;
    Chooser choose;
    Model model{choose};
    TestOs os{model};
    Gpu gpu{os.region, os};
    Turns turns{gpu, os};
    PlainSpace kernel{model};
    Surface surface[3]{};
    TestOs::Shared *event[2]{}; /* of everybody */
    Program *slot[kSlotsOfPrograms + 1]{};
    std::vector<Program *> old;
    std::unordered_map<Object *, Extra> extra;
    uint64_t marks = 0, accepted = 0, programs = 0, kernel_pages = 0;
    bool gone = false;    /* the GPU has been given up */
    bool troubled = false; /* by what the input did to the GPU or to memory: then the honest program may get errors, but never wrong bytes */

    World(const uint8_t *data, size_t size) : in{data, data + size}, choose(in.byte() | in.byte() << 8) {}

    static inline World *self;
    static void destroyed(Object &o) {
        World &w = *self;
        const auto e = w.extra.find(&o);
        MUST(e != w.extra.end());
        const Extra x = e->second;
        w.extra.erase(e);
        if (o.kind == Kind::Timeline) w.turns.event_close(reinterpret_cast<Timeline &>(o));
        if (x.page) {
            for (const g57_record &r : x.page->record)
                if (r.number) ++depth.result[r.result <= G57_GPU_GONE ? r.result : (die("result %u", r.result), 0)];
            w.os.release(x.page, sizeof *x.page);
        }
        if (x.copy) w.os.release(x.copy, sizeof *x.copy);
        w.os.on_destroy = nullptr, --w.os.destroyed;
        w.os.destroy(o);
        w.os.on_destroy = destroyed;
        if (x.charged) w.turns.discharge(*x.program->connection.account, x.charged);
        --x.program->objects;
    }
    static void retired(Range &r) {
        World &w = *self;
        Object &o = TestOs::object_of(r);
        const auto pages = w.os.pages_of(o);
        w.model.must_be_gone(pages.data(), pages.size());
        Extra &x = w.extra.at(&o);
        if (r.heap || x.freed) release(w.os, o);
        else x.stage = Extra::Away, ++depth.purged;
        ++depth.retired;
    }
    static void connection_gone(Connection &c) {
        World &w = *self;
        auto *const p = reinterpret_cast<Program *>(&c);
        MUST(p->left && !p->inside && !p->objects);
        w.model.mark(p->root, 0);
        --w.programs;
        p->~Program(), std::memset(static_cast<void *>(p), 0xa5, sizeof *p);
        ASAN_POISON_MEMORY_REGION(p, sizeof *p); /* nobody may come back to it, and TestOs wants each connection at a place of its own */
        w.old.push_back(p);
    }
    ~World() {
        for (Program *const p : old) {
            ASAN_UNPOISON_MEMORY_REGION(p, sizeof *p);
            ::operator delete(p);
        }
    }

    /* ---- What g57_service.cpp does with the parts ---- */

    Program *open(uint32_t n, uint32_t rights, uintptr_t task) {
        auto *const p = new Program(); /* all zero, as in the kernel */
        p->connection.task = task, p->connection.space = &p->space, p->connection.rights = rights;
        p->mark = ++marks;
        Error e = p->space.init(os, 40) ? Error::Ok : Error::NoMemory;
        if (e == Error::Ok) {
            model.mark(p->root = p->space.root(), p->mark);
            e = turns.connect(p->connection);
        }
        if (e != Error::Ok) {
            gone |= e == Error::Gone;
            p->space.destroy();
            model.mark(p->root, 0);
            delete p;
            return nullptr;
        }
        ++programs;
        if (slot[n]) { /* another thread was faster */
            p->inside = 1, close(*p), leave(*p);
            return nullptr;
        }
        return slot[n] = p;
    }
    void leave(Program &p) {
        --p.inside;
        if (!p.emptied || p.inside || p.left) return;
        p.left = true;
        free_handles(os, p.handles);
        turns.left(p.connection);
    }
    void close(Program &p) {
        if (p.closing) return;
        p.closing = true;
        for (auto &s : slot)
            if (s == &p) s = nullptr;
        turns.close(p.connection);
        os.lock(p.space.lock), p.handles.close(), os.unlock(p.space.lock);
        for (;;) {
            os.lock(p.space.lock);
            Object *const o = p.handles.any();
            os.unlock(p.space.lock);
            if (!o) break;
            drop_handle(p, *o);
        }
        p.emptied = true;
    }
    void retire(Program &p, Range &r) {
        os.lock(turns.work);
        const uint64_t after = p.connection.accepted;
        os.unlock(turns.work);
        p.space.retire(r, after);
        os.wake_finisher();
    }
    /* With the handle's reference */
    void drop_handle(Program &p, Object &o) {
        Extra &x = extra.at(&o);
        switch (o.kind) {
        case Kind::Memory: {
            x.freed = true;
            if (x.stage == Extra::Here) x.stage = Extra::Leaving, retire(p, reinterpret_cast<Memory &>(o).range);
            else if (x.stage == Extra::Away) release(os, o);
            return; /* Leaving: retired() sees to it */
        }
        case Kind::Heap: return retire(p, reinterpret_cast<Heap &>(o).range);
        case Kind::Queue: turns.queue_close(reinterpret_cast<Queue &>(o)); break;
        case Kind::Timeline: turns.timeline_close(reinterpret_cast<Timeline &>(o)); break;
        case Kind::None: die("an object of no kind");
        }
        release(os, o);
    }
    void begin(Program &p, Object *o) { extra[o] = {&p}, ++p.objects; }
    Error charge(Program &p, Object &o, uint64_t bytes) {
        const Error e = turns.charge(*p.connection.account, bytes);
        if (e == Error::Ok) extra.at(&o).charged += bytes;
        return e;
    }
    Error name(Program &p, Object &o, Range &r, uint32_t &handle) {
        const Error e = add_handle(os, p.space.lock, p.handles, o, handle);
        if (e != Error::Ok) cancel(p, o, r);
        return e;
    }
    void cancel(Program &p, Object &o, Range &r) {
        extra.at(&o).freed = true;
        if (p.space.cancel(r)) release(os, o);
        else os.wake_finisher();
    }

    Error make_memory(Program &p, g57_memory in, Surface *s, bool writes, uint32_t &handle) {
        const Error bad = check_memory(in, 4u << 20);
        if (bad != Error::Ok) return bad;
        Memory *const m = os.make_memory(in.bytes, in.cpu, in.kind, p.mark);
        if (!m) return Error::NoMemory;
        begin(p, &m->object);
        if (s) m->surface = s, m->gpu_writes = writes;
        Error e = charge(p, m->object, in.bytes + kCost);
        if (e == Error::Ok) e = p.space.reserve(m->range, in.address, in.bytes, false);
        if (e != Error::Ok) return release(os, m->object), e;
        e = enter(p, *m);
        if (e != Error::Ok) return cancel(p, m->object, m->range), e;
        return name(p, m->object, m->range, handle);
    }
    Error enter(Program &p, Memory &m) {
        const auto pages = os.pages_of(m.object);
        return p.space.enter(m.range, 0, pages.data(), uint32_t(pages.size()), m.type == G57_CODE ? Access::Execute : m.gpu_writes ? Access::Write : Access::Read);
    }
    Error make_heap(Program &p, g57_heap in, uint32_t &handle) {
        const Error bad = check_heap(in);
        if (bad != Error::Ok) return bad;
        Heap *const h = os.make_heap(in.bytes, p.mark);
        if (!h) return Error::NoMemory;
        begin(p, &h->object);
        Error e = charge(p, h->object, kCost);
        if (e == Error::Ok) e = p.space.reserve(h->range, in.address, in.bytes, true);
        if (e != Error::Ok) return release(os, h->object), e;
        return name(p, h->object, h->range, handle);
    }
    Error make_queue(Program &p, uint64_t priority, uint32_t &handle) {
        const Error bad = check_queue(p.connection.rights, priority);
        if (bad != Error::Ok) return bad;
        Queue *const q = os.make<Queue>(Kind::Queue, sizeof(Queue));
        if (!q) return Error::NoMemory;
        begin(p, &q->object);
        q->level = uint32_t(priority);
        q->page = extra.at(&q->object).page = static_cast<g57_queue_page *>(os.allocate(sizeof(g57_queue_page)));
        Error e = q->page ? turns.queue_open(p.connection, *q) : Error::NoMemory;
        if (e == Error::Ok) {
            e = add_handle(os, p.space.lock, p.handles, q->object, handle);
            if (e == Error::Ok) return e;
            turns.queue_close(*q);
        }
        return release(os, q->object), e;
    }
    Error make_timeline(Program &p, uint32_t &handle, TestOs::Shared *event = nullptr) {
        Timeline *const t = os.make<Timeline>(Kind::Timeline, sizeof(Timeline));
        if (!t) return Error::NoMemory;
        begin(p, &t->object);
        if (!event) t->copy = extra.at(&t->object).copy = static_cast<uint64_t *>(os.allocate(8));
        Error e = event ? turns.event_open(p.connection, *t, os.retain_event(event)) : t->copy ? turns.timeline_open(p.connection, *t) : Error::NoMemory;
        if (e == Error::Ok) {
            e = add_handle(os, p.space.lock, p.handles, t->object, handle);
            if (e == Error::Ok) return e;
            turns.timeline_close(*t);
        }
        return release(os, t->object), e;
    }
    Object *take(Program &p, uint32_t handle, Kind kind) {
        os.lock(p.space.lock);
        Object *const o = p.handles.take(handle, kind);
        if (o && p.freed.count(handle)) die("handle %#x was freed, and leads to an object", handle);
        os.unlock(p.space.lock);
        return o;
    }
    Error free_handle(Program &p, uint64_t scalar) {
        uint32_t handle;
        if (!narrow(scalar, handle)) return Error::NoHandle;
        os.lock(p.space.lock);
        Object *const o = p.handles.remove(handle);
        os.unlock(p.space.lock);
        if (!o) return Error::NoHandle;
        if (!p.freed.insert(handle).second) die("handle %#x is freed twice, and the second time it is another object", handle);
        drop_handle(p, *o);
        return Error::Ok;
    }
    Error signal(Program &p, uint64_t scalar, uint64_t value) {
        uint32_t handle;
        Object *const o = narrow(scalar, handle) ? take(p, handle, Kind::Timeline) : nullptr;
        if (!o) return Error::NoHandle;
        const Error e = turns.signal(reinterpret_cast<Timeline &>(*o), value);
        release(os, *o);
        return e;
    }
    Error wait(Program &p, const g57_wait &w) {
        Point point[G57_WAIT_POINTS];
        Error e = read_wait(os, p.handles, p.space.lock, w, point);
        if (e != Error::Ok) return e;
        e = turns.wait(p.connection, point, w.points, w.all, w.timeout_us);
        drop_points(os, point, w.points);
        return e;
    }
    /* In short what the macOS side does, without its waiting: only for memory that is no surface's */
    void purge(Program &p, uint64_t scalar, uint64_t state) {
        uint32_t handle;
        Object *const o = narrow(scalar, handle) ? take(p, handle, Kind::Memory) : nullptr;
        if (!o) return;
        Memory &m = reinterpret_cast<Memory &>(*o);
        Extra &x = extra.at(o);
        if (check_purge(m, state) == Error::Ok && !m.surface && !x.freed) {
            if (state >= G57_PURGE_VOLATILE && x.stage == Extra::Here) x.stage = Extra::Leaving, retire(p, m.range);
            else if (state == G57_PURGE_KEEP && x.stage == Extra::Leaving) {
                /* As the real one does it under its own lock: nobody frees it in between */
                if (p.space.keep(m.range)) {
                    x.stage = Extra::Here;
                    if (x.freed) x.stage = Extra::Leaving, retire(p, m.range);
                }
            }
        }
        release(os, *o);
    }
    Error submit(Program &p, const std::vector<uint8_t> &request) {
        /* In memory that is exactly as long */
        auto *const copy = static_cast<uint8_t *>(std::malloc(request.size()));
        if (!request.empty()) std::memcpy(copy, request.data(), request.size());
        ++depth.requests;
        Submission *s;
        Error e = read_submission(os, p.handles, p.space.lock, p.connection, copy, request.size(), s);
        MUST((e == Error::Ok) == (s != nullptr));
        if (s) {
            judge(p, *s, copy, request.size());
            uint64_t number = 0;
            e = turns.submit(s, number);
            MUST((e == Error::Ok) == (number != 0));
            number ? void((++accepted, ++depth.accepted)) : drop_submission(os, s);
            gone |= e == Error::Gone;
        }
        std::free(copy);
        if (e != Error::Ok) ++depth.refused[uint32_t(e)];
        return e;
    }

    /* What a submission has to be, said once more and in another way than in g57_submit.hpp */
    static void judge(const Program &p, const Submission &s, const uint8_t *copy, uint64_t bytes) {
        g57_submit h;
        std::memcpy(&h, copy, sizeof h);
        MUST(h.version == G57_VERSION && h.flags <= 1 && s.continues == (h.flags == G57_CONTINUES) && bytes == 32ull + h.items * 40ull + (uint64_t{h.waits} + h.signals) * 16 + h.surfaces * 8ull + h.ranges * 24ull);
        MUST(s.items <= 64 && s.waits <= 32 && s.signals <= 32 && s.surfaces <= 256 && s.ranges <= 1024);
        MUST(s.items == h.items && s.waits == h.waits && s.signals == h.signals && s.surfaces <= h.surfaces && s.ranges <= h.ranges);
        const auto good = [](const Object &o, Kind k) { return o.kind == k && o.references; };
        MUST(s.connection == &p.connection && s.queue && good(s.queue->object, Kind::Queue) && s.queue->connection == &p.connection);
        for (uint32_t i = 0; i < s.items; ++i) {
            const Item &t = s.item[i];
            MUST(t.kind == G57_PASS || t.kind == G57_COMPUTE);
            MUST(!(t.first % 128) && !(t.fragment % 128) && t.first < G57_HIGHEST && t.fragment < G57_HIGHEST);
            MUST((t.first || t.kind == G57_PASS) && (t.fragment != 0) == (t.kind == G57_PASS) && (t.heap != nullptr) == (t.kind == G57_PASS && t.first));
            MUST((!t.first || t.first >= G57_LOWEST) && (!t.fragment || t.fragment >= G57_LOWEST));
            MUST(!t.heap || good(t.heap->object, Kind::Heap));
            for (uint32_t k = i; k < 64; ++k) MUST(!(t.after >> k & 1));
        }
        for (uint32_t i = 0; i < s.waits + s.signals; ++i) {
            const Object &o = s.wait[i].timeline->object;
            MUST(!s.wait[i].admitted);
            if (i < s.waits && o.kind == Kind::Queue) MUST(good(o, Kind::Queue) && reinterpret_cast<const Queue &>(o).connection == &p.connection && &o != &s.queue->object);
            else MUST(good(o, Kind::Timeline) && s.wait[i].timeline->connection == &p.connection);
        }
        for (uint32_t i = 0; i < s.surfaces; ++i) {
            const SurfaceUse &u = s.surface[i];
            MUST(good(u.memory->object, Kind::Memory) && u.surface && u.memory->surface == u.surface && u.submission == &s && u.access >= 1 && u.access <= 3);
            MUST(!(u.access & 2) || u.memory->gpu_writes || s.surfaces < h.surfaces); /* if joined, the right may come from the other handle */
            for (uint32_t k = 0; k < i; ++k) MUST(s.surface[k].surface != u.surface);
        }
        for (uint32_t i = 0; i < s.ranges; ++i) {
            const CacheRange &r = s.range[i];
            MUST(good(r.memory->object, Kind::Memory) && r.memory->cpu == G57_CACHED && r.access >= 1 && r.access <= 3);
            MUST(r.bytes && r.bytes <= r.memory->range.bytes && r.offset <= r.memory->range.bytes - r.bytes);
            MUST(!(r.access & 2) || r.memory->gpu_writes);
            for (uint32_t k = 0; k < i; ++k) MUST(s.range[k].memory != r.memory || s.range[k].offset + s.range[k].bytes < r.offset);
        }
    }

    /* ---- Calls out of the input ---- */

    const Known *some(const Program &p, Kind kind) {
        std::vector<const Known *> of;
        for (const Known &k : p.known)
            if (k.kind == kind) of.push_back(&k);
        return of.empty() ? nullptr : of[in.below(uint32_t(of.size()))];
    }
    uint32_t handle(const Program &p, Kind kind) {
        const Known *k = some(p, kind);
        if (in.rarely() && !p.known.empty()) k = &p.known[in.below(uint32_t(p.known.size()))];
        return uint32_t(in.number(k ? k->handle : 0));
    }
    /* Where a job may write: wherever no chain can be */
    uint64_t target(const Program &p, bool heap) {
        for (uint32_t i = 0; i < 4; ++i)
            if (const Known *const k = some(p, heap ? Kind::Heap : Kind::Memory); k && !k->chains && (k->writes || in.rarely())) return k->address + in.below(4) * 4096u;
        return !in.rarely() ? 0 : in.below(2) ? G57_LOWEST + in.byte() * 64u : kOthers + in.below(16) * 0x10000u;
    }
    uint64_t chain(const Program &p) {
        for (uint32_t i = 0; i < 4; ++i)
            if (const Known *const k = some(p, Kind::Memory); k && k->chains) return k->address + in.below(16) * 128u;
        return kChains + in.below(8) * 128u;
    }
    void write_job(Program &p) {
        const Known *const of = some(p, Kind::Memory);
        if (!of || !of->chains) return;
        const Known known = *of, *const k = &known; /* the list may change when others go on */
        const uint32_t n = in.below(16), to = in.below(20);
        static constexpr uint32_t kTime[] = {1, 5, 50, 500, 5000, 60'000, 400'000, 2'500'000};
        Script s;
        s.us = kTime[in.below(8)];
        s.tasks = in.below(20);
        if (s.us > 100'000) s.tasks %= 4;
        const uint32_t what = in.byte();
        if (what & 1) s.write = target(p, false);
        if (what & 2) s.heap = target(p, true), s.heap_step = in.rarely() ? 2u << 20 : 4096u * (1 + in.below(64));
        if (what & 4) s.read = target(p, false), s.flags |= what & 8 ? uint32_t{Script::Execute} : 0u;
        if (what & 16) s.count = target(p, false);
        if (in.rarely()) s.at = in.below(8), s.flags |= in.below(2) ? uint32_t{Script::Endless} : uint32_t{Script::Deaf};
        else if (in.rarely()) s.at = in.below(8), s.end = in.below(2) ? 0x40 + in.below(0x22) : 0x60;
        else if (in.rarely()) s.at = in.below(8), s.flags |= Script::Bus, s.read = target(p, false);
        if (in.below(4) == 3) s.flags |= Script::Copies;
        uint64_t next = to < 16 ? k->address + to * 128u : in.rarely() ? in.wide() : 0;
        if (to <= n) s.us = std::max(s.us, 5000u); /* a circle, which should not take us as long as the GPU */
        Job j = script_job(s, next);
        if (in.rarely()) j = value_job(target(p, false), in.wide(), next);
        /* A program may write while the GPU reads, but what comes of it nobody can say, nor can the model */
        Object *const o = take(p, k->handle, Kind::Memory);
        if (!o) return;
        if (model.empty()) os.write(reinterpret_cast<Memory &>(*o), n * 128u, j.data(), sizeof j);
        release(os, *o);
    }
    std::vector<uint8_t> request(const Program &p) {
        std::vector<uint8_t> b(sizeof(g57_submit));
        const auto put = [&b](const auto &v) { b.insert(b.end(), reinterpret_cast<const uint8_t *>(&v), reinterpret_cast<const uint8_t *>(&v + 1)); };
        g57_submit h{G57_VERSION, handle(p, Kind::Queue), 0, 0, 0, 0, 0, 0};
        const uint32_t shape = in.byte();
        h.items = shape == 0xff ? 62 + in.below(4) : shape % 5;
        h.waits = in.byte() % 8 > 5 ? 1 + in.below(2) : 0;
        h.signals = in.below(3);
        h.flags = uint32_t(in.number(in.byte() >= 0xc0));
        if (!some(p, Kind::Timeline) && !in.rarely()) h.waits = h.signals = 0;
        h.surfaces = in.byte() % 4 == 3 ? 1 + in.below(4) : 0;
        h.ranges = shape == 0xfe ? 1020 + in.below(6) : in.below(5);
        for (uint32_t i = 0; i < h.items; ++i) {
            g57_item t{};
            const uint32_t how = in.byte() & (some(p, Kind::Heap) ? 255u : 191u);
            t.kind = how % 3 ? G57_PASS : G57_COMPUTE;
            t.flags = how >> 7;
            if (t.kind == G57_COMPUTE || how & 64) t.first = in.number(chain(p));
            if (t.kind == G57_PASS) t.fragment = in.number(chain(p));
            if (t.kind == G57_PASS && t.first) t.heap = handle(p, Kind::Heap);
            t.after = how & 32 && i ? in.number(in.byte() & ((i < 8 ? 1u << i : 256u) - 1u)) : 0;
            put(t);
        }
        for (uint32_t i = 0; i < h.waits + h.signals; ++i) put(g57_point{handle(p, i < h.waits && in.below(4) == 3 ? Kind::Queue : Kind::Timeline), in.rarely(), in.rarely() ? in.wide() : in.below(8)});
        for (uint32_t i = h.surfaces; i--;) {
            const Known *k = nullptr;
            for (uint32_t n = 0; n < 3 && !(k && k->surface); ++n) k = some(p, Kind::Memory);
            if (!(k && k->surface) && !in.rarely()) { --h.surfaces; continue; }
            put(g57_surface{uint32_t(in.number(k ? k->handle : 0)), uint32_t(in.number((k && k->writes) || in.rarely() ? 1 + in.below(3) : 1))});
        }
        for (uint32_t i = h.ranges; i--;) {
            const Known *k = nullptr;
            for (uint32_t n = 0; n < 3 && !(k && k->cached); ++n) k = some(p, Kind::Memory);
            if (!(k && k->cached) && !in.rarely()) { --h.ranges; continue; }
            const uint64_t size = k ? k->bytes : G57_PAGE, offset = in.byte() * size / 256;
            put(g57_range{uint32_t(in.number(k ? k->handle : 0)), uint32_t(in.number((k && k->writes) || in.rarely() ? 1 + in.below(3) : 1)), in.number(offset), in.number(1 + in.byte() * (size - offset - 1) / 255)});
        }
        std::memcpy(b.data(), &h, sizeof h);
        if (in.rarely()) /* and now anything */
            for (uint32_t n = 1 + in.below(4); n--;) {
                const size_t at = (in.byte() << 8 | in.byte()) % (b.size() / 4) * 4;
                uint32_t v;
                std::memcpy(&v, &b[at], 4), v = uint32_t(in.number(v)), std::memcpy(&b[at], &v, 4);
            }
        if (in.rarely()) b.resize(in.below(2) ? b.size() + in.byte() : in.byte() % (b.size() + 1));
        return b;
    }
    void call(Program &p, uint32_t what) {
        uint32_t h = 0;
        switch (what) {
        case 0: case 1: { /* for chains, or not */
            const bool chains = what == 0;
            g57_memory m{in.number((chains ? kChains : kOthers) + in.below(16) * 0x10000u), in.number(G57_PAGE * (1 + in.below(4))), 0, 0};
            m.kind = chains ? G57_DATA : uint32_t(in.number(in.below(4) % 3)), m.cpu = chains ? G57_WRITE_COMBINED : uint32_t(in.number(in.below(4) % 2));
            /* What the CPU never writes may be anywhere. Chains only where no job writes */
            const bool there = m.address >= kChains - (1u << 24) && m.address < kChains + (1u << 28);
            if (chains != there) return;
            if (make_memory(p, m, nullptr, false, h) == Error::Ok) p.known.push_back({h, Kind::Memory, m.address, m.bytes, chains, m.cpu == G57_CACHED, m.kind == G57_DATA, false});
            return;
        }
        case 2: {
            const g57_surface_memory m{in.number(kOthers + in.below(16) * 0x10000u), uint32_t(in.number(1 + in.below(3))), uint32_t(in.number(in.below(2)))};
            if (check_surface_memory(m) != Error::Ok || m.surface > 3u) return;
            if (m.address < kOthers) return;
            const g57_memory as{m.address, G57_PAGE * m.surface, G57_DATA, G57_CACHED};
            if (make_memory(p, as, &surface[m.surface - 1], m.writes, h) == Error::Ok) p.known.push_back({h, Kind::Memory, as.address, as.bytes, false, true, m.writes != 0, true});
            return;
        }
        case 3: {
            const g57_heap m{in.number(kHeaps + in.below(8) * (8ull << 20)), in.number((1 + in.below(6)) * (2ull << 20))};
            if (m.address < kHeaps - (1u << 30)) return;
            if (make_heap(p, m, h) == Error::Ok) p.known.push_back({h, Kind::Heap, m.address, m.bytes, false, false, true, false});
            return;
        }
        case 4:
            if (make_queue(p, in.number(in.below(2) + (p.connection.rights == G57_DISPLAY)), h) == Error::Ok) p.known.push_back({h, Kind::Queue, 0, 0, false, false, false, false});
            return;
        case 5:
            if (in.rarely()) /* more than the first table of handles has room for */
                for (uint32_t i = 0; i < 70 && make_timeline(p, h) == Error::Ok; ++i) {}
            if (make_timeline(p, h, in.below(3) ? nullptr : event[in.below(2)]) == Error::Ok) p.known.push_back({h, Kind::Timeline, 0, 0, false, false, false, false});
            return;
        case 6: {
            const uint32_t n = handle(p, Kind::Timeline);
            (void)signal(p, in.number(n), in.number(in.below(8)));
            return;
        }
        case 7: {
            const size_t n = p.known.empty() ? 0 : in.byte() % p.known.size();
            (void)free_handle(p, in.number(p.known.empty() ? 0 : p.known[n].handle));
            if (in.below(4) && n < p.known.size()) p.known.erase(p.known.begin() + ptrdiff_t(n)); /* else it is tried again */
            return;
        }
        case 8: {
            g57_wait w{};
            static constexpr uint64_t kTimes[] = {0, 50, 5000, 300'000, 300'000, ~0ull - 5, ~0ull, ~0ull};
            w.points = uint32_t(in.number(1 + in.below(3))), w.all = uint32_t(in.number(in.below(2))), w.timeout_us = kTimes[in.below(8)];
            for (uint32_t i = 0; i < 3; ++i) w.point[i] = {handle(p, in.below(2) ? Kind::Queue : Kind::Timeline), in.rarely(), in.below(6)};
            (void)wait(p, w);
            return;
        }
        case 9: {
            const uint32_t n = handle(p, Kind::Memory);
            return purge(p, in.number(n), in.number(in.below(4)));
        }
        case 10: return write_job(p);
        default: { const auto r = request(p); (void)submit(p, r); return; }
        }
    }
    /* A program that has what is needed for work */
    void equip(Program &p) {
        for (const uint32_t what : {0u, 1u, 3u, 4u, 5u}) call(p, what);
        for (uint32_t i = 0; i < 6; ++i) write_job(p);
    }
    /* One thread: calls from the input, in any connection */
    void thread(uint32_t me) {
        while (!in.empty()) {
            const uint32_t b = in.byte(), what = b & 63u, n = b >> 6 < 3u ? b >> 6 : 3u + in.below(kSlotsOfPrograms - 3u);
            Program *p = slot[n];
            if (!p) {
                p = open(n, n % 4 == 1 ? G57_DISPLAY : G57_DRAW, n % 3 == 2 ? 200 : 100);
                if (!p) {
                    os.nap(100);
                    continue;
                }
                ++p->inside, equip(*p), leave(*p);
                continue;
            }
            ++p->inside;
            if (what < 44) call(*p, what < 22 ? what % 11 : 11);
            if (what < 22 && !(some(*p, Kind::Queue) && some(*p, Kind::Memory))) equip(*p);
            if (what >= 44 && what < 56)
                for (uint32_t k = 1 + in.below(3); k--;) write_job(*p);
            switch (what) {
            case 56: close(*p); break;
            case 57: in.below(2) ? os.event_signal(event[in.below(2)], in.below(8)) : os.nap(in.byte() * 4u); break;
            case 58: os.nap(in.byte() * 2000u); break;
            case 59: {
                const uint32_t other = program_thread[(me + 1) % 3];
                if (other != ~0u) os.abort(other);
                break;
            }
            case 60: os.fail_at = 1 + in.below(12), troubled = true; break;
            case 61: (in.below(2) ? os.tables_fail_at : in.below(2) ? os.listens_fail_at : os.pieces_fail_at) = 1 + in.below(4), troubled = true; break;
            case 62: { g57_counters c; turns.counters(c); MUST(c.programs <= 5 && c.connections <= 5 * kConnections && c.bytes <= kAll); break; }
            case 63: trouble(); break;
            default: break;
            }
            leave(*p);
        }
    }
    uint32_t program_thread[3] = {~0u, ~0u, ~0u};
    /* The GPU itself goes wrong */
    void trouble() {
        const uint32_t what = in.byte();
        if (what < 0xc0u) return;
        troubled = true;
        switch (what & 7u) {
        case 0: model.silent_resets[1] = 1; break;
        case 1: model.silent_resets[1] = model.silent_resets[2] = 1; break;
        case 2: os.power_fails = 1; break;
        default: model.loud_commands = in.below(8), model.silent_commands = 1; break;
        }
    }
    /* Beside them, and it has to get on. Each round: a small submission, and behind it a chain that writes twice, the second time into memory that is freed as soon as the submission is
     * accepted, and two passes that share a heap */
    void honest() {
        Program *p = open(kSlotsOfPrograms, G57_DRAW, 300);
        if (!p) return;
        ++p->inside;
        uint32_t memory = 0, queue = 0, timeline = 0, heap = 0;
        bool good = make_memory(*p, {kChains, G57_PAGE, G57_DATA, G57_WRITE_COMBINED}, nullptr, false, memory) == Error::Ok;
        good = good && make_queue(*p, G57_NORMAL, queue) == Error::Ok && make_timeline(*p, timeline) == Error::Ok && make_heap(*p, {kHeaps, 2u << 20}, heap) == Error::Ok;
        if (!good) MUST(troubled || gone);
        Memory *const m = good ? reinterpret_cast<Memory *>(take(*p, memory, Kind::Memory)) : nullptr;
        Queue *const q = good ? reinterpret_cast<Queue *>(take(*p, queue, Kind::Queue)) : nullptr;
        for (uint64_t round = 1; good && round < 5; ++round) {
            const uint64_t value = round * 0x1234567, other = kOthers + round * G57_PAGE;
            uint32_t scratch = 0;
            if (make_memory(*p, {other, G57_PAGE, G57_DATA, G57_NO_CPU}, nullptr, false, scratch) != Error::Ok) { MUST(troubled || gone); break; }
            Script vertices, pixels;
            vertices.heap = kHeaps + round * 4096, pixels.read = kChains + 1024;
            const Job job[] = {value_job(kChains + 1024, value, kChains + 128), value_job(other, value), script_job(vertices), script_job(pixels), script_job(vertices), script_job(pixels), script_job({})};
            os.write(*m, 0, job, sizeof job);
            struct { g57_submit head; g57_item item[3]; g57_point signal; } r{
                {G57_VERSION, queue, 3, 0, 1, 0, 0, 0},
                {{G57_COMPUTE, 0, 0, 0, kChains, 0, 0}, {G57_PASS, 0, heap, 0, kChains + 256, kChains + 384, 0}, {G57_PASS, 0, heap, 0, kChains + 512, kChains + 640, 0}},
                {timeline, 0, round}};
            const auto *const bytes = reinterpret_cast<const uint8_t *>(&r);
            struct { g57_submit head; g57_item item; } before{{G57_VERSION, queue, 1, 0, 0, 0, 0, 0}, {G57_COMPUTE, 0, 0, 0, kChains + 768, 0, 0}};
            const auto *const small = reinterpret_cast<const uint8_t *>(&before);
            Error e = submit(*p, {small, small + sizeof before});
            if (e == Error::Ok) e = submit(*p, {bytes, bytes + sizeof r});
            (void)free_handle(*p, scratch);
            if (e != Error::Ok) { MUST(troubled || gone); break; }
            g57_wait w{};
            w.points = 1, w.timeout_us = 60'000'000, w.point[0] = {timeline, 0, round};
            const Error f = wait(*p, w);
            if (f == Error::Gone) { gone = true; break; }
            if (f != Error::Ok) die("the honest program has waited for a minute (%u)", uint32_t(f));
            const g57_record &done = q->page->record[2 * round];
            MUST(done.number == 2 * round && q->page->finished >= 2 * round);
            if (done.result == G57_OK) {
                MUST(os.read<uint64_t>(*m, 1024) == value);
                ++depth.honest;
            } else if (!troubled) die("the honest program's job has ended with error %u, item %u, status %#x, address %#llx", done.result, done.item, done.status, (unsigned long long)done.address);
            os.nap(in.below(4) * 500u);
        }
        if (m) release(os, m->object);
        if (q) release(os, q->object);
        close(*p), leave(*p);
    }

    void run() {
        self = this;
        os.on_destroy = destroyed, os.on_retired = retired, os.on_connection_gone = connection_gone;
        os.switch_odds = 3 + in.below(6);
        static constexpr uint32_t kLinger[] = {0, 1, 20, 7000};
        const uint32_t linger = kLinger[in.below(4)]; /* ms between the last call and the end, so that work gets done */
        /* The kernel's own space, and a job that does nothing */
        const uint64_t page = model.take_page(Use::Data, false).pa;
        uint32_t dummy[kDummyBytes / 4];
        kernel.map(0x10000, page, kPageBytes, PlainSpace::May::Read);
        write_dummy(dummy, 0x10000), model.cpu_write(page, dummy, sizeof dummy);
        kernel_pages = model.pages();
        const uint64_t rest = in.below(2) ? 2000 : ~0ull;
        MUST(turns.init(kAll, kOne, kernel.root(), 0x10000, rest));
        bool lost = false;
        for (auto &e : event) e = os.make_event(&e != event); /* the second one can go back */
        os.run([&] {
            os.threads(turns);
            bool done[4]{};
            const uint32_t good = os.spawn("honest", [&] { honest(), done[3] = true; });
            for (uint32_t i = 0; i < 3; ++i) program_thread[i] = os.spawn("program", [&, i] { thread(i), done[i] = true; });
            for (uint32_t i = 0; i < 2000 && !(done[0] && done[1] && done[2] && in.empty()); ++i) os.nap(200);
            in.at = in.end;
            os.nap(linger * 1000u);
            /* Who still waits only comes back by this */
            const auto close_all = [&] {
                for (uint32_t n = 0; n < kSlotsOfPrograms; ++n)
                    if (Program *const p = slot[n]) ++p->inside, close(*p), leave(*p);
            };
            os.wait_for([&] { close_all(); return done[0] && done[1] && done[2]; }, 60'000'000, "the end of the programs' calls");
            close_all();
            os.join(good);
            for (uint32_t i = 0; i < 3; ++i) os.join(program_thread[i]);
            g57_counters c;
            for (const uint64_t end = os.now() + 30'000'000; programs && os.now() < end;) os.nap(1000);
            if (programs) { /* if the GPU was given up, what it may reach stays for ever */
                const uint64_t before = programs;
                if (Program *const p = open(kSlotsOfPrograms, G57_DRAW, 400)) ++p->inside, close(*p), leave(*p);
                lost = troubled && gone;
                if (!lost) die("%llu programs are still there 30 s after they were closed", (unsigned long long)before);
            }
            turns.halt();
            depth.given_up += gone;
            turns.counters(c);
            depth.chains += c.chains, depth.stopped += c.stopped, depth.hard_stops += c.hard_stops, depth.faults += c.faults, depth.pieces += c.pieces;
            depth.resets += c.resets, depth.power_offs += c.power_offs, ++depth.runs;
            for (auto *e : event) os.drop_event(e);
            if (lost) return;
            os.wait_for([&] { return !os.events_left(); }, 1'000'000, "the end of the events");
            MUST(!programs);
            MUST(c.submissions == accepted && !c.programs && !c.connections && !c.queues && !c.bytes);
        });
        if (lost) return;
        MUST(extra.empty());
        for (const Surface &s : surface) MUST(!s.newest && !s.waiting && !s.going);
        os.nothing_left(kernel_pages);
    }
};
} // namespace

/* World says what is left; only after the GPU was given up is that not nothing. And AddressSanitizer would keep the stacks of fibers that never end */
extern "C" const char *__asan_default_options() { return "detect_leaks=0:detect_stack_use_after_return=0:quarantine_size_mb=32"; }
/* Short inputs and single bytes don't make a program. So now and then a stretch of anything comes in, which the input's reader turns into calls */
extern "C" size_t LLVMFuzzerMutate(uint8_t *data, size_t size, size_t most);
extern "C" size_t LLVMFuzzerCustomMutator(uint8_t *data, size_t size, size_t most, unsigned seed) {
    std::minstd_rand random(seed);
    const uint32_t what = random() % 8;
    if (what > 1 || most < 64) return LLVMFuzzerMutate(data, size, most);
    const size_t at = what ? random() % (size + 1) : size, n = std::min<size_t>(16 + random() % 600, most - at);
    for (size_t i = at; i < at + n; ++i) data[i] = uint8_t(random() >> 8);
    return std::max(size, at + n);
}
extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 8) return 0;
    auto w = std::make_unique<World>(data, size);
    w->run();
    return 0;
}
