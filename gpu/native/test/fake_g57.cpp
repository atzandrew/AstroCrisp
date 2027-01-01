// SPDX-License-Identifier: MIT
/* IOKit with our kernel driver behind it, inside the program itself and on Linux: for kernel_test.c and g57_kernel.c on this computer. Requests and
 * handles are checked by the driver's own code (g57_submit.hpp, g57_objects.hpp). Its scheduler and page tables are not in here; those have their tests
 * in kext/g57/test. "Write value" jobs do what they say, one chain at a time and 1 us a job; of others nothing happens.
 *
 * NO_GPU: nothing is run. FAKE_BUG=n makes the mistake n, to see that kernel_test finds it */
#include "g57_submit.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <sys/mman.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

#include <IOKit/IOKitLib.h>

using namespace astro::g57;
namespace {

enum Bug { kNoOrder = 1, kUnmapsAtOnce, kFaultsAreSilent, kLosesOneJob, kLeaks, kGoesBack, kNotZero, kNoLimits, kWritesAnywhere, kFreesTwice, kBugs };
const int bug = getenv("FAKE_BUG") ? atoi(getenv("FAKE_BUG")) : 0;
const bool dry = getenv("NO_GPU") != nullptr;

constexpr uint64_t kAll = 1ull << 30, kLargest = 512ull << 20, kSlice = 256, kLongest = 5'000'000;
auto &big = *new std::mutex; /* for everything */
/* never destroyed, as the GPU still sleeps on them when the program ends */
auto &changed = *new std::condition_variable, &work = *new std::condition_variable;
g57_counters count;

uint64_t now_us() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000000 + uint64_t(t.tv_nsec) / 1000;
}

struct Shown { void *kernel, *program; }; /* a page that the program can only read */
Shown show() {
    const int fd = memfd_create("page", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, G57_PAGE)) abort();
    const Shown s{mmap(nullptr, G57_PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0), mmap(nullptr, G57_PAGE, PROT_READ, MAP_SHARED, fd, 0)};
    return close(fd), s;
}
void hide(const Shown &s) { munmap(s.kernel, G57_PAGE), munmap(s.program, G57_PAGE); }

struct FakeConnection;
struct FakeMemory { Memory m; FakeConnection *c; uint8_t *cpu; uint32_t state; bool gone; };
struct FakeHeap { Heap h; FakeConnection *c; uint8_t *cpu; std::vector<bool> there; bool gone; };
struct FakeQueue { Queue q; Shown page; };
struct FakeTimeline { Timeline t; uint32_t place; };
struct FakeConnection : Connection {
    Handles handles;
    std::map<uint64_t, Object *> ranges;
    std::vector<Submission *> flight; /* oldest first */
    std::vector<bool> places;
    Shown values;
    uint64_t submitted, bytes;
};
auto &connections = *new std::vector<FakeConnection *>; /* all there ever were: index + 1 is its port */
Account account;

Range &range_of(Object &o) { return reinterpret_cast<Memory &>(o).range; } /* the same place in a heap */
bool &gone_of(Object &o) { return o.kind == Kind::Heap ? reinterpret_cast<FakeHeap &>(o).gone : reinterpret_cast<FakeMemory &>(o).gone; }

struct Lock {};
struct Os {
    void lock(Lock &) { big.lock(); }
    void unlock(Lock &) { big.unlock(); }
    void *allocate(uint64_t n) { return calloc(1, n); }
    void release(void *p, uint64_t) { free(p); }
    void destroy(Object &o) { /* without the lock */
        std::unique_lock l(big);
        --count.objects;
        switch (o.kind) {
        case Kind::Memory: {
            auto &m = reinterpret_cast<FakeMemory &>(o);
            count.bytes -= m.m.range.bytes, m.c->account->bytes -= m.m.range.bytes, munmap(m.cpu, m.m.range.bytes);
            return delete &m;
        }
        case Kind::Heap: {
            auto &h = reinterpret_cast<FakeHeap &>(o);
            munmap(h.cpu, h.h.range.bytes);
            return delete &h;
        }
        case Kind::Queue: hide(reinterpret_cast<FakeQueue &>(o).page); return delete &reinterpret_cast<FakeQueue &>(o);
        case Kind::Timeline: {
            auto &t = reinterpret_cast<FakeTimeline &>(o);
            static_cast<FakeConnection *>(t.t.connection)->places[t.place] = false;
            return delete &t;
        }
        default: abort();
        }
    }
} os;
Lock no_lock;

/* ---- The GPU ---- */

struct Fault { uint32_t result, status; uint64_t address; };

/* Where the CPU finds so many bytes, null: a fault */
uint8_t *reach(FakeConnection &c, uint64_t at, uint64_t bytes, bool writes, const Heap *heap) {
    auto i = c.ranges.upper_bound(at);
    if (i == c.ranges.begin()) return nullptr;
    Object &o = *(--i)->second;
    const Range &r = range_of(o);
    if (at - r.first >= r.bytes || bytes > r.bytes - (at - r.first)) return nullptr;
    if (o.kind == Kind::Heap) {
        auto &h = reinterpret_cast<FakeHeap &>(o);
        const uint64_t piece = (at - r.first) / kHeapPiece;
        if (!h.there[piece]) {
            if (&h.h != heap) return nullptr;
            h.there[piece] = true, ++count.pieces;
        }
        return h.cpu + (at - r.first);
    }
    auto &m = reinterpret_cast<FakeMemory &>(o);
    if ((writes && !m.m.gpu_writes && bug != kWritesAnywhere) || m.state != G57_PURGE_KEEP) return nullptr;
    return m.cpu + (at - r.first);
}
/* Goes on at `head` for a while. True: the chain has ended, or has a fault */
bool run(FakeConnection &c, Item &i, const Heap *heap, uint64_t &jobs, Fault &f) {
    for (jobs = 0; i.head && jobs < kSlice; ++jobs) {
        uint8_t *const header = reach(c, i.head, 128, true, heap);
        if (!header) return f = {G57_PAGE_FAULT, 0xc2, i.head}, true;
        uint32_t w[16];
        memcpy(w, header, sizeof w);
        const uint32_t type = w[4] >> 1 & 127;
        if (!type) return f = {G57_JOB_FAULT, 0x58, i.head}, true;
        if (type == 2) {
            const uint64_t to = w[8] | uint64_t(w[9]) << 32, bytes = w[10] >= 4 && w[10] <= 7 ? 1u << (w[10] - 4) : 8, value = w[10] >= 4 ? w[12] | uint64_t(w[13]) << 32 : w[10] == 3 ? 0 : now_us();
            uint8_t *const p = reach(c, to, bytes, true, heap);
            if (!p) return f = {G57_PAGE_FAULT, 0xc2, to}, true;
            memcpy(p, &value, bytes), __atomic_store_n(reinterpret_cast<uint32_t *>(header), 1u, __ATOMIC_RELEASE);
        }
        i.head = w[6] | uint64_t(w[7]) << 32;
    }
    return !i.head;
}

/* ---- What comes when ---- */

void raise(Timeline &t, uint64_t value) {
    if (value > t.value || bug == kGoesBack) *t.copy = t.value = value;
}
void finish(FakeConnection &c, Submission &s, const Fault &f, uint32_t item) { /* it is still in `flight` */
    Queue &q = *s.queue;
    s.state = SubmissionState::Done;
    g57_record &r = q.page->record[s.number % G57_RECORDS];
    r.number = 0, r.result = f.result, r.status = f.status, r.item = item, r.address = f.address, r.gpu_start = s.gpu_start, r.gpu_end = s.gpu_end;
    __atomic_store_n(&r.number, s.number, __ATOMIC_RELEASE);
    if (!f.result || bug != kFaultsAreSilent)
        for (uint32_t i = 0; i < s.signals; ++i) raise(*s.signal[i].timeline, s.signal[i].value);
    count.faults += f.result == G57_PAGE_FAULT || f.result == G57_JOB_FAULT, count.hard_stops += f.result == G57_TOO_LONG;
}
/* What can go on does. Returns what has ended, to be dropped without the lock */
void look(FakeConnection &c, std::vector<Submission *> &dropped, std::vector<Object *> &released) {
    for (bool again = true; again;) {
        again = false;
        for (Submission *s : c.flight) {
            Queue &q = *s->queue;
            if (s->state == SubmissionState::Queued) {
                bool ready = q.admitted + 1 == s->number;
                for (uint32_t i = 0; i < s->waits; ++i) ready &= s->wait[i].timeline->value >= s->wait[i].value;
                const bool cancelled = c.life != Life::Open || (q.closing && !ready);
                if (!ready && !cancelled) continue;
                q.admitted = s->number, __atomic_store_n(&q.page->admitted, q.admitted, __ATOMIC_RELEASE), s->state = SubmissionState::Admitted, again = true;
                if (cancelled) { finish(c, *s, {G57_CANCELLED, 0, 0}, 0); continue; }
            }
            if (s->state != SubmissionState::Admitted) continue;
            if (c.life != Life::Open) { finish(c, *s, {G57_CANCELLED, 0, 0}, 0), again = true; continue; }
            bool all = true;
            for (uint32_t i = 0; i < s->items; ++i) all &= s->item[i].state == ItemState::Ended;
            if (all || dry) finish(c, *s, {}, 0), again = true;
        }
        for (auto i = c.flight.begin(); i != c.flight.end();) { /* in the order of each queue */
            Submission *const s = *i;
            if (s->state != SubmissionState::Done || s->queue->finished + 1 != s->number) { ++i; continue; }
            __atomic_store_n(&s->queue->page->finished, ++s->queue->finished, __ATOMIC_RELEASE);
            --c.account->submissions, dropped.push_back(s), i = c.flight.erase(i), again = true;
        }
    }
    for (auto i = c.ranges.begin(); i != c.ranges.end();) {
        Object &o = *i->second;
        if (gone_of(o) && (c.flight.empty() || c.flight.front()->serial > range_of(o).after || bug == kUnmapsAtOnce)) {
            if (bug != kLeaks || o.kind != Kind::Memory) released.push_back(&o);
            --count.retiring, i = c.ranges.erase(i);
        } else {
            ++i;
        }
    }
}

void gpu_thread() {
    Submission *last = nullptr;
    uint64_t turn = 0;
    std::unique_lock l(big);
    for (;;) {
        std::vector<Submission *> dropped;
        std::vector<Object *> released;
        Submission *best = nullptr;
        uint32_t item = 0;
        FakeConnection *of = nullptr;
        for (FakeConnection *c : connections) {
            if (c->life == Life::Gone) continue;
            look(*c, dropped, released);
            if (c->life == Life::Dying && c->flight.empty() && c->ranges.empty()) {
                c->life = Life::Gone;
                if (c->values.kernel) hide(c->values);
                --count.connections, --c->account->connections, count.programs = count.connections != 0;
            }
            for (Submission *s : c->flight) {
                if (s->state != SubmissionState::Admitted) continue;
                uint32_t n = 0;
                const auto blocked = [&](const Item &i) {
                    for (uint32_t k = 0; k < n; ++k)
                        if (i.after >> k & 1 && s->item[k].state != ItemState::Ended) return true;
                    for (Submission *e : c->flight)
                        if (i.after_earlier && e->queue == s->queue && e->number < s->number && e->state != SubmissionState::Done) return true;
                    return false;
                };
                while (n < s->items && (s->item[n].state == ItemState::Ended || blocked(s->item[n]))) ++n;
                if (bug == kNoOrder && n < s->items)
                    for (uint32_t k = n + 1; k < s->items; ++k) if (s->item[k].state == ItemState::Blocked) n = k;
                /* `blocked_since` is its last turn here */
                if (n < s->items && (!best || s->queue->level > best->queue->level || (s->queue->level == best->queue->level && s->blocked_since < best->blocked_since))) best = s, item = n, of = c;
            }
        }
        changed.notify_all();
        if (!dropped.empty() || !released.empty()) {
            l.unlock();
            for (Submission *s : dropped) drop_submission(os, s);
            for (Object *o : released) release(os, *o);
            l.lock();
            if (last && std::find(dropped.begin(), dropped.end(), last) != dropped.end()) last = nullptr;
            continue;
        }
        if (!best) { work.wait(l); continue; }
        if (last && last != best) {
            ++count.stops_asked, ++count.stopped;
            for (uint32_t i = 0; i < last->items && bug == kLosesOneJob; ++i)
                if (const uint8_t *p = last->item[i].head ? reach(static_cast<FakeConnection &>(*last->connection), last->item[i].head, 128, false, nullptr) : nullptr) memcpy(&last->item[i].head, p + 24, 8);
        }
        Item &i = best->item[item];
        const uint64_t began = now_us();
        uint64_t jobs;
        Fault f{};
        if (i.state == ItemState::Blocked) i.state = i.first ? ItemState::First : ItemState::Fragment, i.head = i.first ? i.first : i.fragment, ++count.chains;
        if (!best->gpu_start) best->gpu_start = began;
        best->blocked_since = ++turn;
        const bool ended = run(*of, i, i.heap, jobs, f);
        last = ended ? nullptr : best;
        if (!ended) {
            l.unlock();
            while (now_us() < began + jobs) usleep(20);
            l.lock();
            if (best->state != SubmissionState::Admitted) { last = nullptr; continue; } /* cannot be: only this thread ends one */
        }
        best->gpu_end = now_us(), best->gpu_us += best->gpu_end - began;
        if (!f.result && best->gpu_us > kLongest) f = {G57_TOO_LONG, 0x04, 0};
        if (f.result) {
            finish(*of, *best, f, item), last = nullptr;
        } else if (ended) {
            if (i.state == ItemState::First && i.fragment) i.state = ItemState::Fragment, i.head = i.fragment, ++count.chains;
            else i.state = ItemState::Ended;
        }
    }
}

/* ---- Calls ---- */

Error place(FakeConnection &c, Object &o, uint64_t first, uint64_t bytes) { /* with the lock */
    for (const auto &[at, other] : c.ranges)
        if (at < first + bytes && first < at + range_of(*other).bytes) return gone_of(*other) ? Error::Busy : Error::BadArgument;
    range_of(o).first = first, range_of(o).bytes = bytes, c.ranges[first] = &o;
    return Error::Ok;
}
void *pages(uint64_t bytes) { return mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); }

Error make_memory(FakeConnection &c, const g57_memory &in, g57_memory_made &out) {
    Error e = check_memory(in, kLargest);
    if (e != Error::Ok) return e;
    auto *const m = new FakeMemory{};
    m->c = &c, m->state = G57_PURGE_KEEP;
    m->m.object = {1, Kind::Memory}, m->m.type = uint8_t(in.kind), m->m.cpu = uint8_t(in.cpu), m->m.gpu_writes = in.kind == G57_DATA;
    {
        std::unique_lock l(big);
        e = c.account->bytes + in.bytes > kAll ? Error::NoResources : place(c, m->m.object, in.address, in.bytes);
        if (e != Error::Ok) return delete m, e;
        m->cpu = static_cast<uint8_t *>(pages(in.bytes));
        if (bug == kNotZero) m->cpu[8] = 1;
        count.bytes += in.bytes, c.account->bytes += in.bytes, ++count.objects;
    }
    out = {in.cpu ? uint64_t(m->cpu) : 0, in.bytes, 0, 0};
    return add_handle(os, no_lock, c.handles, m->m.object, out.handle);
}
Error make_heap(FakeConnection &c, const g57_heap &in, uint32_t &handle) {
    Error e = check_heap(in);
    if (e != Error::Ok) return e;
    auto *const h = new FakeHeap{};
    h->c = &c, h->h.object = {1, Kind::Heap}, h->there.resize(in.bytes / kHeapPiece);
    {
        std::unique_lock l(big);
        e = place(c, h->h.object, in.address, in.bytes);
        if (e != Error::Ok) return delete h, e;
        h->cpu = static_cast<uint8_t *>(pages(in.bytes)), ++count.objects;
    }
    return add_handle(os, no_lock, c.handles, h->h.object, handle);
}
Error make_queue(FakeConnection &c, uint64_t level, uint64_t *out) {
    const Error e = check_queue(c.rights, level);
    if (e != Error::Ok) return e;
    auto *const q = new FakeQueue{};
    {
        std::unique_lock l(big);
        if (c.account->queues >= kQueues) return delete q, Error::NoResources;
        ++c.account->queues, ++count.queues, ++count.objects;
    }
    q->page = show(), q->q.object = {1, Kind::Queue}, q->q.connection = &c, q->q.level = uint32_t(level), q->q.page = static_cast<g57_queue_page *>(q->page.kernel);
    uint32_t handle;
    const Error added = add_handle(os, no_lock, c.handles, q->q.object, handle);
    return out[0] = handle, out[1] = uint64_t(q->page.program), added;
}
Error make_timeline(FakeConnection &c, uint64_t *out) {
    auto *const t = new FakeTimeline{};
    {
        std::unique_lock l(big);
        if (!c.values.kernel) c.values = show(), c.places.resize(kTimelines);
        while (t->place < kTimelines && c.places[t->place]) ++t->place;
        if (t->place == kTimelines || (c.account->timelines >= kTimelines && bug != kNoLimits)) return delete t, Error::NoResources;
        c.places[t->place] = true, ++c.account->timelines, ++count.objects;
    }
    t->t.object = {1, Kind::Timeline}, t->t.connection = &c, t->t.copy = static_cast<volatile uint64_t *>(c.values.kernel) + t->place;
    *t->t.copy = 0;
    uint32_t handle;
    const Error e = add_handle(os, no_lock, c.handles, t->t.object, handle);
    return out[0] = handle, out[1] = uint64_t(c.values.program) + 8 * t->place, e;
}
void free_object(FakeConnection &c, Object &o) {
    {
        std::unique_lock l(big);
        if (o.kind == Kind::Memory || o.kind == Kind::Heap) { /* its reference goes when the GPU is done with it */
            gone_of(o) = true, range_of(o).after = c.accepted, ++count.retiring;
            return work.notify_all();
        }
        if (o.kind == Kind::Queue) reinterpret_cast<Queue &>(o).closing = true, --c.account->queues, --count.queues;
        if (o.kind == Kind::Timeline) --c.account->timelines;
        work.notify_all();
    }
    release(os, o);
}
Object *take(FakeConnection &c, uint64_t scalar, Kind kind) {
    uint32_t handle;
    std::unique_lock l(big);
    return narrow(scalar, handle) ? c.handles.take(handle, kind) : nullptr;
}
Error submit(FakeConnection &c, const void *in, uint64_t bytes, uint64_t &number) {
    Submission *s;
    Error e = read_submission(os, c.handles, no_lock, c, in, bytes, s);
    if (e != Error::Ok) return e;
    std::unique_lock l(big);
    Queue &q = *s->queue;
    if (c.life != Life::Open || q.closing) e = Error::Closed;
    else if (bug != kNoLimits && (q.accepted - q.finished >= G57_UNFINISHED || c.account->submissions >= kSubmissions)) e = Error::NoResources;
    if (e != Error::Ok) return l.unlock(), drop_submission(os, s), e;
    number = s->number = ++q.accepted, s->serial = ++c.accepted, s->state = SubmissionState::Queued;
    ++c.account->submissions, ++count.submissions, c.flight.push_back(s);
    return work.notify_all(), Error::Ok;
}
Error wait(FakeConnection &c, const g57_wait &in) {
    Point p[G57_WAIT_POINTS];
    Error e = read_wait(os, c.handles, no_lock, in, p);
    if (e != Error::Ok) return e;
    const uint64_t began = now_us();
    std::unique_lock l(big);
    for (;;) {
        uint32_t there = 0;
        for (uint32_t i = 0; i < in.points; ++i)
            there += (p[i].timeline->object.kind == Kind::Queue ? reinterpret_cast<Queue *>(p[i].timeline)->finished : p[i].timeline->value) >= p[i].value;
        const uint64_t passed = now_us() - began;
        if (c.life != Life::Open) e = Error::Closed;
        else if (there != in.points && !(there && !in.all)) e = passed >= in.timeout_us ? Error::TimedOut : Error::Busy;
        else e = Error::Ok;
        if (e != Error::Busy) break;
        changed.wait_for(l, std::chrono::microseconds(std::min<uint64_t>(in.timeout_us - passed, 1'000'000)));
    }
    l.unlock(), drop_points(os, p, in.points);
    return e;
}
Error purge(FakeConnection &c, uint64_t scalar, uint64_t state, uint64_t &before) {
    Object *const o = take(c, scalar, Kind::Memory);
    if (!o) return Error::NoHandle;
    auto &m = reinterpret_cast<FakeMemory &>(*o);
    const Error e = check_purge(m.m, state);
    if (e == Error::Ok) {
        std::unique_lock l(big);
        before = m.state;
        if (state == G57_PURGE_EMPTY) memset(m.cpu, 0, m.m.range.bytes);
        if (state) m.state = uint32_t(state);
    }
    return release(os, *o), e;
}

IOReturn answer(Error e) {
    static constexpr uint32_t kCode[] = {0, 0x2c2, 0x2f0, 0x2be, 0x2bd, 0x2c1, 0x2cd, 0x2d6, 0x2eb, 0x2ed, 0x2d5};
    return e == Error::Ok ? 0 : IOReturn(0xe0000000u | kCode[uint32_t(e)]);
}
template <class T> T as(const void *p) { T v; return memcpy(&v, p, sizeof v), v; }

} // namespace

extern "C" {
CFMutableDictionaryRef IOServiceMatching(const char *name) { return CFMutableDictionaryRef(const_cast<char *>(name)); }
io_service_t IOServiceGetMatchingService(mach_port_t, CFDictionaryRef name) { return !strcmp(reinterpret_cast<const char *>(name), G57_SERVICE); }
kern_return_t IOObjectRelease(io_object_t) { return 0; }

kern_return_t IOServiceOpen(io_service_t, task_port_t, uint32_t type, io_connect_t *out) {
    if (type > G57_MEASURE) return kIOReturnUnsupported;
    if (type == G57_DISPLAY || (type == G57_MEASURE && geteuid())) return kIOReturnNotPrivileged;
    std::unique_lock l(big);
    if (type == G57_DRAW && account.connections >= kConnections) return answer(Error::NoResources);
    static const bool started = (std::thread(gpu_thread).detach(), true);
    (void)started;
    auto *const c = new FakeConnection{};
    c->rights = type, c->account = &account;
    if (type == G57_DRAW) ++account.connections, ++count.connections, count.programs = 1;
    else c->life = Life::Gone; /* has nothing to do with the GPU */
    connections.push_back(c), *out = io_connect_t(connections.size());
    return 0;
}
kern_return_t IOServiceClose(io_connect_t n) {
    std::unique_lock l(big);
    if (!n || n > connections.size()) return 0x10000003;
    FakeConnection &c = *connections[n - 1];
    if (c.life != Life::Open) return 0;
    c.handles.close();
    c.life = Life::Dying, changed.notify_all(), work.notify_all();
    while (Object *o = c.handles.any()) l.unlock(), free_object(c, *o), l.lock();
    l.unlock(), free_handles(os, c.handles);
    return 0;
}
kern_return_t IOConnectCallMethod(mach_port_t n, uint32_t call, const uint64_t *in, uint32_t ins, const void *data, size_t size, uint64_t *out, uint32_t *outs, void *to, size_t *to_size) {
    struct Shape { uint8_t in, out; size_t bytes_in, bytes_out; };
    static constexpr Shape kShape[] = {{0, 0, 0, sizeof(g57_info)}, {0, 0, sizeof(g57_memory), sizeof(g57_memory_made)}, {0, 0, sizeof(g57_surface_memory), sizeof(g57_memory_made)}, {2, 1, 0, 0},
        {0, 1, sizeof(g57_heap), 0}, {1, 2, 0, 0}, {0, 2, 0, 0}, {2, 0, 0, 0}, {1, 0, 0, 0}, {0, 1, ~0ull, 0}, {0, 0, sizeof(g57_wait), 0}, {0, 0, 0, sizeof(g57_counters)}};
    FakeConnection *c;
    {
        std::unique_lock l(big);
        if (!n || n > connections.size()) return 0x10000003;
        c = connections[n - 1];
    }
    const Error may = allowed(c->rights, call);
    if (may != Error::Ok) return answer(may);
    const Shape &s = kShape[call];
    if (ins != s.in || (outs ? *outs : 0) != s.out || (to_size ? *to_size : 0) != s.bytes_out || (s.bytes_in == ~0ull ? !data : size != s.bytes_in)) return kIOReturnBadArgument;
    if (call == G57_COUNTERS) {
        std::unique_lock l(big);
        return memcpy(to, &count, sizeof count), 0;
    }
    if (c->life != Life::Open) return answer(Error::Closed);
    Error e = Error::Ok;
    uint32_t handle = 0;
    g57_memory_made made{};
    switch (call) {
    case G57_GET_INFO: {
        g57_info i{};
        i.version = G57_VERSION, i.gpu_id = 0x90930000, i.cores = 0x50005, i.tiler_features = 0x809, i.thread_features = 4u << 24 | 32768, i.threads = i.stacks = 1024, i.group_threads = 512;
        i.memory_limit = kAll, i.largest_memory = kLargest, memcpy(to, &i, sizeof i);
        break;
    }
    case G57_MEMORY_CREATE: e = make_memory(*c, as<g57_memory>(data), made), memcpy(to, &made, sizeof made); break;
    case G57_MEMORY_SURFACE: e = Error::NoHandle; break;
    case G57_MEMORY_PURGE: e = purge(*c, in[0], in[1], *out); break;
    case G57_HEAP_CREATE: e = make_heap(*c, as<g57_heap>(data), handle), *out = handle; break;
    case G57_QUEUE_CREATE: e = make_queue(*c, in[0], out); break;
    case G57_TIMELINE_CREATE: e = make_timeline(*c, out); break;
    case G57_SIGNAL:
        if (Object *const o = take(*c, in[0], Kind::Timeline)) {
            { std::unique_lock l(big); raise(reinterpret_cast<Timeline &>(*o), in[1]), work.notify_all(), changed.notify_all(); }
            release(os, *o);
        } else {
            e = Error::NoHandle;
        }
        break;
    case G57_FREE: {
        Object *o = nullptr;
        {
            std::unique_lock l(big);
            if (narrow(in[0], handle)) o = c->handles.remove(handle);
        }
        static uint64_t last;
        if (!o) return bug == kFreesTwice && in[0] == last ? 0 : answer(Error::NoHandle);
        last = in[0], free_object(*c, *o);
        break;
    }
    case G57_SUBMIT: e = submit(*c, data, size, *out); break;
    case G57_WAIT: e = wait(*c, as<g57_wait>(data)); break;
    }
    return answer(e);
}
}
