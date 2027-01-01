// SPDX-License-Identifier: MIT
/* IOKit with our kernel driver behind it, inside the program itself and on Linux. Checks of requests, handles, page tables and scheduler are the driver's
 * own code; here is what g57_hw.hpp and the macOS side are in the kernel: a GPU that finds memory by the driver's page tables, and threads and objects.
 * "Write value" jobs do what they say, one chain at a time and 1 us a job; of others nothing happens (but see fake_g57.h).
 *
 * NO_GPU: nothing is run. FAKE_BUG=n makes the mistake n, to see that kernel_test finds it. The others are in fake_g57.h */
#include "g57_sched.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <pthread.h>
#include <sys/mman.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#include <IOKit/IOKitLib.h>

#include "fake_g57.h"

using namespace astro::g57;
namespace {

enum Bug { kNoOrder = 1, kUnmapsAtOnce, kFaultsAreSilent, kLosesOneJob, kLeaks, kGoesBack, kNotZero, kNoLimits, kWritesAnywhere, kFreesTwice,
           kDeaf, kImportCopies, kImportWrites, kPartsGoOn, kEndsAtOnce, kAdmitsLate, kNeverCleans, kNeverForgets, kBugs };
const int bug = getenv("FAKE_BUG") ? atoi(getenv("FAKE_BUG")) : 0;
const bool dry = getenv("NO_GPU") != nullptr;

constexpr uint64_t kAll = 1ull << 30, kLargest = 512ull << 20, kObjectCost = 32u << 10;
constexpr uint32_t kSlice = 256u;

uint64_t now_us() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000000u + uint64_t(t.tv_nsec) / 1000u;
}

struct Lock { pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER; }; /* all zero is a free one only on Linux. macOS refuses to lock that */
struct Bell {
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cond;
    uint64_t count = 0;
    Bell() {
        pthread_condattr_t a;
        pthread_condattr_init(&a), pthread_condattr_setclock(&a, CLOCK_MONOTONIC), pthread_cond_init(&cond, &a), pthread_condattr_destroy(&a);
    }
    uint64_t ticket() {
        pthread_mutex_lock(&mutex);
        const uint64_t n = count;
        return pthread_mutex_unlock(&mutex), n;
    }
    void ring() { pthread_mutex_lock(&mutex), ++count, pthread_cond_broadcast(&cond), pthread_mutex_unlock(&mutex); }
    /* False: the time is over */
    bool sleep(uint64_t since, uint64_t until) {
        const timespec t{time_t(std::min<uint64_t>(until / 1000000u, 1ll << 40)), long(until % 1000000u * 1000u)};
        int over = 0;
        pthread_mutex_lock(&mutex);
        while (count == since && !over) over = pthread_cond_timedwait(&cond, &mutex, &t);
        return pthread_mutex_unlock(&mutex), !over;
    }
};

/* Everything here lives as long as the process, as its threads do */
constexpr uint32_t kBeds = 64u;
Bell *const beds = new Bell[kBeds]; /* for those that sleep on an address */
auto &gpu_bell = *new Bell, &finisher_bell = *new Bell, &grower_bell = *new Bell, &event_bell = *new Bell;
Bell &bed(const void *on) { return beds[(reinterpret_cast<uintptr_t>(on) >> 4) % kBeds]; }
auto &side = *new std::mutex;   /* ports, settings and events */
auto &caches = *new std::mutex; /* the two memories behind cached pages. Both are innermost */
uint64_t last_submit, objects, retiring, interrupts;
template <class T> T load(const T &v) { return __atomic_load_n(&v, __ATOMIC_RELAXED); }
template <class T> void add(T &v, int64_t n) { (void)__atomic_fetch_add(&v, T(n), __ATOMIC_RELAXED); }

fake_g57_settings &settings = *new fake_g57_settings([] {
    const auto number = [](const char *name) { return getenv(name) ? uint32_t(atoi(getenv(name))) : 0u; };
    const char *const order = getenv("FAKE_ORDER");
    return fake_g57_settings{order && !strcmp(order, "newest"), number("FAKE_QUIET"), number("FAKE_LATE"), getenv("FAKE_VOLATILE") != nullptr, false};
}());
fake_g57_settings setting() {
    std::lock_guard l(side);
    return settings;
}

/* ---- Memory. What the driver takes for a physical address is the address in this process ---- */

uint8_t *pages(uint64_t bytes) { /* zero, at a multiple of G57_PAGE */
    auto *const all = static_cast<uint8_t *>(mmap(nullptr, bytes + G57_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
    if (all == MAP_FAILED) return nullptr;
    uint8_t *const at = all + (-reinterpret_cast<uintptr_t>(all) & (G57_PAGE - 1u)), *const end = all + bytes + G57_PAGE;
    if (at != all) munmap(all, size_t(at - all));
    if (at + bytes != end) munmap(at + bytes, size_t(end - at - bytes));
    return at;
}
struct Shown { void *kernel, *program; }; /* a page that the program can only read */
Shown show() {
    const int fd = memfd_create("page", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, G57_PAGE)) abort();
    const Shown s{mmap(nullptr, G57_PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0), mmap(nullptr, G57_PAGE, PROT_READ, MAP_SHARED, fd, 0)};
    return close(fd), s;
}
void hide(const Shown &s) {
    if (s.kernel) munmap(s.kernel, G57_PAGE), munmap(s.program, G57_PAGE);
}
/* Whether the program itself may read, or read and write, all of it */
bool mapped(uint64_t at, uint64_t bytes, bool writes) {
    FILE *const f = fopen("/proc/self/maps", "r");
    char line[512];
    const uint64_t end = at + bytes;
    while (f && at < end && fgets(line, sizeof line, f)) {
        unsigned long long a, b;
        char r, w;
        if (sscanf(line, "%llx-%llx %c%c", &a, &b, &r, &w) == 4 && a <= at && b > at && r == 'r' && (!writes || w == 'w' || bug == kImportWrites)) at = b;
    }
    if (f) fclose(f);
    return at >= end;
}


/* What is behind a page of the GPU's. If it is cached, `cpu` is what the program sees, and `same` is how both were when they last were the same */
struct Frame {
    uint8_t *cpu, *ram, *same;
    uint32_t users;
};
auto &frames = *new std::unordered_map<uintptr_t, Frame *>; /* of pages that are the program's own or a surface's, by `cpu`. Under `caches` */

/* The program may use the lines beside it at the same time, and sees the end in a page that ThreadSanitizer knows by another address */
__attribute__((no_sanitize("thread"))) void line(const Frame &f, uint64_t at, bool forget) {
    constexpr uint32_t kWords = 8u;
    auto *const cpu = reinterpret_cast<volatile uint64_t *>(f.cpu + at), *const ram = reinterpret_cast<volatile uint64_t *>(f.ram + at);
    auto *const same = reinterpret_cast<volatile uint64_t *>(f.same + at);
    bool dirty = false; /* then it is written back as a whole, also over what the GPU wrote */
    for (uint32_t i = 0u; i < kWords; ++i) dirty |= cpu[i] != same[i];
    for (uint32_t i = 0u; dirty && i < kWords; ++i) {
        const uint64_t v = cpu[i];
        ram[i] = v;
        same[i] = v;
    }
    for (uint32_t i = 0u; forget && i < kWords; ++i) {
        const uint64_t v = ram[i];
        if (cpu[i] != v) cpu[i] = v; /* lines that stay as they are aren't touched */
        same[i] = v;
    }
}

struct FakeConnection;
enum class Stage : uint8_t { Here, Leaving, Away, Gone };
struct FakeMemory {
    Memory m; /* first, here and below */
    FakeConnection *c;
    std::vector<Frame *> page;
    std::vector<Frame> own;
    uint8_t *cpu, *ram, *same; /* each in one piece, if it is not somebody else's */
    Stage stage;               /* this and the rest: under the connection's lock */
    bool freed, purging;
    uint32_t wanted; /* g57_purge, while it is not Here */
    uint64_t charged;
};
struct FakeHeap {
    Heap h;
    FakeConnection *c;
    std::vector<uint8_t *> piece;
    uint64_t charged;
};
struct FakeQueue {
    Queue q;
    FakeConnection *c;
    Shown page;
    bool charged;
};
struct FakeTimeline {
    Timeline t;
    FakeConnection *c;
    uint32_t place;
};
struct FakeSurface {
    Surface s;
    FakeSurface *next; /* under Scheduler::work */
};
FakeSurface *surfaces;
struct FakeEvent {
    struct Listener {
        uint64_t value;
        void (*call)(void *, uint64_t); /* null: the driver */
        void *context;
    };
    uint64_t value = 0;
    std::vector<Listener> listeners;
};
auto &events = *new std::deque<FakeEvent>; /* number - 1 */
struct Due { FakeEvent *event; FakeEvent::Listener who; uint64_t value; };
auto &due = *new std::deque<Due>;

/* ---- The rest of the kernel, as the parts of the driver want it ---- */

struct Os {
    using Lock = ::Lock;
    void lock(Lock &l) { if (pthread_mutex_lock(&l.mutex)) abort(); }
    void unlock(Lock &l) { if (pthread_mutex_unlock(&l.mutex)) abort(); }
    uint64_t now() { return now_us(); }
    void delay(uint32_t us) { usleep(us); }
    bool power(bool) { return true; }
    void busy(bool) {}
    Woken sleep(const void *on, Lock &l, uint64_t until) {
        Bell &b = bed(on);
        const uint64_t since = b.ticket();
        unlock(l);
        const bool woken = b.sleep(since, until);
        return lock(l), woken ? Woken::Yes : Woken::TimedOut;
    }
    void wake(const void *on) { bed(on).ring(); }
    void wake_gpu() { gpu_bell.ring(); }
    void wake_finisher() { finisher_bell.ring(); }
    void wake_grower() { grower_bell.ring(); }
    void *allocate(uint64_t n) { return calloc(1, n); }
    void release(void *p, uint64_t) { free(p); }
    bool table_page(TablePage &p) {
        uint8_t *const at = pages(G57_PAGE);
        return at && (p = {reinterpret_cast<volatile uint64_t *>(at), uint64_t(at), nullptr}, true);
    }
    void release_table_page(const TablePage &p) { munmap(const_cast<uint64_t *>(p.cpu), G57_PAGE); }
    bool heap_piece(Heap &h, uint32_t n, uint64_t (&page)[128]);
    void clean(Memory &m, uint64_t offset, uint64_t bytes) {
        if (bug != kNeverCleans) lines(m, offset, bytes, false);
    }
    void forget(Memory &m, uint64_t offset, uint64_t bytes) {
        if (bug != kNeverForgets) lines(m, offset, bytes, true);
    }
    void lines(Memory &memory, uint64_t offset, uint64_t bytes, bool forget) {
        auto &m = reinterpret_cast<FakeMemory &>(memory);
        std::lock_guard l(caches);
        for (uint64_t at = offset & ~63ull; memory.cpu == G57_CACHED && at < offset + bytes; at += 64u)
            if (const Frame &f = *m.page[at / G57_PAGE]; f.cpu) line(f, at % G57_PAGE, forget);
    }
    void surface_begins(SurfaceUse &u) {
        if (fake_surface_used) fake_surface_used(u.surface->id, u.access & G57_WRITES, true);
    }
    void surface_ends(SurfaceUse &u, bool) {
        if (fake_surface_used) fake_surface_used(u.surface->id, u.access & G57_WRITES, false);
    }
    uint64_t event_value(void *e) { return __atomic_load_n(&static_cast<FakeEvent *>(e)->value, __ATOMIC_ACQUIRE); }
    void event_signal(void *e, uint64_t value);
    bool event_listen(void *e, uint64_t value);
    void event_release(void *) {} /* events stay for good */
    void destroy(Object &o);
    void retired(Range &r);
    void connection_gone(Connection &c);
    template <class... A> void log(const char *, A...) {}
} os;

struct Order {
    static inline bool kNewest = false; /* the GPU thread's */
};

/* ---- The GPU: what g57_hw.hpp says of it. Only its thread comes here ---- */

struct Gpu {
    struct Running {
        bool there, ended, stalled, hard, soft;
        uint32_t space, status;
        uint64_t head, tail, ready, jobs;
    };
    uint64_t root[kSpaces]{}, fault_at[kSpaces]{};
    uint32_t fault_bits = 0u, fault_status[kSpaces]{};
    Running r{};
    uint64_t late = 0u;

    Start start(uint64_t own, uint64_t) {
        r = {}, fault_bits = 0u, memset(root, 0, sizeof root), root[kKernelSpace] = own;
        return Start::Ok;
    }
    bool stop() { return true; }
    void mask_all() {}
    void listen(uint32_t, uint32_t, uint32_t) {}
    uint32_t gpu_faults(uint32_t &) { return 0u; }
    bool open(uint32_t n, uint64_t to) { return root[n] = to, clear_fault(n), true; }
    bool close(uint32_t n) {
        root[n] = 0u;
        if (r.there && !r.ended && r.space == n && r.stalled) end(status::kTerminated);
        return true;
    }
    bool added(uint32_t, uint64_t, uint64_t) { return true; }
    bool removed(uint32_t, uint64_t, uint64_t) { return true; }
    bool flush(uint32_t) { return true; }
    uint32_t faults() { return fault_bits; }
    Fault fault(uint32_t n) { return {fault_status[n], fault_at[n], false}; }
    void clear_fault(uint32_t n) { fault_bits &= ~(1u << n); }
    bool repaired(uint32_t n, uint64_t, uint64_t) { return clear_fault(n), r.stalled = false, true; }
    bool begin(uint32_t, uint32_t space, uint64_t head) {
        if (r.there) abort();
        r = {}, r.there = true, r.space = space, r.head = head, r.ready = now_us() + late;
        return true;
    }
    Stop stop(uint32_t, bool hard) { return (hard ? r.hard : r.soft) = true, Stop::Asked; }
    Ended collect(uint32_t) {
        if (!r.there || !r.ended) return {};
        return r.there = false, add(interrupts, 1), Ended{true, r.status, r.tail};
    }

    void end(uint32_t how, uint64_t tail = 0u) { r.ended = true, r.status = how, r.tail = tail; }
    void fail(uint32_t status, uint64_t address) {
        if (bug == kFaultsAreSilent) return end(status::kDone);
        fault_status[r.space] = status, fault_at[r.space] = address, fault_bits |= 1u << r.space, r.stalled = true;
    }
    /* By the tables that the driver has written, as the hardware does it. Null: a fault */
    uint8_t *reach(uint64_t at, uint64_t bytes, bool writes) {
        uint8_t *first = nullptr;
        for (uint64_t va = at; va < at + bytes; va = (va | 4095u) + 1u) {
            uint64_t entry = root[r.space] | 1u;
            for (uint32_t shift = 39u; (entry & 1u) && shift >= 12u; shift -= 9u)
                entry = __atomic_load_n(reinterpret_cast<const uint64_t *>(entry & 0xfffffffff000u) + (va >> shift & 511u), __ATOMIC_ACQUIRE);
            if (!(entry & 1u) || va >> 48) return fail(0xc3u, va), nullptr;
            if (writes && (entry & 1u << 7) && bug != kWritesAnywhere) return fail(0xcbu, va), nullptr;
            auto *const here = reinterpret_cast<uint8_t *>((entry & 0xfffffffff000u) | (va & 4095u));
            if (!first) first = here;
            else if (here != first + (va - at)) fprintf(stderr, "fake_g57: a job wants %llu bytes at %#llx, which lie in several pieces\n", (unsigned long long)bytes, (unsigned long long)at), abort();
        }
        return first;
    }
    /* One job. False: the chain is over, or waits */
    bool job();
    /* What it does now. Says when it goes on */
    uint64_t play() {
        if (!r.there) return ~0ull;
        if (r.ended) return 0u; /* an interrupt that nobody has looked at yet */
        if (r.stalled) return ~0ull; /* only a page, or the end of its space, helps */
        if (r.hard) return end(status::kTerminated), 0u;
        if (dry) return end(status::kDone), 0u;
        if (r.soft) {
            const uint8_t *const p = bug == kLosesOneJob && r.jobs ? reach(r.head, 128u, false) : nullptr;
            uint64_t next = r.head;
            if (p) memcpy(&next, p + 24, sizeof next);
            return next ? end(status::kStopped, next) : end(status::kDone), 0u;
        }
        for (uint32_t n = 0u; n < kSlice; ++n) {
            if (const uint64_t now = now_us(), until = r.ready + r.jobs; now < until) return until + 30u;
            if (!job()) break;
        }
        return 0u;
    }
} gpu;

bool Gpu::job() {
    uint8_t *const header = reach(r.head, 128u, true);
    if (!header) return false;
    uint32_t w[16];
    memcpy(w, header, sizeof w);
    const uint32_t type = w[4] >> 1 & 127u;
    const auto wide = [&](uint32_t n) { return w[n] | uint64_t{w[n + 1u]} << 32; };
    if (!type) return end(0x58u), false;
    if (type == 2u) {
        const uint64_t bytes = w[10] >= 4u && w[10] <= 7u ? 1u << (w[10] - 4u) : 8u, value = w[10] >= 4u ? wide(12) : w[10] == 3u ? 0u : now_us();
        uint8_t *const p = reach(wide(8), bytes, true);
        if (!p) return false;
        memcpy(p, &value, bytes);
    } else if (type == 127u) {
        reinterpret_cast<fake_g57_job>(wide(8))(wide(10), [](uint64_t at, uint64_t n, bool writes) -> void * { return gpu.r.stalled ? nullptr : gpu.reach(at, n, writes); });
        if (r.stalled || r.ended) return false;
    }
    const uint32_t done = 1u;
    memcpy(header, &done, sizeof done);
    r.head = wide(6), ++r.jobs;
    if (!r.head) end(status::kDone);
    return r.head != 0u;
}

using FakeSpace = Space<Os>;
using Sched = Scheduler<Gpu, FakeSpace, Os, Order>;
auto &sched = *new Sched(gpu, os);

struct FakeConnection {
    Connection c{};
    uint32_t references = 2u, inside = 1u, left = 0u;
    uint64_t leaving = 0u; /* atomic */
    bool closing = false;
    FakeSpace space{};
    Handles handles{};
    Lock lock{};
    Shown values{};
    std::vector<bool> places = std::vector<bool>(G57_PAGE / sizeof(uint64_t));
};
FakeConnection &of(Connection &c) { return reinterpret_cast<FakeConnection &>(c); }
void keep(FakeConnection &c) { add(c.references, 1); }
void drop(FakeConnection &c) {
    if (__atomic_sub_fetch(&c.references, 1u, __ATOMIC_ACQ_REL)) return;
    hide(c.values), free_handles(os, c.handles);
    delete &c;
}
uint64_t accepted(FakeConnection &c) {
    if (bug == kUnmapsAtOnce) return 0u;
    os.lock(sched.work);
    const uint64_t n = c.c.accepted;
    return os.unlock(sched.work), n;
}

/* ---- Threads ---- */

void run_gpu() {
    uint64_t held = 0u;
    for (;;) {
        const uint64_t ticket = gpu_bell.ticket(), now = now_us();
        const fake_g57_settings s = setting();
        Order::kNewest = s.newest_first;
        gpu.late = std::min(s.late_us, 50'000u);
        const uint64_t quiet = s.quiet_us ? s.quiet_us : 500u, until = load(last_submit) + quiet;
        if (s.newest_first && !gpu.r.there && now < until && (!held || now < held + 20u * quiet)) {
            if (!held) held = now;
            usleep(useconds_t(until - now)); /* not by the bell, which rings with each submission */
            continue;
        }
        held = 0u;
        const uint64_t next = std::min(sched.gpu_step(), gpu.play());
        if (next > now_us()) gpu_bell.sleep(ticket, next);
    }
}
void run_finisher() {
    for (;;) {
        const uint64_t ticket = finisher_bell.ticket(), next = sched.finisher_step();
        if (next > now_us()) finisher_bell.sleep(ticket, next);
    }
}
void run_grower() {
    for (;;) {
        const uint64_t ticket = grower_bell.ticket();
        if (!sched.grower_step()) grower_bell.sleep(ticket, ~0ull);
    }
}
void run_events() {
    for (;;) {
        const uint64_t ticket = event_bell.ticket();
        std::unique_lock l(side);
        if (due.empty()) {
            l.unlock(), event_bell.sleep(ticket, ~0ull);
            continue;
        }
        const Due d = due.front();
        due.pop_front(), l.unlock();
        if (d.who.call) d.who.call(d.who.context, d.value);
        else if (bug != kDeaf) sched.event_moved(d.event, d.who.value);
    }
}
void start_events() {
    static const bool started = (std::thread(run_events).detach(), true);
    (void)started;
}
void start() {
    static auto &space = *new FakeSpace{};
    static const bool started = [] {
        if (!space.init(os, 48u) || !sched.init(2u * kAll, kAll, space.root(), G57_LOWEST, ~0ull)) abort();
        std::thread(run_gpu).detach(), std::thread(run_finisher).detach(), std::thread(run_grower).detach();
        return true;
    }();
    (void)started;
    start_events();
}

/* ---- Events ---- */

void raise(FakeEvent &e, uint64_t value) {
    {
        std::lock_guard l(side);
        if (value <= e.value) return;
        __atomic_store_n(&e.value, value, __ATOMIC_RELEASE);
        for (const auto &w : e.listeners)
            if (w.value <= value) due.push_back({&e, w, value});
        std::erase_if(e.listeners, [&](const auto &w) { return w.value <= value; });
    }
    event_bell.ring(), bed(&e).ring();
}
void listen(FakeEvent &e, const FakeEvent::Listener &who) {
    start_events();
    {
        std::lock_guard l(side);
        if (e.value < who.value) return e.listeners.push_back(who);
        due.push_back({&e, who, e.value});
    }
    event_bell.ring();
}
FakeEvent *event_at(uint32_t port) {
    std::lock_guard l(side);
    return port && port <= events.size() ? &events[port - 1u] : nullptr;
}
void Os::event_signal(void *e, uint64_t value) { raise(*static_cast<FakeEvent *>(e), value); }
bool Os::event_listen(void *e, uint64_t value) { return ::listen(*static_cast<FakeEvent *>(e), {value, nullptr, nullptr}), true; }

/* ---- Memory objects. Their stages are those of kext/g57/g57_memory.cpp ---- */

Error charge(FakeConnection &c, uint64_t &charged, uint64_t bytes) {
    if (bug == kNoLimits) return Error::Ok;
    const Error e = sched.charge(*c.c.account, bytes);
    return charged += e == Error::Ok ? bytes : 0u, e;
}
Error wait_for_leaving(FakeConnection &c, uint64_t end) { /* with its lock */
    if (c.closing) return Error::Closed;
    return os.sleep(&c.left, c.lock, end) == Woken::Yes ? Error::Ok : Error::Busy;
}
Error reserve(FakeConnection &c, Range &r, uint64_t first, uint64_t bytes, bool heap, bool behind = false) {
    for (const uint64_t end = now_us() + 100'000u;;) {
        os.lock(c.lock);
        const uint32_t left = c.left;
        os.unlock(c.lock);
        Error e = c.space.reserve(r, first, bytes, heap, behind);
        if (e != Error::Busy) return e;
        os.lock(c.lock);
        e = c.left != left ? Error::Ok : wait_for_leaving(c, end);
        os.unlock(c.lock);
        if (e != Error::Ok) return e;
    }
}
Error charge_or_wait(FakeConnection &c, uint64_t &charged, uint64_t bytes) {
    for (const uint64_t end = now_us() + 100'000u;;) {
        os.lock(c.lock);
        const uint32_t left = c.left;
        const bool more = __atomic_load_n(&c.leaving, __ATOMIC_RELAXED) != 0u;
        os.unlock(c.lock);
        const Error e = charge(c, charged, bytes);
        if (e != Error::NoResources || !more) return e;
        os.lock(c.lock);
        const Error w = c.left != left ? Error::Ok : wait_for_leaving(c, end);
        os.unlock(c.lock);
        if (w != Error::Ok) return w == Error::Busy ? e : w;
    }
}
void retire(FakeConnection &c, Range &r) { add(retiring, 1), add(c.leaving, 1), c.space.retire(r, accepted(c)), os.wake_finisher(); }
bool cancel(FakeConnection &c, Range &r) {
    add(c.leaving, 1);
    if (c.space.cancel(r)) return add(c.leaving, -1), true;
    return add(retiring, 1), os.wake_finisher(), false;
}

/* The program's side of it goes at once */
void unmap(FakeMemory &m) {
    std::lock_guard l(caches);
    if (!m.cpu) return;
    for (Frame &f : m.own) f.cpu = nullptr;
    munmap(m.cpu, m.m.range.size()), m.cpu = nullptr;
}
void destroy_memory(FakeMemory &m, uint64_t bytes) {
    FakeConnection &c = *m.c;
    if (!m.m.range.bytes) m.m.range.bytes = bytes; /* it never had its place */
    unmap(m);
    if (m.ram) munmap(m.ram, bytes);
    if (m.same) munmap(m.same, bytes);
    {
        std::lock_guard l(caches);
        for (Frame *f : m.page)
            if (m.own.empty() && !--f->users) frames.erase(uintptr_t(f->cpu)), munmap(f->ram, G57_PAGE), munmap(f->same, G57_PAGE), delete f;
    }
    if (m.m.surface) {
        auto *const s = reinterpret_cast<FakeSurface *>(m.m.surface);
        os.lock(sched.work);
        const bool last = !--s->s.references;
        FakeSurface **at = &surfaces;
        while (last && *at != s) at = &(*at)->next;
        if (last) *at = s->next;
        os.unlock(sched.work);
        if (last) delete s;
    }
    if (m.charged) sched.discharge(*c.c.account, m.charged);
    delete &m;
    add(objects, -1), drop(c);
}
void destroy_heap(FakeHeap &h) {
    FakeConnection &c = *h.c;
    for (uint8_t *p : h.piece)
        if (p) munmap(p, kHeapPiece);
    if (h.charged) sched.discharge(*c.c.account, h.charged);
    delete &h;
    add(objects, -1), drop(c);
}
/* For one that gets no handle */
void give_up(FakeMemory &m) {
    FakeConnection &c = *m.c;
    const uint64_t bytes = m.page.size() * G57_PAGE;
    m.freed = true, m.stage = Stage::Leaving;
    if (cancel(c, m.m.range)) destroy_memory(m, bytes);
}

FakeMemory *new_memory(FakeConnection &c, uint64_t bytes, uint32_t type, uint32_t cpu, bool writes) {
    auto *const m = new FakeMemory{};
    m->c = &c, m->m.object = {1u, Kind::Memory}, m->m.type = uint8_t(type), m->m.cpu = uint8_t(cpu), m->m.gpu_writes = writes;
    m->page.resize(bytes / G57_PAGE);
    return keep(c), add(objects, 1), m;
}
/* Of its own. What the CPU doesn't cache is one memory at two addresses */
void new_pages(FakeMemory &m) {
    const uint64_t bytes = m.page.size() * G57_PAGE;
    if (m.m.cpu == G57_WRITE_COMBINED) {
        const int fd = memfd_create("memory", MFD_CLOEXEC);
        if (fd < 0 || ftruncate(fd, off_t(bytes))) abort();
        for (uint8_t **to : {&m.cpu, &m.ram}) { /* in the place of other pages, as that is aligned */
            *to = pages(bytes);
            if (!*to || mmap(*to, bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0) == MAP_FAILED) abort();
        }
        close(fd);
    } else {
        m.ram = pages(bytes);
        if (m.m.cpu == G57_CACHED) m.cpu = pages(bytes), m.same = pages(bytes);
        if (!m.ram || (m.m.cpu && (!m.cpu || !m.same))) abort();
    }
    if (bug == kNotZero && m.cpu) m.cpu[8] = 1u;
    m.own.resize(m.page.size());
    for (size_t i = 0u; i < m.own.size(); ++i) {
        const auto at = [&](uint8_t *p) { return m.m.cpu == G57_CACHED ? p + i * G57_PAGE : nullptr; };
        m.own[i] = {at(m.cpu), m.ram + i * G57_PAGE, at(m.same), 1u}, m.page[i] = &m.own[i];
    }
}
/* Of somebody else, who may have given them more than once */
void take_pages(FakeMemory &m, uint8_t *cpu) {
    std::lock_guard l(caches);
    for (size_t i = 0u; i < m.page.size(); ++i) {
        Frame *&f = frames[uintptr_t(cpu + i * G57_PAGE)];
        if (!f) f = new Frame{cpu + i * G57_PAGE, pages(G57_PAGE), pages(G57_PAGE), 0u};
        ++f->users, m.page[i] = f;
        for (uint64_t at = 0u; at < G57_PAGE; at += 64u) line(*f, at, true);
    }
}
Error enter(FakeMemory &m) {
    std::vector<uint64_t> list;
    for (const Frame *f : m.page) list.push_back(uint64_t(f->ram));
    static const uint64_t zeros = uint64_t(pages(G57_PAGE));
    return m.c->space.enter(m.m.range, 0u, list.data(), uint32_t(list.size()), m.m.type == G57_CODE ? Access::Execute : m.m.gpu_writes ? Access::Write : Access::Read,
                            m.m.range.behind ? &zeros : nullptr);
}
/* The steps that all kinds have. `cpu`: pages that are there */
Error finish(FakeMemory &m, uint64_t address, uint8_t *cpu, g57_memory_made &out) {
    FakeConnection &c = *m.c;
    const uint64_t bytes = m.page.size() * G57_PAGE;
    Error e = charge_or_wait(c, m.charged, bytes + kObjectCost);
    if (e == Error::Ok) e = reserve(c, m.m.range, address, bytes, false, m.m.type == G57_DATA);
    if (e != Error::Ok) return m.page.clear(), destroy_memory(m, bytes), e;
    cpu ? take_pages(m, cpu) : new_pages(m);
    g57_memory_made made{m.m.imported ? uint64_t(cpu) : uint64_t(m.cpu), bytes, 0u, 0u};
    e = enter(m);
    if (e == Error::Ok) e = add_handle(os, c.space.lock, c.handles, m.m.object, made.handle);
    if (e != Error::Ok) return give_up(m), e;
    return out = made, e;
}
Error make_memory(FakeConnection &c, const g57_memory &in, g57_memory_made &out) {
    if (const Error e = check_memory(in, kLargest); e != Error::Ok) return e;
    return finish(*new_memory(c, in.bytes, in.kind, in.cpu, in.kind == G57_DATA), in.address, nullptr, out);
}
Error make_import(FakeConnection &c, const g57_import &in, g57_memory_made &out) {
    if (const Error e = check_import(in, kLargest); e != Error::Ok) return e;
    if (!mapped(in.cpu, in.bytes, in.writes)) return Error::NotAllowed;
    FakeMemory &m = *new_memory(c, in.bytes, G57_DATA, G57_CACHED, in.writes);
    m.m.imported = true;
    auto *cpu = reinterpret_cast<uint8_t *>(in.cpu);
    if (bug == kImportCopies) cpu = static_cast<uint8_t *>(memcpy(pages(in.bytes), cpu, in.bytes));
    const Error e = finish(m, in.address, cpu, out);
    if (e == Error::Ok) out.cpu = in.cpu;
    return e;
}
Error make_surface_memory(FakeConnection &c, const g57_surface_memory &in, g57_memory_made &out) {
    if (const Error e = check_surface_memory(in); e != Error::Ok) return e;
    void *at;
    uint64_t bytes;
    if (!fake_surface_memory || !fake_surface_memory(in.surface, &at, &bytes)) return Error::NoHandle;
    if (bytes % G57_PAGE || uintptr_t(at) % G57_PAGE) return Error::NotAllowed;
    if (const Error e = check_place(in.address, bytes); e != Error::Ok) return e;
    if (bytes > kLargest) return Error::NoResources;
    FakeMemory &m = *new_memory(c, bytes, G57_DATA, G57_CACHED, in.writes);
    auto *fresh = new FakeSurface{};
    os.lock(sched.work);
    FakeSurface *s = surfaces;
    while (s && s->s.id != in.surface) s = s->next;
    if (!s) s = fresh, fresh = nullptr, s->s.id = in.surface, s->next = surfaces, surfaces = s;
    ++s->s.references;
    os.unlock(sched.work);
    delete fresh;
    m.m.surface = &s->s;
    return finish(m, in.address, static_cast<uint8_t *>(at), out);
}
Error make_heap(FakeConnection &c, const g57_heap &in, uint32_t &handle) {
    if (const Error e = check_heap(in); e != Error::Ok) return e;
    auto *const h = new FakeHeap{};
    h->h.object = {1u, Kind::Heap}, h->c = &c, h->piece.resize(in.bytes / kHeapPiece), keep(c), add(objects, 1);
    Error e = charge_or_wait(c, h->charged, kObjectCost);
    if (e == Error::Ok) e = reserve(c, h->h.range, in.address, in.bytes, true);
    if (e != Error::Ok) return destroy_heap(*h), e;
    e = add_handle(os, c.space.lock, c.handles, h->h.object, handle);
    if (e != Error::Ok && cancel(c, h->h.range)) destroy_heap(*h);
    return e;
}
bool Os::heap_piece(Heap &heap, uint32_t n, uint64_t (&page)[128]) {
    auto &h = reinterpret_cast<FakeHeap &>(heap);
    if (n >= h.piece.size()) return false;
    if (!h.piece[n]) {
        if (charge(*h.c, h.charged, kHeapPiece) != Error::Ok) return false;
        h.piece[n] = pages(kHeapPiece);
    }
    for (uint32_t i = 0u; i < 128u; ++i) page[i] = uint64_t(h.piece[n] + i * G57_PAGE);
    return true;
}

template <class Change> void settle(FakeMemory &m, Change change) {
    FakeConnection &c = *m.c;
    os.lock(c.lock);
    change();
    const Stage was = m.freed && !m.purging ? m.stage : Stage::Gone;
    if (was == Stage::Here) m.stage = Stage::Leaving;
    if (was == Stage::Away) m.stage = Stage::Gone;
    os.unlock(c.lock);
    if (was == Stage::Here) retire(c, m.m.range);
    if (was == Stage::Away) release(os, m.m.object);
}
void empty(FakeMemory &m) {
    std::lock_guard l(caches);
    for (Frame *f : m.page)
        for (uint8_t *p : {f->cpu, f->ram, f->same})
            if (p) memset(p, 0, G57_PAGE);
}
void Os::retired(Range &r) {
    add(retiring, -1);
    uint8_t *const object = reinterpret_cast<uint8_t *>(&r) - offsetof(Memory, range);
    FakeConnection &c = r.heap ? *reinterpret_cast<FakeHeap *>(object)->c : *reinterpret_cast<FakeMemory *>(object)->c;
    keep(c);
    if (r.heap) {
        astro::g57::release(*this, *reinterpret_cast<Object *>(object));
    } else {
        auto &m = *reinterpret_cast<FakeMemory *>(object);
        lock(c.lock);
        const bool freed = m.freed && !m.purging;
        if (freed) m.stage = Stage::Gone;
        unlock(c.lock);
        if (freed && bug != kLeaks) astro::g57::release(*this, m.m.object);
        else if (!freed) settle(m, [&] { m.stage = Stage::Away; });
    }
    lock(c.lock), ++c.left, add(c.leaving, -1), unlock(c.lock), wake(&c.left);
    drop(c);
}
/* As change() in the kernel, and macOS's part of it: what it has emptied */
Error change(FakeMemory &m, uint32_t wanted, uint32_t &before) {
    FakeConnection &c = *m.c;
    const uint64_t end = now_us() + 2'000'000u;
    before = G57_PURGE_KEEP;
    os.lock(c.lock);
    if (m.stage == Stage::Here) {
        const bool leave = wanted >= G57_PURGE_VOLATILE;
        if (leave) m.stage = Stage::Leaving, m.wanted = wanted;
        os.unlock(c.lock);
        if (leave) retire(c, m.m.range);
        return Error::Ok;
    }
    if (m.stage == Stage::Leaving && wanted != G57_PURGE_ASK && wanted != m.wanted) {
        before = m.wanted;
        os.unlock(c.lock);
        const bool kept = wanted == G57_PURGE_KEEP && !setting().takes_volatile && m.wanted == G57_PURGE_VOLATILE && c.space.keep(m.m.range);
        os.lock(c.lock);
        if (kept) return m.stage = Stage::Here, add(c.leaving, -1), os.unlock(c.lock), add(retiring, -1), Error::Ok;
        while (m.stage == Stage::Leaving)
            if (const Error e = wait_for_leaving(c, end); e != Error::Ok) return os.unlock(c.lock), e;
    }
    before = m.wanted == G57_PURGE_VOLATILE && m.stage == Stage::Away && setting().takes_volatile ? uint32_t{G57_PURGE_EMPTY} : m.wanted;
    os.unlock(c.lock);
    if (wanted == G57_PURGE_ASK || wanted == before) return Error::Ok;
    if (wanted != G57_PURGE_KEEP) return m.wanted = wanted, Error::Ok;
    if (const Error e = reserve(c, m.m.range, m.m.range.first, m.m.range.size(), false, m.m.range.behind != 0u); e != Error::Ok) return e;
    if (before == G57_PURGE_EMPTY) empty(m);
    if (const Error e = enter(m); e != Error::Ok) return (void)c.space.cancel(m.m.range), e;
    os.lock(c.lock), m.stage = Stage::Here, os.unlock(c.lock);
    return Error::Ok;
}
Error purge(FakeMemory &m, uint32_t wanted, uint32_t &before) {
    if (const Error e = check_purge(m.m, wanted); e != Error::Ok) return e;
    if (m.m.surface || m.m.imported) return before = G57_PURGE_KEEP, Error::Ok;
    os.lock(m.c->lock);
    const Error may = m.freed ? Error::NoHandle : m.purging ? Error::Busy : Error::Ok;
    if (may == Error::Ok) m.purging = true;
    os.unlock(m.c->lock);
    if (may != Error::Ok) return may;
    const Error e = change(m, wanted, before);
    return settle(m, [&] { m.purging = false; }), e;
}

/* ---- Queues, timelines, and the end of things: as in kext/g57/g57_service.cpp ---- */

void free_object(Object &o) {
    switch (o.kind) {
    case Kind::Memory: {
        auto &m = reinterpret_cast<FakeMemory &>(o);
        return unmap(m), settle(m, [&] { m.freed = true; });
    }
    case Kind::Heap: return retire(*reinterpret_cast<FakeHeap &>(o).c, reinterpret_cast<FakeHeap &>(o).h.range);
    case Kind::Queue: sched.queue_close(reinterpret_cast<Queue &>(o)); break;
    case Kind::Timeline: sched.timeline_close(reinterpret_cast<Timeline &>(o)); break;
    case Kind::None: abort();
    }
    release(os, o);
}
void Os::destroy(Object &o) {
    switch (o.kind) {
    case Kind::Memory: return destroy_memory(reinterpret_cast<FakeMemory &>(o), reinterpret_cast<FakeMemory &>(o).page.size() * G57_PAGE);
    case Kind::Heap: return destroy_heap(reinterpret_cast<FakeHeap &>(o));
    case Kind::Queue: {
        auto &q = reinterpret_cast<FakeQueue &>(o);
        FakeConnection &c = *q.c;
        hide(q.page);
        if (q.charged) sched.discharge(*c.c.account, kObjectCost);
        return delete &q, add(objects, -1), drop(c);
    }
    case Kind::Timeline: {
        auto &t = reinterpret_cast<FakeTimeline &>(o);
        FakeConnection &c = *t.c;
        sched.event_close(t.t);
        if (t.t.copy) lock(c.lock), c.places[t.place] = false, unlock(c.lock);
        return delete &t, add(objects, -1), drop(c);
    }
    case Kind::None: abort();
    }
}
void Os::connection_gone(Connection &c) { drop(of(c)); }

bool come_in(FakeConnection &c) {
    os.lock(c.lock);
    const bool open = !c.closing;
    c.inside += open;
    return os.unlock(c.lock), open;
}
void go_out(FakeConnection &c) {
    os.lock(c.lock);
    const bool last = !--c.inside;
    os.unlock(c.lock);
    while (last) {
        os.lock(c.space.lock);
        Object *const o = c.handles.any();
        os.unlock(c.space.lock);
        if (!o) return sched.left(c.c);
        free_object(*o);
    }
}
void shut(FakeConnection &c) {
    os.lock(c.lock), c.closing = true, os.wake(&c.left), os.unlock(c.lock);
    os.lock(c.space.lock), c.handles.close(), os.unlock(c.space.lock);
    sched.close(c.c), go_out(c);
}

Error make_queue(FakeConnection &c, uint64_t level, uint64_t *out) {
    Error e = check_queue(c.c.rights, level);
    if (e != Error::Ok) return e;
    auto *const q = new FakeQueue{};
    q->q.object = {1u, Kind::Queue}, q->q.level = uint32_t(level), q->c = &c, keep(c), add(objects, 1);
    e = sched.charge(*c.c.account, kObjectCost);
    if (e != Error::Ok) return release(os, q->q.object), e;
    q->charged = true, q->page = show(), q->q.page = static_cast<g57_queue_page *>(q->page.kernel);
    e = sched.queue_open(c.c, q->q);
    if (e != Error::Ok) return release(os, q->q.object), e;
    const auto address = uint64_t(q->page.program);
    uint32_t handle = 0u;
    e = add_handle(os, c.space.lock, c.handles, q->q.object, handle);
    if (e != Error::Ok) return free_object(q->q.object), e;
    return out[0] = handle, out[1] = address, e;
}
/* `event`: or null. It has no value to look at */
Error make_timeline(FakeConnection &c, FakeEvent *event, uint64_t *out) {
    auto *const t = new FakeTimeline{};
    t->t.object = {1u, Kind::Timeline}, t->c = &c, keep(c), add(objects, 1);
    if (!event) {
        os.lock(c.lock);
        if (!c.values.kernel) c.values = show();
        while (t->place < c.places.size() && c.places[t->place]) ++t->place;
        const bool good = t->place < c.places.size();
        if (good) c.places[t->place] = true, t->t.copy = static_cast<volatile uint64_t *>(c.values.kernel) + t->place, __atomic_store_n(t->t.copy, 0u, __ATOMIC_RELEASE);
        os.unlock(c.lock);
        if (!good) return release(os, t->t.object), Error::NoResources;
    }
    Error e = event ? sched.event_open(c.c, t->t, event) : sched.timeline_open(c.c, t->t);
    if (e != Error::Ok) return release(os, t->t.object), e;
    const uint64_t address = event ? 0u : uint64_t(static_cast<uint64_t *>(c.values.program) + t->place);
    uint32_t handle = 0u;
    e = add_handle(os, c.space.lock, c.handles, t->t.object, handle);
    if (e != Error::Ok) return free_object(t->t.object), e;
    out[0] = handle;
    if (!event) out[1] = address;
    return e;
}

/* ---- Calls ---- */

Object *take(FakeConnection &c, uint64_t scalar, Kind kind) {
    uint32_t handle;
    if (!narrow(scalar, handle)) return nullptr;
    os.lock(c.space.lock);
    Object *const o = c.handles.take(handle, kind);
    return os.unlock(c.space.lock), o;
}
Error free_handle(FakeConnection &c, uint64_t scalar) {
    static uint64_t last;
    uint32_t handle;
    if (!narrow(scalar, handle)) return Error::NoHandle;
    os.lock(c.space.lock);
    Object *const o = c.handles.remove(handle);
    os.unlock(c.space.lock);
    if (!o) return bug == kFreesTwice && scalar == load(last) ? Error::Ok : Error::NoHandle;
    __atomic_store_n(&last, scalar, __ATOMIC_RELAXED);
    return free_object(*o), Error::Ok;
}
Error signal(FakeConnection &c, uint64_t scalar, uint64_t value) {
    Object *const o = take(c, scalar, Kind::Timeline);
    if (!o) return Error::NoHandle;
    auto &t = reinterpret_cast<Timeline &>(*o);
    const Error e = sched.signal(t, value);
    if (bug == kGoesBack && t.copy) os.lock(sched.work), t.value = value, __atomic_store_n(t.copy, value, __ATOMIC_RELEASE), os.unlock(sched.work);
    return release(os, *o), e;
}
Error submit(FakeConnection &c, const void *in, uint64_t bytes, uint64_t &number) {
    if (bytes > kLargestRequest) return Error::BadArgument;
    std::vector<uint8_t> copy(static_cast<const uint8_t *>(in), static_cast<const uint8_t *>(in) + bytes);
    if (auto *const h = reinterpret_cast<g57_submit *>(copy.data()); bytes >= sizeof *h) {
        if (bug == kPartsGoOn && h->flags == G57_CONTINUES) h->flags = 0u;
        for (uint32_t i = 0u; bug == kNoOrder && i < h->items && sizeof *h + (i + 1u) * sizeof(g57_item) <= bytes; ++i)
            if (auto &item = reinterpret_cast<g57_item *>(h + 1)[i]; !(item.after >> i)) item.after = 0u;
    }
    Submission *s = nullptr;
    Error e = read_submission(os, c.handles, c.space.lock, c.c, copy.data(), bytes, s);
    if (e != Error::Ok) return e;
    for (uint32_t i = 0u; bug == kEndsAtOnce && !s->items && i < s->signals; ++i) (void)sched.signal(*s->signal[i].timeline, s->signal[i].value);
    __atomic_store_n(&last_submit, now_us(), __ATOMIC_RELAXED);
    e = sched.submit(s, number);
    if (e != Error::Ok) drop_submission(os, s);
    return e;
}
Error wait(FakeConnection &c, g57_wait in) {
    Point p[G57_WAIT_POINTS];
    for (uint32_t i = 0u; bug == kAdmitsLate && i < std::min<uint32_t>(in.points, G57_WAIT_POINTS); ++i)
        if (in.point[i].kind == G57_ADMITTED) in.point[i].kind = G57_REACHED;
    Error e = read_wait(os, c.handles, c.space.lock, in, p);
    if (e != Error::Ok) return e;
    e = sched.wait(c.c, p, in.points, in.all, in.timeout_us);
    return drop_points(os, p, in.points), e;
}
Error change_state(FakeConnection &c, uint64_t scalar, uint64_t state, uint64_t &out) {
    uint32_t wanted = 0u, before = 0u;
    if (!narrow(state, wanted)) return Error::BadArgument;
    Object *const o = take(c, scalar, Kind::Memory);
    if (!o) return Error::NoHandle;
    const Error e = purge(reinterpret_cast<FakeMemory &>(*o), wanted, before);
    release(os, *o);
    return out = e == Error::Ok ? before : 0u, e;
}

IOReturn answer(Error e) {
    static constexpr uint32_t kCode[] = {0, 0x2c2, 0x2f0, 0x2be, 0x2bd, 0x2c1, 0x2cd, 0x2d6, 0x2eb, 0x2ed, 0x2d5};
    return e == Error::Ok ? 0 : IOReturn(0xe0000000u | kCode[uint32_t(e)]);
}
template <class T> T as(const void *p) {
    T v;
    return memcpy(&v, p, sizeof v), v;
}
struct Port {
    uint32_t rights;
    FakeConnection *c; /* null: it may only measure */
    bool open;
};
auto &ports = *new std::vector<Port>; /* all there ever were: index + 1 is the name. Under `side` */
constexpr kern_return_t kNoPort = 0x10000003;

Error dispatch(FakeConnection &c, uint32_t call, const uint64_t *in, const void *data, size_t size, uint64_t *out, void *to) {
    Error e = Error::Ok;
    uint32_t handle = 0u;
    g57_memory_made made{};
    switch (call) {
    case G57_GET_INFO: {
        g57_info i{};
        i.version = G57_VERSION, i.gpu_id = 0x90930000u, i.cores = 0x50005u, i.tiler_features = 0x809u, i.thread_features = 4u << 24 | 32768u, i.threads = i.stacks = 1024u;
        i.group_threads = 512u, i.memory_limit = kAll, i.largest_memory = kLargest;
        return memcpy(to, &i, sizeof i), e;
    }
    case G57_MEMORY_CREATE: e = make_memory(c, as<g57_memory>(data), made); break;
    case G57_MEMORY_SURFACE: e = make_surface_memory(c, as<g57_surface_memory>(data), made); break;
    case G57_MEMORY_IMPORT: e = make_import(c, as<g57_import>(data), made); break;
    case G57_MEMORY_PURGE: return change_state(c, in[0], in[1], *out);
    case G57_HEAP_CREATE: return e = make_heap(c, as<g57_heap>(data), handle), *out = handle, e;
    case G57_QUEUE_CREATE: return make_queue(c, in[0], out);
    case G57_TIMELINE_CREATE: return make_timeline(c, nullptr, out);
    case G57_TIMELINE_EVENT: {
        uint32_t port = 0u;
        FakeEvent *const of = narrow(in[0], port) ? event_at(port) : nullptr;
        return of ? make_timeline(c, of, out) : Error::NoHandle;
    }
    case G57_SIGNAL: return signal(c, in[0], in[1]);
    case G57_FREE: return free_handle(c, in[0]);
    case G57_SUBMIT: return submit(c, data, size, *out);
    case G57_WAIT: return wait(c, as<g57_wait>(data));
    default: return Error::BadArgument;
    }
    return memcpy(to, &made, sizeof made), e;
}

} // namespace

extern "C" {
void fake_g57_set(const fake_g57_settings *to) {
    { std::lock_guard l(side); settings = *to; }
    gpu_bell.ring();
}

uint32_t fake_event_new(void) {
    std::lock_guard l(side);
    return events.emplace_back(), uint32_t(events.size());
}
void fake_event_free(uint32_t port) { fake_event_signal(port, ~0ull); }
uint64_t fake_event_value(uint32_t port) {
    FakeEvent *const e = event_at(port);
    return e ? os.event_value(e) : 0u;
}
void fake_event_signal(uint32_t port, uint64_t value) {
    if (FakeEvent *const e = event_at(port)) raise(*e, value);
}
bool fake_event_wait(uint32_t port, uint64_t value, uint64_t timeout_us) {
    FakeEvent *const e = event_at(port);
    if (!e) return false;
    const uint64_t now = now_us(), until = timeout_us > ~0ull - now ? ~0ull : now + timeout_us;
    for (;;) {
        const uint64_t ticket = bed(e).ticket();
        if (os.event_value(e) >= value) return true;
        if (!bed(e).sleep(ticket, until)) return os.event_value(e) >= value;
    }
}
void fake_event_listen(uint32_t port, uint64_t value, void (*call)(void *, uint64_t), void *context) {
    if (FakeEvent *const e = event_at(port)) ::listen(*e, {value, call, context});
}

CFMutableDictionaryRef IOServiceMatching(const char *name) { return CFMutableDictionaryRef(const_cast<char *>(name)); }
io_service_t IOServiceGetMatchingService(mach_port_t, CFDictionaryRef name) { return !strcmp(reinterpret_cast<const char *>(name), G57_SERVICE); }
kern_return_t IOObjectRetain(io_object_t) { return 0; }
kern_return_t IOObjectRelease(io_object_t) { return 0; }
kern_return_t IORegistryEntryGetRegistryEntryID(io_object_t entry, uint64_t *id) { return *id = 0x100000000ull + entry, 0; }

/* Another `task` than 1 is another program */
kern_return_t IOServiceOpen(io_service_t, task_port_t task, uint32_t type, io_connect_t *out) {
    *out = 0u;
    if (type != G57_DRAW && type != G57_DISPLAY && type != G57_MEASURE) return kIOReturnUnsupported;
    if ((type == G57_DISPLAY && !setting().may_display) || (type == G57_MEASURE && geteuid())) return kIOReturnNotPrivileged;
    FakeConnection *c = nullptr;
    if (type != G57_MEASURE) {
        start();
        c = new FakeConnection;
        c->c.task = task, c->c.rights = type, c->c.space = &c->space;
        if (!c->space.init(os, 48u)) abort();
        if (const Error e = sched.connect(c->c); e != Error::Ok) return c->space.destroy(), c->references = 1u, drop(*c), answer(e);
    }
    std::lock_guard l(side);
    ports.push_back({type, c, true}), *out = io_connect_t(ports.size());
    return 0;
}
kern_return_t IOServiceClose(io_connect_t n) {
    FakeConnection *c;
    {
        std::lock_guard l(side);
        if (!n || n > ports.size() || !ports[n - 1u].open) return kNoPort;
        ports[n - 1u].open = false, c = ports[n - 1u].c;
    }
    if (c) shut(*c), drop(*c);
    return 0;
}
kern_return_t IOConnectCallMethod(mach_port_t n, uint32_t call, const uint64_t *in, uint32_t ins, const void *data, size_t size, uint64_t *out, uint32_t *outs, void *to, size_t *to_size) {
    struct Shape { uint8_t in, out; size_t bytes_in, bytes_out; };
    static constexpr Shape kShape[] = {{0, 0, 0, sizeof(g57_info)}, {0, 0, sizeof(g57_memory), sizeof(g57_memory_made)}, {0, 0, sizeof(g57_surface_memory), sizeof(g57_memory_made)}, {2, 1, 0, 0},
        {0, 1, sizeof(g57_heap), 0}, {1, 2, 0, 0}, {0, 2, 0, 0}, {2, 0, 0, 0}, {1, 0, 0, 0}, {0, 1, ~0ull, 0}, {0, 0, sizeof(g57_wait), 0}, {0, 0, 0, sizeof(g57_counters)},
        {0, 0, sizeof(g57_import), sizeof(g57_memory_made)}, {1, 1, 0, 0}};
    static_assert(sizeof kShape == G57_CALLS * sizeof(Shape));
    Port p;
    {
        std::lock_guard l(side);
        if (!n || n > ports.size() || !ports[n - 1u].open) return kNoPort;
        p = ports[n - 1u];
        if (p.c) keep(*p.c);
    }
    Error e = allowed(p.rights, call);
    if (e == Error::Ok) {
        const Shape &s = kShape[call];
        if (ins != s.in || (outs ? *outs : 0u) != s.out || (to_size ? *to_size : 0u) != s.bytes_out || (s.bytes_in == ~0ull ? !data : size != s.bytes_in)) {
            e = Error::BadArgument;
        } else if (!p.c) {
            g57_counters now{};
            sched.counters(now);
            now.interrupts = load(interrupts), now.objects = load(objects), now.retiring = load(retiring);
            memcpy(to, &now, sizeof now);
        } else if (!come_in(*p.c)) {
            e = Error::Closed;
        } else {
            for (uint32_t i = 0u; i < s.out; ++i) out[i] = 0u;
            e = dispatch(*p.c, call, in, data, size, out, to);
            go_out(*p.c);
        }
    }
    if (p.c) drop(*p.c);
    return answer(e);
}
}
