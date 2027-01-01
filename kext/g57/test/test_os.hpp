// SPDX-License-Identifier: MIT
/* What g57_types.hpp calls Os, for the tests, around the GPU of model.hpp. Two versions with the same functions:
 *
 *   TestOs     one real thread. The driver's threads and those of programs are fibers, and a Chooser says who goes on whenever one sleeps, gives a
 *              lock away or gets memory. So each run can be repeated by its seed. Without run() everything is done on the spot, and nobody can sleep.
 *   ThreadOs   real threads, and the GPU on one of its own, for ThreadSanitizer. What the model does inside is hidden from it, also that it has a lock:
 *              that must not seem to put the driver's threads in order.
 *
 *     Chooser choose(seed); Model model(choose); TestOs os(model);
 *     Hardware<TestOs::Region, TestOs> hw(os.region, os);
 *     os.run([&] {
 *         os.threads(scheduler);                       the GPU thread, the finisher and the grower
 *         auto a = os.spawn("a", [&] { ... });         a program
 *         os.join(a), os.wait_for([&] { return ...; }, 1'000'000);
 *     });
 *     os.nothing_left();
 *
 * It ends the test for: a lock in the wrong order or twice; anything that must not be done with a lock held; memory that comes back with another size;
 * a table page that comes back changed; a page that is given back while the GPU can reach it; a range that is retired twice or after its connection has
 * gone; an interrupt that nobody will ever look at, or one that never ends; and when all sleep for ever. */
#pragma once
#include "model.hpp"
#include <atomic>
#include <deque>
#include <functional>
#include <pthread.h>
#include <sys/mman.h>
#include <thread>
#include <ucontext.h>

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define G57_ASAN 1
#include <sanitizer/common_interface_defs.h>
#endif
#if __has_feature(thread_sanitizer)
#define G57_TSAN 1
extern "C" {
void AnnotateIgnoreReadsBegin(const char *, int); void AnnotateIgnoreReadsEnd(const char *, int);
void AnnotateIgnoreWritesBegin(const char *, int); void AnnotateIgnoreWritesEnd(const char *, int);
void AnnotateIgnoreSyncBegin(const char *, int); void AnnotateIgnoreSyncEnd(const char *, int);
}
#endif
#endif

namespace g57test {

template <bool kThreads> class OsFor {
  public:
    struct Region {
        OsFor &os;
        uint32_t rd32(uint32_t at) { Guard g(os); return os.model.rd32(at); }
        void wr32(uint32_t at, uint32_t v) { Guard g(os); os.model.wr32(at, v); }
    };
    /* A free one is all zero, like in an object that has just been allocated. `rank`: who sets it gets a check that a lower one is always taken first */
    struct Lock {
        pthread_mutex_t mutex; /* ThreadOs */
        uint32_t held, rank;   /* TestOs: by fiber held - 1 */
    };
    Model &model;
    Chooser &choose;
    Region region{*this};

    /* ---- What a test may ask for, and look at ---- */
    uint32_t fail_at = 0;        /* the n-th allocate() from now on fails; then 0 again */
    std::atomic<uint64_t> finisher_turns{0};
    uint32_t move_at = 0;         /* moves() */
    std::function<void()> on_last_failure{};
    uint32_t listens_fail_more = 0; /* and so many after it */
    uint32_t listens_fail_at = 0; /* event_listen() */
    uint32_t tables_fail_at = 0, pieces_fail_at = 0, power_fails = 0;
    uint32_t late_at = 0, late_us = 0; /* TestOs: the thread has no core for so long before the n-th now() */
    uint32_t switch_odds = 4;    /* one of so many chances to let somebody else go on is taken. 0: only who sleeps gives way */
    uint32_t speed = 4;          /* ThreadOs: microseconds of the GPU in a real one */
    bool quiet = true;           /* log() prints nothing */
    std::function<void(Object &)> on_destroy;            /* instead of what destroy() does */
    std::function<void(Range &)> on_retired;
    std::function<void(Connection &)> on_connection_gone;
    std::function<void(SurfaceUse &, int)> on_surface;   /* 2: begins, 1: ends well, 0: not */
    uint64_t blocks = 0, bytes = 0, tables = 0, objects = 0, destroyed = 0, pieces = 0, powers = 0, interrupts = 0, connections_gone = 0, cleans = 0, forgets = 0, listens = 0;
    bool is_busy = false;

    explicit OsFor(Model &m) : model(m), choose(m.choose) {
        if constexpr (kThreads) {
            pthread_mutexattr_t a;
            pthread_mutexattr_init(&a), pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE), pthread_mutex_init(&inside_, &a), pthread_mutexattr_destroy(&a);
            pthread_condattr_t c;
            pthread_condattr_init(&c), pthread_condattr_setclock(&c, CLOCK_MONOTONIC);
            for (Bed &b : bed_) pthread_mutex_init(&b.mutex, nullptr), pthread_cond_init(&b.cond, &c);
            pthread_condattr_destroy(&c);
        }
    }
    ~OsFor() {
        for (auto &f : fiber_)
            if (f->stack) munmap(f->stack, kStack);
    }
    OsFor(const OsFor &) = delete;

    /* ---- Os: locks, time, sleep ---- */

    void lock(Lock &l) {
        for (const Lock *h : held()) {
            if (h == &l) die("%s takes a lock twice", name());
            if (h->rank && l.rank && h->rank >= l.rank) die("%s takes a lock of rank %u with one of rank %u", name(), l.rank, h->rank);
        }
        if constexpr (kThreads) pthread_mutex_lock(&l.mutex);
        else {
            for (const Lock *h : held()) { /* and the same order for ever */
                if (order_.count({&l, h})) die("%s takes two locks in another order than before", name());
                order_.insert({h, &l});
            }
            if (l.held) {
                if (!fiber_now_) die("a lock is held, and there is nobody else");
                fiber_now_->lock = &l;
                give_way(State::Lock);
            }
            l.held = fiber_now_ ? fiber_now_->number + 1 : ~0u;
        }
        held().push_back(&l);
    }
    void unlock(Lock &l) {
        auto &h = held();
        const auto at = std::find(h.begin(), h.end(), &l);
        if (at == h.end()) die("%s gives away a lock that it does not have", name());
        h.erase(at);
        if constexpr (kThreads) pthread_mutex_unlock(&l.mutex);
        else l.held = 0, chance();
    }
    uint64_t now() {
        if constexpr (!kThreads)
            if (late_at && !--late_at) delay(late_us);
        Guard g(*this);
        return model.now;
    }
    void delay(uint32_t us) {
        if constexpr (kThreads) nanoseconds(us * 1000u / speed + 1u);
        else model.pass(us), serve();
    }
    bool until(uint32_t raw, uint32_t bits, uint32_t us) {
        no_lock("until");
        const uint32_t i = raw == reg::kGpuRaw ? 0 : raw == reg::kJobRaw ? 1 : 2;
        if (raw != reg::kRaw[i]) die("until(%#x)", raw);
        const uint64_t end = now() + us;
        region.wr32(raw + reg::kMask, bits);
        bool there;
        for (;;) {
            const bool over = now() >= end; /* first the time: the thread may be held up before it looks */
            there = look([&] { return (model.raw(i) & bits) != 0u; });
            if (there || over) break;
            if constexpr (kThreads) nanoseconds(5000);
            else if (!fiber_now_) model.pass_until(std::min(model.next_due(), end)), serve();
            else fiber_now_->raw = i, fiber_now_->bits = bits, fiber_now_->deadline = end, give_way(State::Raw);
        }
        region.wr32(raw + reg::kMask, 0);
        return there;
    }
    Woken sleep(const void *on, Lock &l, uint64_t until_us) {
        if (held().size() != 1u || held()[0] != &l) die("%s sleeps with another lock held", name());
        if constexpr (kThreads) {
            Bed &b = bed(on);
            pthread_mutex_lock(&b.mutex);
            const uint64_t count = b.count;
            unlock(l);
            Woken w = Woken::Yes;
            while (b.count == count) {
                if (t_self->aborted) { t_self->aborted = false, w = Woken::Aborted; break; }
                if (until_us != kNever && now() >= until_us) { w = Woken::TimedOut; break; }
                rest(b, 200);
            }
            pthread_mutex_unlock(&b.mutex);
            lock(l);
            return w;
        } else {
            if (!fiber_now_) die("a sleep outside of run()");
            Fiber &f = *fiber_now_;
            f.on = on, f.woken = false, f.deadline = until_us;
            held().clear(), l.held = 0;
            give_way(State::Sleep);
            const Woken w = f.aborted ? Woken::Aborted : f.woken ? Woken::Yes : Woken::TimedOut;
            f.aborted = false, f.on = nullptr;
            lock(l);
            return w;
        }
    }
    void wake(const void *on) {
        if constexpr (kThreads) {
            Bed &b = bed(on);
            pthread_mutex_lock(&b.mutex), ++b.count, pthread_cond_broadcast(&b.cond), pthread_mutex_unlock(&b.mutex);
        } else
            for (auto &f : fiber_)
                if (f->state == State::Sleep && f->on == on) f->woken = true;
    }
    void wake_gpu() { wake_flag(0); }
    void wake_finisher() { wake_flag(1); }
    void wake_grower() { wake_flag(2); }

    /* ---- Os: power ---- */

    bool power(bool on) {
        no_lock("power");
        Guard g(*this);
        if (on && power_fails) return --power_fails, false;
        model.power(on), ++powers;
        return true;
    }
    void busy(bool on) {
        Guard g(*this);
        if (!on && !model.dark() && !model.empty()) die("the clock may go down, and a chain is on a slot");
        is_busy = on;
    }

    /* ---- Os: memory ---- */

    void *allocate(uint64_t size) {
        no_lock("allocate");
        {
            Guard g(*this);
            if (fail_at && !--fail_at) return nullptr;
        }
        if (!size) die("0 bytes are allocated");
        void *const p = std::calloc(1, size);
        {
            Guard g(*this);
            block_[p] = size, ++blocks, bytes += size;
        }
        chance();
        return p;
    }
    void release(void *p, uint64_t size) {
        no_lock("release");
        {
            Guard g(*this);
            const auto b = block_.find(p);
            if (b == block_.end()) die("release of %p, which is not there", p);
            if (b->second != size) die("%llu bytes come back as %llu", (unsigned long long)b->second, (unsigned long long)size);
            block_.erase(b), --blocks, bytes -= size;
        }
        std::free(p);
    }
    bool table_page(TablePage &t) {
        no_lock("table_page");
        {
            Guard g(*this);
            if (tables_fail_at && !--tables_fail_at) return false;
            Page &p = model.take_page(Use::Table, false);
            p.backing = reinterpret_cast<void *>(p.pa ^ 0x5a5a000000000ull);
            t = {reinterpret_cast<volatile uint64_t *>(p.memory()), p.pa, p.backing}, ++tables;
        }
        chance();
        return true;
    }
    void release_table_page(const TablePage &t) {
        no_lock("release_table_page");
        Guard g(*this);
        Page &p = model.page(t.pa);
        if (p.use != Use::Table || p.pa != t.pa || p.backing != t.backing || reinterpret_cast<volatile uint64_t *>(p.ram) != t.cpu) die("table page %#llx does not come back as it was", (unsigned long long)t.pa);
        model.give_back(t.pa), --tables;
    }
    bool heap_piece(Heap &h, uint32_t n, uint64_t pages[128]) {
        no_lock("heap_piece");
        {
            Guard g(*this);
            if (pieces_fail_at && !--pieces_fail_at) return false;
            if (uint64_t{n} * (2u << 20) >= h.range.bytes) die("piece %u of a heap of %llu bytes", n, (unsigned long long)h.range.bytes);
            auto &p = body(h.object).pages;
            for (uint32_t i = 0; i < 128; ++i) p.push_back(pages[i] = model.take_page(Use::Data, false, body(h.object).owner).pa);
            ++pieces;
        }
        chance();
        return true;
    }
    void clean(Memory &m, uint64_t offset, uint64_t size) { caches(m, offset, size, false); }
    void forget(Memory &m, uint64_t offset, uint64_t size) { caches(m, offset, size, true); }
    void surface_begins(SurfaceUse &u) {
        no_lock("surface_begins");
        Guard g(*this);
        if (!begun_.insert(&u).second) die("a surface's use begins twice");
        if (on_surface) on_surface(u, 2);
    }
    void surface_ends(SurfaceUse &u, bool good) {
        no_lock("surface_ends");
        Guard g(*this);
        if (!begun_.erase(&u)) die("a surface's use ends that has not begun");
        if (on_surface) on_surface(u, good);
    }

    /* ---- Os: shared events. They have references: one of the program's, one for each timeline entry, one while somebody is to be told ---- */

    struct Shared {
        uint64_t value = 0;
        uint32_t references = 1;
        bool back = false; /* takes every value, also a lower one */
        std::vector<uint64_t> asked{};
        uint32_t underway = 0;
    };
    Shared *make_event(bool back = false) {
        Guard g(*this);
        Shared *const e = shared_.emplace_back(std::make_unique<Shared>()).get();
        return e->back = back, e;
    }
    void *retain_event(Shared *e) { Guard g(*this); return ++e->references, e; }
    /* The last program gives it back. Then it gets its highest value, as in macOS */
    void drop_event(Shared *e) { event_signal(e, ~0ull), event_release(e); }
    bool events_left() {
        Guard g(*this);
        return std::any_of(shared_.begin(), shared_.end(), [](const auto &e) { return e->references != 0u; });
    }
    uint64_t event_value(void *of) {
        auto *const e = static_cast<Shared *>(of);
        {
            Guard g(*this);
            if (!e->references) die("somebody looks at an event that is gone");
            moves(*e);
        }
        return __atomic_load_n(&e->value, __ATOMIC_ACQUIRE);
    }
    void set(Shared &e, uint64_t value) {
        if (value > e.value || e.back) __atomic_store_n(&e.value, value, __ATOMIC_RELEASE);
        for (const uint64_t v : e.asked)
            if (v <= e.value) tell_.push_back({&e, v}), ++e.underway;
        std::erase_if(e.asked, [&](uint64_t v) { return v <= e.value; });
    }
    /* Anybody can signal at any time, whoever has our locks: just before the so manieth look at a value or request to be told */
    void moves(Shared &e) {
        if (move_at && !--move_at) set(e, e.value + 1u), wake_flag(3);
    }
    void event_signal(void *of, uint64_t value) {
        no_lock("event_signal");
        auto *const e = static_cast<Shared *>(of);
        {
            Guard g(*this);
            if (!e->references) die("an event is signalled that is gone");
            set(*e, value);
        }
        wake_flag(3), chance();
    }
    bool event_listen(void *of, uint64_t value) {
        no_lock("event_listen");
        auto *const e = static_cast<Shared *>(of);
        bool fails = false;
        {
            Guard g(*this);
            if (!e->references) die("somebody wants to be told of an event that is gone");
            moves(*e);
            if (listens_fail_at && !--listens_fail_at) fails = true, listens_fail_at = listens_fail_more ? 1u : 0u, listens_fail_more -= listens_fail_at;
            else ask(*e, value);
        }
        if (fails && !listens_fail_at && on_last_failure) on_last_failure();
        if (fails) return false;
        wake_flag(3), chance();
        return true;
    }
    void ask(Shared &e, uint64_t value) {
        ++e.references, ++listens;
        if (std::count(e.asked.begin(), e.asked.end(), value)) die("two ask for the same value of an event");
        if (e.asked.size() + e.underway >= kAsked) die("too many requests for one event");
        if (e.value >= value) tell_.push_back({&e, value}), ++e.underway;
        else e.asked.push_back(value);
    }
    void event_release(void *of) {
        no_lock("event_release");
        Guard g(*this);
        if (!static_cast<Shared *>(of)->references--) die("an event is given back too often");
    }

    /* ---- Os: objects ---- */

    void destroy(Object &o) {
        no_lock("destroy");
        if (__atomic_load_n(&o.references, __ATOMIC_ACQUIRE)) die("an object is destroyed with %u references", o.references);
        if (on_destroy) {
            { Guard g(*this); ++destroyed; }
            return on_destroy(o);
        }
        Body b;
        {
            Guard g(*this);
            b = std::move(body(o)), body_.erase(&o), ++destroyed, --objects;
            model.give_back(b.pages.data(), b.pages.size());
            retired_.erase(b.range);
            if (b.range && owner_.count(b.range)) die("an object is destroyed, and its range was never retired");
        }
        release(&o, b.size);
    }
    /* The object that a range is in */
    static Object &object_of(Range &r) {
        static_assert(offsetof(Memory, range) == offsetof(Heap, range));
        return *reinterpret_cast<Object *>(reinterpret_cast<char *>(&r) - offsetof(Memory, range));
    }
    void retired(Range &r) {
        no_lock("retired");
        {
            Guard g(*this);
            if (!retired_.insert(&r).second) die("a range is retired twice");
            owner_.erase(&r);
            if (!on_retired)
                if (const auto b = body_.find(&object_of(r)); b != body_.end()) model.must_be_gone(b->second.pages.data(), b->second.pages.size());
        }
        if (on_retired) on_retired(r);
        else astro::g57::release(*this, object_of(r));
    }
    void connection_gone(Connection &c) {
        no_lock("connection_gone");
        {
            Guard g(*this);
            ++connections_gone;
            if (!gone_.insert(&c).second) die("a connection goes twice");
            for (const auto &[range, connection] : owner_)
                if (connection == &c) die("a connection has gone before its range at %#llx was retired", (unsigned long long)range->first);
        }
        if (on_connection_gone) on_connection_gone(c);
    }
    [[gnu::format(printf, 2, 3)]] void log(const char *format, ...) {
        if (quiet) return;
        va_list v;
        va_start(v, format), std::vprintf(format, v), va_end(v), std::putchar('\n');
    }

    /* ---- Objects for tests. With one reference, and freed by destroy(). `size`: for a struct that begins with the object */

    /* Zeroed and out of the CPU's caches. `owner`: see Model::mark */
    Memory *make_memory(uint64_t size, uint32_t cpu = G57_CACHED, uint32_t kind = G57_DATA, uint64_t owner = 0) {
        Memory *const m = make<Memory>(Kind::Memory, sizeof(Memory));
        if (!m) return nullptr;
        m->type = uint8_t(kind), m->cpu = uint8_t(cpu), m->gpu_writes = kind == G57_DATA, m->range.bytes = size;
        Guard g(*this);
        Body &b = body(m->object);
        b.range = &m->range, b.owner = owner;
        for (uint64_t i = 0; i < size; i += kPageBytes) b.pages.push_back(model.take_page(Use::Data, cpu == G57_CACHED, owner).pa);
        return m;
    }
    Heap *make_heap(uint64_t size, uint64_t owner = 0) {
        Heap *const h = make<Heap>(Kind::Heap, sizeof(Heap));
        if (!h) return nullptr;
        h->range.bytes = size, h->range.heap = true;
        Guard g(*this);
        body(h->object).range = &h->range, body(h->object).owner = owner;
        return h;
    }
    template <class T> T *make(Kind kind, uint64_t size) {
        T *const t = static_cast<T *>(allocate(size));
        if (!t) return nullptr;
        t->object.references = 1, t->object.kind = kind;
        Guard g(*this);
        body_[&t->object].size = size, ++objects;
        return t;
    }
    std::vector<uint64_t> pages_of(Object &o) { Guard g(*this); return body(o).pages; }
    /* This range has to be retired before the connection goes */
    void belongs(Range &r, Connection &c) { Guard g(*this); owner_[&r] = &c, retired_.erase(&r); }

    /* As a program does it, through its own caches */
    void write(Memory &m, uint64_t offset, const void *from, uint64_t size) {
        Guard g(*this);
        each_piece(m, offset, size, [&](uint64_t pa, uint64_t done, uint64_t n) { model.cpu_write(pa, static_cast<const char *>(from) + done, n); });
    }
    void read(Memory &m, uint64_t offset, void *to, uint64_t size) {
        Guard g(*this);
        each_piece(m, offset, size, [&](uint64_t pa, uint64_t done, uint64_t n) { model.cpu_read(pa, static_cast<char *>(to) + done, n); });
    }
    template <class T> T read(Memory &m, uint64_t offset) { T v; return read(m, offset, &v, sizeof(v)), v; }
    template <class T> void write(Memory &m, uint64_t offset, const T &v) { write(m, offset, &v, sizeof(v)); }

    void nothing_left(size_t pages = 0) {
        Guard g(*this);
        if (blocks) die("%llu allocations are left, %llu bytes", (unsigned long long)blocks, (unsigned long long)bytes);
        if (tables) die("%llu table pages are left", (unsigned long long)tables);
        if (objects) die("%llu objects are left", (unsigned long long)objects);
        if (!begun_.empty()) die("%zu uses of surfaces have not ended", begun_.size());
        for (const auto &e : shared_)
            if (e->references) die("an event is left");
        if (model.pages() != pages) die("%zu pages are left, not %zu", model.pages(), pages);
    }

    /* ---- Threads ---- */

    /* Until `test` is through. Then the other threads stop wherever they sleep */
    void run(std::function<void()> test) {
        if constexpr (kThreads) {
            Self self{"main", false, {}};
            t_self = &self;
            clock_gettime(CLOCK_MONOTONIC, &began_), base_ = model.now;
            std::thread gpu([this] { Self s{"GPU", false, {}}; t_self = &s; play(); });
            test();
            stop_.store(true);
            for (uint32_t i = 0; i < 4; ++i) wake_flag(i);
            for (auto &t : thread_)
                if (t->thread.joinable()) t->thread.join();
            gpu.join();
            t_self = nullptr;
        } else {
            stop_ = false;
            const uint32_t n = spawn("main", std::move(test));
            while (fiber_[n]->state != State::Done) next();
            stop_ = true; /* those that have nothing to do may end */
            for (size_t i = 0; i < fiber_.size(); ++i)
                while (fiber_[i]->state == State::Flag) go_on(*fiber_[i]);
        }
    }
    uint32_t spawn(const char *who, std::function<void()> does) {
        if constexpr (kThreads) {
            auto t = std::make_unique<Thread>();
            Thread &r = *t;
            r.self.name = who;
            uint32_t n;
            {
                Guard g(*this);
                n = uint32_t(thread_.size()), thread_.push_back(std::move(t));
            }
            r.thread = std::thread([&r, does = std::move(does)] { t_self = &r.self; does(); });
            return n;
        } else {
            auto f = std::make_unique<Fiber>();
            f->number = uint32_t(fiber_.size()), f->name = who, f->does = std::move(does), f->state = State::Ready;
            f->stack = static_cast<char *>(mmap(nullptr, kStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
            if (f->stack == MAP_FAILED) die("no stack");
            mprotect(f->stack, 65536, PROT_NONE);
            getcontext(&f->context);
            f->context.uc_stack.ss_sp = f->stack + 65536, f->context.uc_stack.ss_size = kStack - 65536, f->context.uc_link = nullptr;
            const uintptr_t self = reinterpret_cast<uintptr_t>(this);
            makecontext(&f->context, reinterpret_cast<void (*)()>(&enter), 2, unsigned(self >> 32), unsigned(self));
            fiber_.push_back(std::move(f));
            return uint32_t(fiber_.size() - 1);
        }
    }
    void join(uint32_t n) {
        if constexpr (kThreads) {
            Thread *t;
            { Guard g(*this); t = thread_[n].get(); }
            t->thread.join();
        } else
            while (fiber_[n]->state != State::Done) nap(20);
    }
    /* As a signal: its sleep() ends with Aborted, the one it is in or the next */
    void abort(uint32_t n) {
        if constexpr (kThreads) { Guard g(*this); thread_[n]->self.aborted = true; }
        else fiber_[n]->aborted = true;
    }
    void nap(uint64_t us) {
        if constexpr (kThreads) nanoseconds(us * 1000u / speed + 1u);
        else if (!fiber_now_) model.pass(us), serve();
        else fiber_now_->deadline = model.now + us, give_way(State::Nap);
    }
    template <class Ready> void wait_for(Ready ready, uint64_t limit_us, const char *what = "something") {
        for (const uint64_t end = now() + limit_us; !ready(); nap(20))
            if (now() > end) die("%s has not happened after %llu us", what, (unsigned long long)limit_us);
    }
    /* The driver's three threads. `part`: gpu_step() and finisher_step() say when they want to go on, grower_step() whether there is more to do */
    template <class Part> void threads(Part &part) {
        gpu_thread([&part] { return uint64_t(part.gpu_step()); });
        spawn("finisher", [this, &part] {
            while (!stop_) { ++finisher_turns; take_flag(1); wait_flag(1, part.finisher_step()); }
        });
        spawn("grower", [this, &part] {
            while (!stop_) { take_flag(2); wait_flag(2, part.grower_step() ? 0 : kNever); }
        });
        if constexpr (requires { part.event_moved(nullptr, 0u); })
            spawn("macOS's events", [this, &part] {
                while (!stop_) {
                    take_flag(3);
                    for (Told t; (t = look([&] { return next_told(); })).event;) part.event_moved(t.event, t.value), event_release(t.event);
                    wait_flag(3, kNever);
                }
            });
    }
    void gpu_thread(std::function<uint64_t()> step) {
        spawn("GPU thread", [this, step = std::move(step)] {
            while (!stop_) {
                look([&] { told_ = false; });
                take_flag(0);
                const uint64_t time = step();
                if (!held().empty()) die("the GPU thread sleeps with a lock held");
                look_at_masks();
                wait_flag(0, time);
            }
        });
    }

  private:
    static constexpr size_t kStack = 1u << 18; /* AddressSanitizer clears as much at each switch */
    struct Body { uint64_t size = 0, owner = 0; std::vector<uint64_t> pages; Range *range = nullptr; };
    std::unordered_map<const Object *, Body> body_;
    std::unordered_map<void *, uint64_t> block_;
    std::map<Range *, Connection *> owner_;
    std::set<const Range *> retired_;
    std::set<const Connection *> gone_;
    std::set<const SurfaceUse *> begun_;
    std::set<std::pair<const Lock *, const Lock *>> order_;
    std::vector<std::unique_ptr<Shared>> shared_;
    struct Told { Shared *event = nullptr; uint64_t value = 0; };
    std::deque<Told> tell_;
    Told next_told() {
        if (tell_.empty()) return {};
        const Told t = tell_.front();
        return tell_.pop_front(), --t.event->underway, t;
    }
    uint64_t masked_since_ = 0;
    uint32_t handled_ = 0;
    bool told_ = false; /* a handler has woken the GPU thread since its step began */
    uint64_t handled_at_ = 0;

    /* ---- ThreadOs: real threads ---- */
    struct Self { const char *name; std::atomic<bool> aborted; std::vector<Lock *> held; };
    struct Thread { std::thread thread; Self self{"", false, {}}; };
    struct Bed { pthread_mutex_t mutex; pthread_cond_t cond; uint64_t count = 0; };
    static inline thread_local Self *t_self;
    std::vector<std::unique_ptr<Thread>> thread_;
    Bed bed_[68];           /* 0 to 3: the driver's threads and the events'. The others: by address */
    bool flag_[4]{};        /* ThreadOs: under the bed's mutex */
    std::atomic<bool> stop_{false};
    pthread_mutex_t inside_;
    timespec began_{};
    uint64_t base_ = 0;

    /* Who is in the model. ThreadSanitizer sees neither what happens in there nor that it is one after the other */
    struct Guard {
        OsFor &os;
        explicit Guard(OsFor &o) : os(o) {
#ifdef G57_TSAN
            AnnotateIgnoreSyncBegin(__FILE__, __LINE__), AnnotateIgnoreReadsBegin(__FILE__, __LINE__), AnnotateIgnoreWritesBegin(__FILE__, __LINE__);
#endif
            if constexpr (kThreads) pthread_mutex_lock(&os.inside_);
        }
        ~Guard() {
            if constexpr (kThreads) pthread_mutex_unlock(&os.inside_);
#ifdef G57_TSAN
            AnnotateIgnoreWritesEnd(__FILE__, __LINE__), AnnotateIgnoreReadsEnd(__FILE__, __LINE__), AnnotateIgnoreSyncEnd(__FILE__, __LINE__);
#endif
        }
        Guard(const Guard &) = delete;
    };
    template <class Look> auto look(Look l) { Guard g(*this); return l(); }

    static void nanoseconds(uint64_t n) { const timespec t{time_t(n / 1'000'000'000), long(n % 1'000'000'000)}; nanosleep(&t, nullptr); }
    Bed &bed(const void *on) { return bed_[4 + (reinterpret_cast<uintptr_t>(on) >> 4) % 64]; }
    static void rest(Bed &b, uint32_t us) { /* with its mutex, which comes back */
        timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        t.tv_nsec += long(us) * 1000;
        if (t.tv_nsec >= 1'000'000'000) ++t.tv_sec, t.tv_nsec -= 1'000'000'000;
        pthread_cond_timedwait(&b.cond, &b.mutex, &t);
    }
    /* ThreadOs: the GPU, on its own thread */
    void play() {
        while (!stop_) {
            {
                Guard g(*this);
                timespec t;
                clock_gettime(CLOCK_MONOTONIC, &t);
                const int64_t ns = (t.tv_sec - began_.tv_sec) * 1'000'000'000ll + t.tv_nsec - began_.tv_nsec;
                model.pass_until(base_ + uint64_t(ns / 1000) * speed);
            }
            serve();
            nanoseconds(10'000);
        }
    }

    /* ---- TestOs: fibers ---- */
    enum class State { Ready, Lock, Raw, Sleep, Nap, Flag, Done };
    struct Fiber {
        uint32_t number = 0;
        const char *name = "";
        std::function<void()> does;
        State state = State::Ready;
        ucontext_t context{};
        char *stack = nullptr;
        void *fake = nullptr; /* AddressSanitizer's */
        Lock *lock = nullptr;
        const void *on = nullptr;
        uint32_t raw = 0, bits = 0, flag = 0;
        uint64_t deadline = kNever;
        bool woken = false, aborted = false;
        std::vector<Lock *> held;
    };
    std::vector<std::unique_ptr<Fiber>> fiber_;
    Fiber *fiber_now_ = nullptr;
    ucontext_t host_{};
    void *host_fake_ = nullptr;
    const void *host_stack_ = nullptr;
    size_t host_size_ = 0;
    std::vector<Lock *> host_held_;

    static void enter(unsigned high, unsigned low) { reinterpret_cast<OsFor *>(uintptr_t{high} << 32 | low)->begin(); }
    void begin() {
#ifdef G57_ASAN
        __sanitizer_finish_switch_fiber(nullptr, &host_stack_, &host_size_);
#endif
        fiber_now_->does();
        if (!fiber_now_->held.empty()) die("%s ends with a lock held", name());
        fiber_now_->does = nullptr;
        fiber_now_->state = State::Done;
#ifdef G57_ASAN
        __sanitizer_start_switch_fiber(nullptr, host_stack_, host_size_);
#endif
        setcontext(&host_);
    }
    void give_way(State s) {
        Fiber &f = *fiber_now_;
        f.state = s;
#ifdef G57_ASAN
        __sanitizer_start_switch_fiber(&f.fake, host_stack_, host_size_);
#endif
        swapcontext(&f.context, &host_);
#ifdef G57_ASAN
        __sanitizer_finish_switch_fiber(f.fake, &host_stack_, &host_size_);
#endif
        f.state = State::Ready, f.deadline = kNever;
    }
    bool can_go(const Fiber &f) const {
        switch (f.state) {
        case State::Ready: return true;
        case State::Done: return false;
        case State::Lock: return !f.lock->held;
        case State::Raw: if (model.raw(f.raw) & f.bits) return true; break;
        case State::Sleep: if (f.woken || f.aborted) return true; break;
        case State::Flag: if (flag_[f.flag]) return true; break;
        case State::Nap: break;
        }
        return model.now >= f.deadline;
    }
    /* One of those that can go on does, or time passes until one can */
    void next() {
        serve();
        std::vector<Fiber *> ready;
        for (auto &f : fiber_)
            if (can_go(*f)) ready.push_back(f.get());
        if (ready.empty()) {
            uint64_t time = model.dark() ? kNever : model.next_due();
            for (const auto &f : fiber_)
                if (f->state != State::Done && f->state != State::Lock) time = std::min(time, f->deadline);
            if (time == kNever) all_sleep();
            model.pass_until(time);
            return;
        }
        go_on(*ready[choose.pick(uint32_t(ready.size()))]);
    }
    void go_on(Fiber &f) {
        fiber_now_ = &f;
#ifdef G57_ASAN
        __sanitizer_start_switch_fiber(&host_fake_, f.stack + 65536, kStack - 65536);
#endif
        swapcontext(&host_, &f.context);
#ifdef G57_ASAN
        __sanitizer_finish_switch_fiber(host_fake_, nullptr, nullptr);
#endif
        fiber_now_ = nullptr;
    }
    [[noreturn]] void all_sleep() {
        static constexpr const char *kWhy[] = {"ready", "for a lock", "for an interrupt", "until it is woken", "for a while", "until there is work", "done"};
        for (const auto &f : fiber_) std::fprintf(stderr, "  %s: %s\n", f->name, kWhy[int(f->state)]);
        die("all sleep, and nothing will ever wake them (interrupts %#x %#x %#x, let through %#x %#x %#x)", model.raw(0), model.raw(1), model.raw(2), model.mask(0), model.mask(1), model.mask(2));
    }

    /* ---- Both ---- */

    std::vector<Lock *> &held() {
        if constexpr (kThreads) {
            if (!t_self) { static thread_local Self outside{"somebody", false, {}}; t_self = &outside; }
            return t_self->held;
        } else return fiber_now_ ? fiber_now_->held : host_held_;
    }
    const char *name() {
        if constexpr (kThreads) return held(), t_self->name;
        else return fiber_now_ ? fiber_now_->name : "the test";
    }
    void no_lock(const char *what) { if (!held().empty()) die("%s calls %s with a lock held", name(), what); }
    /* Somebody else may go on here */
    void chance() {
        if constexpr (!kThreads)
            if (fiber_now_ && switch_odds && held().empty() && !choose.pick(switch_odds)) give_way(State::Ready);
    }
    /* The interrupt handlers: no more of this kind, and wake the thread. The line stays up, so one that is late loses nothing */
    void serve() {
        bool woke = false;
        {
            Guard g(*this);
            for (uint32_t i = 0; i < 3; ++i) {
                if (!model.line(i)) continue;
                if (model.now - handled_at_ > 1000) handled_at_ = model.now, handled_ = 0;
                if (++handled_ > 1000) die("interrupt %u never ends: %#x", i, model.raw(i));
                model.wr32(reg::kRaw[i] + reg::kMask, 0), ++interrupts, woke = told_ = true;
            }
        }
        if (woke) wake_flag(0);
    }
    /* Before the GPU thread sleeps: what is there and masked has to be somebody's. Job interrupts always are its own. A space that waits for the
     * grower is masked for a while */
    void look_at_masks() {
        Guard g(*this);
        if (model.dark() || told_) return;
        if (const uint32_t lost = model.raw(1) & ~model.mask(1) & 0x30003u) die("the GPU thread sleeps, and nobody listens to job interrupt %#x", lost);
        if (!(model.raw(2) & ~model.mask(2))) masked_since_ = 0;
        else if (!masked_since_) masked_since_ = model.now;
        else if (model.now - masked_since_ > 2'000'000) die("nobody has looked at fault %#x for 2 s", model.raw(2));
    }
    void wake_flag(uint32_t n) {
        if constexpr (kThreads) {
            Bed &b = bed_[n];
            pthread_mutex_lock(&b.mutex), flag_[n] = true, pthread_cond_broadcast(&b.cond), pthread_mutex_unlock(&b.mutex);
        } else flag_[n] = true;
    }
    void take_flag(uint32_t n) {
        if constexpr (kThreads) pthread_mutex_lock(&bed_[n].mutex), flag_[n] = false, pthread_mutex_unlock(&bed_[n].mutex);
        else flag_[n] = false;
    }
    void wait_flag(uint32_t n, uint64_t time) {
        if (!held().empty()) die("%s sleeps with a lock held", name());
        if constexpr (kThreads) {
            Bed &b = bed_[n];
            pthread_mutex_lock(&b.mutex);
            while (!flag_[n] && !stop_ && (time == kNever || now() < time)) rest(b, 200);
            pthread_mutex_unlock(&b.mutex);
        } else fiber_now_->flag = n, fiber_now_->deadline = time, give_way(State::Flag);
    }
    Body &body(Object &o) {
        const auto b = body_.find(&o);
        if (b == body_.end()) die("an object that the test has not made with make...()");
        return b->second;
    }
    template <class Each> void each_piece(Memory &m, uint64_t offset, uint64_t size, Each each) {
        const auto &p = body(m.object).pages;
        if (offset > p.size() * kPageBytes || size > p.size() * kPageBytes - offset) die("%llu bytes at %llu of a memory of %zu pages", (unsigned long long)size, (unsigned long long)offset, p.size());
        for (uint64_t done = 0; done < size;) {
            const uint64_t at = offset + done, n = std::min<uint64_t>(kPageBytes - at % kPageBytes, size - done);
            each(p[at / kPageBytes] + at % kPageBytes, done, n);
            done += n;
        }
    }
    void caches(Memory &m, uint64_t offset, uint64_t size, bool empty) {
        no_lock(empty ? "forget" : "clean");
        {
            Guard g(*this);
            ++(empty ? forgets : cleans);
            if (body_.count(&m.object)) each_piece(m, offset, size, [&](uint64_t pa, uint64_t, uint64_t n) { model.cpu_clean(pa, n, empty); });
        }
        chance();
    }
};
using TestOs = OsFor<false>;
using ThreadOs = OsFor<true>;

} // namespace g57test
