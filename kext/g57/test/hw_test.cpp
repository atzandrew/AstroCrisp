// SPDX-License-Identifier: MIT
/* g57_hw.hpp against the model of the GPU, and first the model itself: whether it ends a test that does what the hardware would punish.
 *
 *   hw_test            everything
 *   hw_test short      without the slowest orders and with fewer seeds
 *   hw_test SEED       one random run */
#include "../g57_dummy.hpp"
#include "test_os.hpp"
#include <utility>

using namespace g57test;
using May = PlainSpace::May;
using Hw = Hardware<TestOs::Region, TestOs>;

static constexpr uint64_t kDummy = 0x2000000, kChain = 0x10000000, kCount = kChain + 0x2000, kData = 0x20000000, kHeap = 0x7f0000000000;

/* A GPU with the kernel's space, and one program in space 1 with a page for its chains and counters */
struct Rig {
    Model m;
    TestOs os{m};
    Hw hw{os.region, os};
    PlainSpace kernel{m}, program{m};
    uint64_t dummy, chain;
    explicit Rig(Chooser &c, bool starts = true) : m(c) {
        uint32_t words[kDummyBytes / 4];
        dummy = m.take_page(Use::Data, false).pa;
        kernel.map(kDummy, dummy); /* it could write its progress, and must not */
        write_dummy(words, kDummy), m.cpu_write(dummy, words, sizeof(words));
        chain = program.add(kChain);
        MUST(os.power(true));
        if (starts) start(), MUST(hw.open(1, program.root()));
    }
    void start() { MUST(hw.start(kernel.root(), kDummy) == Start::Ok); }
    uint64_t put(const Job &j, uint32_t n = 0) { return m.cpu_write(chain + n * kJobBytes, &j, sizeof(j)), kChain + n * kJobBytes; }
    uint32_t count(uint32_t n) { return m.peek<uint32_t>(chain + kCount - kChain + n * 4); }
    /* A chain of so many jobs with so many tasks, each of which counts in a place of its own */
    uint64_t counting(uint32_t jobs, uint32_t tasks, Script s = {}, uint32_t from = 0) {
        for (uint32_t i = 0; i < jobs; ++i) {
            s.tasks = tasks, s.us = std::max(s.us, 1u), s.count = kCount + (from + i * tasks) * 4;
            put(script_job(s, i + 1 < jobs ? kChain + (from + i + 1) * kJobBytes : 0), from + i);
        }
        return kChain + from * kJobBytes;
    }
    bool once(uint32_t n, uint32_t times = 1, uint32_t from = 0) {
        for (uint32_t i = 0; i < n; ++i)
            if (count(from + i) != times) return false;
        return true;
    }
    Ended ends(uint32_t slot, uint32_t limit_us = 5000) {
        for (const uint64_t end = m.now + limit_us; m.now < end; os.delay(1))
            if (const Ended e = hw.collect(slot); e.ended) return e;
        return {};
    }
    /* Until it is done, going on where it was stopped */
    void completes(uint32_t slot, uint64_t head, const Ended &e) {
        MUST(e.ended);
        if (e.status == status::kDone) return;
        MUST(e.status == status::kStopped);
        MUST(hw.begin(slot, 1, e.tail ? e.tail : head));
        const Ended f = ends(slot);
        MUST(f.ended && f.status == status::kDone);
    }
};
static Script script(uint32_t flags, uint64_t read = 0, uint64_t write = 0, uint64_t heap = 0, uint32_t at = 0, uint32_t end = 0) {
    Script s;
    s.us = 1, s.flags = flags, s.read = read, s.write = write, s.heap = heap, s.at = at, s.end = end;
    return s;
}

template <class Test> static uint64_t all_orders(Test test) {
    Chooser c;
    uint64_t n = 0;
    do test(c), ++n;
    while (c.next());
    return n;
}
static void all_ok(uint64_t n, const char *what) {
    std::printf("ok   %s: all %llu orders\n", what, (unsigned long long)n), std::fflush(stdout), ++g_checks;
}

/* ---- The model: each way to do it wrong ends the test ---- */

static void the_model() {
    const auto wrong = [](const char *says, auto test) { check(dies(says, [&] { Chooser c(1); Rig r(c); test(r); }), says); };
    const auto start = [](Rig &r, uint32_t n, uint32_t space, uint64_t head, uint32_t other = 0) { /* as begin() does it */
        const uint32_t s = reg::slot(n);
        r.m.wr32(s + reg::kHeadNext, uint32_t(head)), r.m.wr32(s + reg::kCoresNext, kFourCores);
        r.m.wr32(s + reg::kConfigNext, (space | 3u << 8 | 3u << 12 | 8u << 16) ^ other), r.m.wr32(s + reg::kCommandNext, 1);
    };
    const auto run = [](Rig &r, const Script &s, uint32_t tasks = 1) { MUST(r.hw.begin(1, 1, r.counting(1, tasks, s))); r.ends(1, 300); };
    wrong("without power", [](Rig &r) { MUST(r.hw.stop() && r.os.power(false)); (void)r.hw.faults(); });
    wrong("power goes off while the cores are on", [](Rig &r) { (void)r.os.power(false); });
    wrong("TTRX-921", [](Rig &r) { r.m.wr32(reg::kCores + reg::kOff, kFourCores); });
    wrong("GPU2017-1336", [](Rig &r) { r.m.wr32(reg::kL2s + reg::kOff, 1); });
    wrong("GPU2017-861", [](Rig &r) { r.m.wr32(reg::kCommand, 8), r.os.delay(100), r.m.wr32(reg::kCores + reg::kOff, 1); });
    wrong("power goes off while a chain is on a slot", [](Rig &r) { r.hw.begin(1, 1, r.counting(1, 100)), (void)r.os.power(false); });
    wrong("without bit 29 of 0xf04", [&](Rig &r) { r.m.wr32(reg::kCoreConfig, 0), start(r, 1, 1, kChain); });
    wrong("writes no progress", [&](Rig &r) { start(r, 1, 1, kChain, 1u << 15); });
    wrong("without a flush at its start or end", [&](Rig &r) { start(r, 1, 1, kChain, 3u << 12); });
    wrong("which is closed", [&](Rig &r) { start(r, 1, 2, kChain); });
    wrong("written while the next chain is set", [&](Rig &r) { r.m.ahead_us = 0, r.m.loud_commands = 0, r.counting(1, 100), start(r, 1, 1, kChain), r.os.delay(20), start(r, 1, 1, kChain, 1u << 11), start(r, 1, 1, kChain); });
    wrong("two chains in a row have the same flag", [&](Rig &r) { const uint64_t h = r.counting(1, 100); start(r, 1, 1, h), r.os.delay(20), start(r, 1, 1, h); });
    wrong("stopped without the chain's flag", [](Rig &r) { r.m.wr32(reg::slot(1) + reg::kCommandNow, 2); });
    wrong("TTRX-3076", [&](Rig &r) { run(r, script(0, 0, 0, 0, 0, status::kBusFault)), r.hw.begin(1, 1, kChain); });
    wrong("the first chain after a start is not the dummy job", [&](Rig &r) {
        r.m.wr32(reg::kCommand, 1), r.os.delay(200);
        r.m.wr32(reg::kCoherency, 31), r.m.wr32(reg::kJobConfig, 1), r.m.wr32(reg::kCoreConfig, 1u << 29), r.m.wr32(reg::kL2s + reg::kOn, 1), r.os.delay(50);
        r.m.wr32(reg::kCores + reg::kOn, kFourCores), r.m.wr32(reg::kTilers + reg::kOn, 1), r.os.delay(50), r.hw.open(1, r.program.root()), start(r, 1, 1, kChain);
    });
    wrong("the dummy job has run before", [](Rig &r) { const uint32_t done = 1; r.m.cpu_write(r.dummy, &done, 4), r.start(); });
    wrong("during a reset", [](Rig &r) { r.m.ahead_us = 0, r.m.wr32(reg::kCommand, 1), (void)r.hw.faults(); });
    wrong("flushed without a lock", [](Rig &r) { r.m.wr32(reg::space(1) + reg::kSpaceCommand, 4); });
    wrong("while it is busy", [](Rig &r) { r.m.silent_commands = 1, r.m.wr32(reg::space(1) + reg::kSpaceCommand, 1), r.m.wr32(reg::space(1) + reg::kRoot, 0); });
    wrong("is opened while slot 1 has a chain in it", [&](Rig &r) { run(r, script(Script::Endless)), r.hw.open(1, r.program.root()); });
    wrong("translations of the old one", [&](Rig &r) {
        run(r, {});
        r.m.wr32(reg::space(1) + reg::kRoot, uint32_t(r.kernel.root())), r.m.wr32(reg::space(1) + reg::kRoot + 4, uint32_t(r.kernel.root() >> 32));
        r.m.wr32(reg::space(1) + reg::kSpaceCommand, 1), r.os.delay(2000);
    });
    wrong("still has a translation to it", [&](Rig &r) { const uint64_t pa = r.program.add(kData); run(r, script(0, 0, kData)), r.program.unmap(kData), r.m.give_back(pa); });
    wrong("while the tables of space 1 lead to it", [](Rig &r) { r.m.give_back(r.program.add(kData)); });
    wrong("the L2 still has to write to it", [&](Rig &r) {
        const uint64_t pa = r.program.add(kData);
        run(r, script(Script::Endless, 0, kData, 0, 1), 2), r.program.unmap(kData), r.m.give_back(pa);
    });
    wrong("the root of space 1 is given back", [](Rig &r) { r.program.destroy(); });
    wrong("no memory, or given back", [&](Rig &r) { r.program.map(kData, 0x700000000), run(r, script(0, kData)); });
    wrong("reaches a page table", [&](Rig &r) { r.program.map(kData, r.program.root() & ~uint64_t{kPageBytes - 1}), run(r, script(0, kData)); });
    wrong("another program's page", [&](Rig &r) { r.m.page(r.program.add(kData)).owner = 7, run(r, script(0, kData)); });
    wrong("whose bytes are still in the CPU's cache", [&](Rig &r) { r.m.cpu_write(r.program.add(kData, true), "x", 1), run(r, script(0, kData)); });
    wrong("as it was before the GPU wrote there", [&](Rig &r) { const uint64_t pa = r.program.add(kData, true); run(r, script(0, 0, kData)), (void)r.m.cpu_read<int>(pa); });
    wrong("goes over what the GPU has written", [&](Rig &r) {
        const uint64_t pa = r.program.add(kData, true);
        run(r, script(0, 0, kData)), r.m.cpu_write(pa, "x", 1), r.m.cpu_clean(pa, 1, true);
    });
    wrong("result is still in the L2", [&](Rig &r) { const uint64_t pa = r.program.add(kData); run(r, script(Script::Endless, 0, kData, 0, 1), 2), (void)r.m.cpu_read<int>(pa); });
    wrong("from its L2, as it was before the CPU wrote there", [&](Rig &r) {
        const uint64_t pa = r.program.add(kData);
        Script s = script(0, kData);
        s.us = 90, s.step = 0;
        r.hw.begin(1, 1, r.counting(1, 9, s)), r.os.delay(200), r.m.cpu_write(pa, "x", 1), r.ends(1);
    });
    wrong("and not 0", [&](Rig &r) { r.m.cpu_write(r.program.add(kData), "x", 1), run(r, script(Script::Expect, kData)); });

    /* And test_os.hpp */
    wrong("takes a lock twice", [](Rig &r) { TestOs::Lock l{}; r.os.lock(l), r.os.lock(l); });
    wrong("in another order than before", [](Rig &r) { TestOs::Lock a{}, b{}; r.os.lock(a), r.os.lock(b), r.os.unlock(a), r.os.lock(a); });
    wrong("calls allocate with a lock held", [](Rig &r) { TestOs::Lock l{}; r.os.lock(l), r.os.allocate(1); });
    wrong("bytes come back as", [](Rig &r) { r.os.release(r.os.allocate(8), 9); });
    wrong("does not come back as it was", [](Rig &r) { TablePage t; MUST(r.os.table_page(t)); t.backing = nullptr, r.os.release_table_page(t); });
    wrong("retired twice", [](Rig &r) { Memory *m = r.os.make_memory(16384); retain(m->object), retain(m->object), r.os.retired(m->range), r.os.retired(m->range); });
    wrong("before its range at", [](Rig &r) { Connection c{}; Memory *m = r.os.make_memory(16384); r.os.belongs(m->range, c), r.os.connection_gone(c); });
    wrong("allocations are left", [](Rig &r) { r.os.allocate(1), r.os.nothing_left(); });
    wrong("nothing will ever wake them", [](Rig &r) { r.os.run([&] { TestOs::Lock l{}; r.os.lock(l), r.os.sleep(&l, l, kNever); }); });
    wrong("nobody listens to job interrupt", [](Rig &r) {
        r.hw.begin(1, 1, r.counting(1, 1)), r.os.gpu_thread([&] { r.os.delay(500), r.hw.listen(0, 0, 0); return kNever; }), r.os.run([&] { r.os.nap(5000); });
    });
    wrong("never ends", [](Rig &r) {
        r.hw.begin(1, 1, r.counting(1, 1)), r.os.gpu_thread([&] { r.hw.listen(0, 0x30003, 0); return kNever; }), r.os.run([&] { r.os.nap(500000); });
    });
}

/* ---- One thing after the other ---- */

static void regions() {
    Chooser c(1);
    for (uint32_t i = 0; i < 200'000; ++i) {
        const uint64_t a = c.number() >> c.pick(64), b = c.number() >> c.pick(64), first = std::min(a, b), last = std::max(a, b), r = lock_region(first, last);
        const uint32_t width = uint32_t(r & 63) + 1;
        MUST(width >= 15);
        if (width == 64) { MUST((first ^ last) >> 47); continue; } /* all */
        const uint64_t from = r >> 6 << 6, to = from + (1ull << width) - 1;
        MUST(width <= 47 && !(from & ((1ull << width) - 1)) && from <= first && last <= to);
        if (width > 15) MUST((first ^ last) >> (width - 1) & 1); /* and none is smaller */
    }
    check(true, "lock regions hold what they have to, and are the smallest");
}

static void starts() {
    for (uint64_t seed = 1; seed <= 50; ++seed) {
        Chooser c(seed);
        {
            Rig r(c);
            MUST(r.m.counts.chains == 1 && r.m.raw(1) == 0 && r.m.mask(0) + r.m.mask(1) + r.m.mask(2) == 0);
            /* Again, while something runs and faults */
            r.hw.begin(1, 1, r.counting(1, 9, script(0, 0, 0, kHeap))), r.hw.listen(~0u, ~0u, ~0u), r.os.delay(c.pick(100));
            r.start();
            MUST(!r.m.open(1) && r.m.open(0) && r.m.empty() && !r.hw.faults() && !r.m.line());
            MUST(r.hw.stop() && r.os.power(false) && r.os.power(true)), r.start();
            MUST(r.m.counts.chains <= 4 && r.m.counts.resets == 3);
        }
        {
            Rig r(c, false);
            r.m.silent_resets[1] = 1, r.start(), MUST(r.m.counts.resets == 1);
            r.m.silent_resets[1] = r.m.silent_resets[2] = 1;
            MUST(r.hw.start(r.kernel.root(), kDummy) == Start::NoReset);
            MUST(r.os.power(false) && r.os.power(true)), r.start();
        }
        {
            Rig r(c, false);
            r.m.silent_power = true;
            MUST(r.hw.start(r.kernel.root(), kDummy) == Start::NoCache);
            r.m.silent_power = false, r.m.silent_commands = 1, r.m.loud_commands = c.pick(3);
            MUST(r.hw.start(r.kernel.root(), kDummy) == Start::NoSpace);
            MUST(r.hw.start(r.kernel.root(), kChain) == Start::NoDummy); /* it waits for a page that is not there */
            const Job bad = script_job(script(0, 0, 0, 0, 0, 0x58));
            r.m.cpu_write(r.dummy + 4096, &bad, sizeof(bad));
            MUST(r.hw.start(r.kernel.root(), kDummy + 4096) == Start::NoDummy);
            r.start(), r.m.silent_clean = true;
            MUST(!r.hw.stop());
        }
    }
    check(true, "start: from any state, after a soft reset without an answer, and each way to fail");
}

static void chains() {
    for (uint64_t seed = 1; seed <= 50; ++seed) {
        Chooser c(seed);
        Rig r(c);
        const uint64_t pa = r.program.add(kData);
        r.put(value_job(kData + 8, 0x123456789abcdef0, kChain + 128)), r.put(value_job(kData + 16, 7), 1);
        MUST(r.hw.begin(1, 1, kChain) && r.ends(1).status == status::kDone);
        MUST(r.m.cpu_read<uint64_t>(pa + 8) == 0x123456789abcdef0 && r.m.cpu_read<uint64_t>(pa + 16) == 7);
        for (const uint32_t end : {0x40u, status::kOutOfMemory, 0x58u}) {
            MUST(r.hw.begin(0, 1, r.counting(2, 3, script(0, 0, 0, 0, 2, end))));
            const Ended e = r.ends(0);
            MUST(e.ended && e.status == end && r.once(2) && r.count(2) == 0);
            const uint32_t zero[4]{};
            r.m.cpu_write(r.chain + kCount - kChain, zero, 16);
        }
        /* The bus, and after it only a start helps */
        MUST(r.hw.begin(1, 1, r.counting(1, 1, script(0, 0, 0, 0, 0, status::kBusFault))) && r.ends(1).status == status::kBusFault);
        r.start(), MUST(r.hw.open(1, r.program.root()));
        /* Kinds of faults */
        const auto fault = [&](const Script &s) {
            MUST(r.hw.begin(1, 1, r.counting(1, 1, s)));
            for (uint32_t i = 0; i < 500 && !r.hw.faults(); ++i) r.os.delay(1);
            MUST(!r.hw.collect(1).ended);
            return r.hw.fault(1);
        };
        const auto kill = [&] {
            MUST(r.hw.stop(1, true) == Stop::Asked && r.hw.close(1) && r.ends(1).ended);
            r.start(), MUST(r.hw.open(1, r.program.root()) && !r.hw.faults());
        };
        Fault f = fault(script(0, 0x40));
        MUST(f.translation() && f.address == 0x40 && !f.bus && (f.status >> 8 & 3) == 2), kill();
        r.program.map(kData + kPageBytes, pa, kPageBytes, May::Read);
        f = fault(script(0, 0, kData + kPageBytes));
        MUST(!f.translation() && f.address == kData + kPageBytes && (f.status >> 8 & 3) == 3), kill();
        f = fault(script(Script::Execute, kData));
        MUST(!f.translation() && (f.status >> 8 & 3) == 1), kill();
        f = fault(script(Script::Bus, kData));
        MUST(f.bus && !f.translation()), kill();
    }
    check(true, "chains: values, tasks, statuses, a bus fault, and what each kind of fault looks like");
}

/* The thread has no core for longer than any limit, before each look at the time in turn. What has come meanwhile counts */
static void held_up() {
    uint32_t places = 0;
    for (uint32_t n = 1, used = 2; used; ++n) {
        Chooser c(n);
        Rig r(c, false);
        r.os.late_us = 200'000, r.os.late_at = n;
        r.start(), used = !r.os.late_at;
        places += used;
    }
    for (uint32_t n = 1, used = 2; used; ++n) {
        Chooser c(n);
        Rig r(c);
        r.os.late_us = 200'000, r.os.late_at = n;
        MUST(r.hw.stop());
        used = !r.os.late_at, places += used;
    }
    MUST(places > 10);
    check(true, "start and stop while the thread has no core for long, at each look at the time");
}

static void answers() {
    for (uint32_t loud = 0; loud < 3; ++loud) {
        Chooser c(loud + 1);
        Rig r(c);
        r.m.loud_commands = loud, r.m.silent_commands = 1;
        MUST(!(loud == 0 ? r.hw.added(1, kData, kData) : loud == 1 ? r.hw.removed(1, kData, kData) : r.hw.close(1)));
        MUST(!r.hw.added(1, kData, kData) && !r.hw.open(1, r.program.root())); /* it stays so */
        r.start(), MUST(r.hw.open(1, r.program.root()));
        MUST(r.hw.begin(1, 1, r.counting(1, 3)) && r.ends(1).status == status::kDone && r.once(3));
    }
    check(true, "a command without an answer is seen, and a start helps");
}

static void endless() {
    Chooser c(1);
    Rig r(c);
    MUST(r.hw.begin(1, 1, r.counting(1, 2, script(Script::Endless, 0, 0, 0, 1))));
    r.os.delay(100);
    MUST(r.hw.stop(1, false) == Stop::Asked && !r.ends(1).ended);
    MUST(r.hw.stop(1, true) == Stop::Asked && r.ends(1).status == status::kTerminated);
    MUST(r.hw.begin(1, 1, r.counting(1, 2, script(Script::Deaf), 8)));
    r.os.delay(100);
    MUST(r.hw.stop(1, true) == Stop::Asked && !r.ends(1).ended);
    r.start(), MUST(r.m.empty());
    check(true, "a job that never ends: a hard stop, and for a deaf one a start");
}
/* Pages go while the job still runs that has written there */
static void pages_go() {
    for (uint64_t seed = 1; seed <= 20; ++seed) {
        Chooser c(seed);
        Rig r(c);
        const uint64_t pa = r.program.add(kData);
        MUST(r.hw.begin(1, 1, r.counting(1, 2, script(Script::Endless, 0, kData, 0, 1))));
        r.os.delay(100), r.program.unmap(kData);
        MUST(r.m.running(1) && r.hw.removed(1, kData, kData + kPageBytes - 1));
        r.m.give_back(pa);
        MUST(r.hw.stop(1, true) == Stop::Asked && r.ends(1).status == status::kTerminated);
    }
    check(true, "pages go while the job runs that has written there");
}
/* A fault that is left over from a chain that is gone. Who clears it does no harm to the chain that runs */
static void left_over() {
    Chooser c(1);
    Rig r(c);
    MUST(r.hw.begin(1, 1, r.counting(1, 90)));
    r.os.delay(20), r.m.late_fault(1, kHeap);
    MUST(r.hw.faults() == 2u && r.hw.fault(1).translation() && r.hw.fault(1).address == kHeap);
    r.hw.clear_fault(1);
    MUST(!r.hw.faults() && r.ends(1).status == status::kDone && r.once(90));
    check(true, "a fault that is left over while another chain runs");
}
/* A runs, B is taken back from the second place, and C comes there. A stop that is meant for A must not fit C. Needed when both places are used */
static void two_places() {
    Chooser c(1);
    Rig r(c);
    MUST(r.hw.begin(1, 1, r.counting(1, 90, script(0), 16)));
    r.os.delay(20);
    const uint64_t b = r.counting(1, 1);
    MUST(r.m.running(1) && r.hw.begin(1, 1, b) && r.m.waiting(1) && !r.hw.begin(1, 1, b));
    MUST(r.hw.stop(1, false) == Stop::TakenBack && !r.m.waiting(1) && r.m.running(1));
    MUST(r.hw.begin(1, 1, b) && r.m.waiting(1)); /* the model compares the flags */
    check(true, "a chain that was taken back from the second place, and another in its stead");
}

/* ---- All orders ---- */

/* A chain that is stopped at any moment: before it is taken, in its first header, in each task, at its end, and after it. In the end each task ran once */
static uint64_t stops(bool hard, uint32_t looks, uint32_t jobs, uint32_t tasks) {
    return all_orders([&](Chooser &c) {
        Rig r(c);
        const uint64_t head = r.counting(jobs, tasks, script(0));
        r.m.racing = true;
        MUST(r.hw.begin(1, 1, head));
        Ended e{};
        for (uint32_t i = 0; i < looks && !e.ended; ++i) e = r.hw.collect(1);
        const Stop s = e.ended ? Stop::Asked : r.hw.stop(1, hard);
        if (s == Stop::TakenBack) {
            r.m.racing = false;
            MUST(!r.m.running(1) && !r.m.waiting(1) && r.once(jobs * tasks, 0) && !r.hw.collect(1).ended);
            MUST(r.hw.begin(1, 1, head));
            e = r.ends(1);
        } else {
            if (!e.ended) e = r.hw.collect(1);
            r.m.racing = false;
            if (!e.ended) e = r.ends(1);
        }
        MUST(e.ended && !r.hw.collect(1).ended);
        if (hard && s != Stop::TakenBack && e.status != status::kDone) {
            MUST(e.status == status::kTerminated);
            for (uint32_t i = 0; i < jobs * tasks; ++i) MUST(r.count(i) <= 1);
        } else {
            if (e.status == status::kStopped) { /* it says in which job it was */
                uint32_t done = 0;
                while (done < jobs * tasks && r.count(done)) ++done;
                MUST(done < jobs * tasks && (e.tail == head + done / tasks * kJobBytes || (!e.tail && !done)));
            }
            r.completes(1, head, e);
            MUST(r.once(jobs * tasks));
        }
        /* The next one notices nothing of it */
        MUST(r.hw.begin(1, 1, r.counting(1, 1, script(0), 32)));
        MUST(r.ends(1).status == status::kDone && r.once(1, 1, 32));
    });
}

/* Chains on both slots, one of them stopped */
static uint64_t both_slots() {
    return all_orders([](Chooser &c) {
        Rig r(c);
        const uint64_t a = r.counting(1, 1, script(0)), b = r.counting(1, 1, script(0), 32);
        MUST(r.hw.begin(0, 1, a) && r.hw.begin(1, 1, b));
        r.m.racing = true;
        const Stop s = r.hw.stop(1, false);
        Ended e = r.hw.collect(0);
        r.m.racing = false;
        if (!e.ended) e = r.ends(0);
        MUST(e.status == status::kDone && r.once(1));
        if (s == Stop::TakenBack) MUST(r.hw.begin(1, 1, b));
        r.completes(1, b, r.ends(1));
        MUST(r.once(1, 1, 32));
    });
}

/* A chain on each slot reaches for pages that come when they ask. The second fault comes before, during and after the repair of the first */
static uint64_t growth(uint32_t slots, uint32_t tasks) {
    return all_orders([&](Chooser &c) {
        Rig r(c);
        for (uint32_t n = 0; n < slots; ++n) MUST(r.hw.begin(n, 1, r.counting(1, tasks, script(0, 0, 0, kHeap + n * tasks * kPageBytes), n * 32)));
        r.os.delay(c.pick(5));
        Ended e[2]{};
        uint32_t repaired = 0;
        for (const uint64_t end = r.m.now + 500; r.m.now < end && !(e[0].ended && (slots == 1 || e[1].ended)); r.os.delay(1)) {
            for (uint32_t n = 0; n < slots; ++n)
                if (!e[n].ended) e[n] = r.hw.collect(n);
            if (!(r.hw.faults() & 2u)) continue;
            const Fault f = r.hw.fault(1);
            const uint64_t page = f.address & ~uint64_t{kPageBytes - 1};
            MUST(f.translation() && page >= kHeap && page < kHeap + slots * tasks * kPageBytes);
            if (!r.m.look_up(r.program.root(), page)) r.program.add(page);
            r.m.racing = ++repaired <= 2; /* the others are the same again */
            MUST(r.hw.repaired(1, page, page + kPageBytes - 1));
            r.m.racing = false;
        }
        for (uint32_t n = 0; n < slots; ++n) MUST(e[n].ended && e[n].status == status::kDone && r.once(tasks, 1, n * 32));
        MUST(repaired >= 1 && !r.hw.faults());
    });
}

/* A program goes while its chain runs or waits for a page: hard stop, close. After that its pages may go, and the space is as new */
static uint64_t goes(bool faults) {
    return all_orders([&](Chooser &c) {
        Rig r(c);
        const uint64_t pa = r.program.add(kData);
        MUST(r.hw.begin(1, 1, r.counting(1, 2, script(0, 0, kData, faults ? kHeap : 0))));
        if (faults) r.os.delay(20), MUST(r.hw.faults() == 2u);
        r.m.racing = true;
        const Stop s = r.hw.stop(1, true);
        MUST(r.hw.close(1));
        r.m.racing = false;
        Ended e{};
        if (s == Stop::Asked) {
            e = r.ends(1);
            MUST(e.ended && e.status != status::kStopped && (!faults || e.status != status::kDone));
        }
        MUST(r.m.empty() && !r.m.open(1));
        const uint64_t pages[] = {pa, r.chain};
        r.m.give_back(pages, 2), r.program.destroy();
        if (e.status == status::kBusFault) r.start();
        PlainSpace other(r.m);
        r.chain = other.add(kChain);
        MUST(r.hw.open(1, other.root()) && !r.hw.faults()); /* nothing is left for the new owner */
        MUST(r.hw.begin(1, 1, r.counting(1, 1)) && r.ends(1).status == status::kDone && r.once(1));
    });
}

/* ---- By a seed: three programs, both slots, and everything that can happen to them ---- */

struct Program {
    PlainSpace tables;
    uint32_t place; /* its address space */
    bool open = false;
    Program(Model &m, uint32_t n) : tables(m), place(n) {}
};
struct Work {
    bool there = false, on = false, bad = false, hard = false, asked = false, stopped = false;
    uint32_t program = 0, tasks = 0;
    uint64_t address = 0, page = 0, head = 0, heap = 0;
    std::vector<std::pair<uint64_t, uint64_t>> heaps; /* address, page */
};
struct Numbers { uint64_t chains, stopped, resumed, taken, grown, killed, restarts; };

class Random {
    Chooser c;
    Rig r{c};
    std::vector<std::unique_ptr<Program>> program;
    Work work[4];
    Work *on[2]{};
    std::vector<Work *> later; /* their pages go after the next start */
    uint64_t next = 0x40000000;
    bool restart = false;

    bool gone(Work &w) { /* its pages go, also while others of the program run */
        Program &p = *program[w.program];
        std::vector<uint64_t> pages{w.page};
        uint64_t first = w.address, last = w.address + kPageBytes - 1;
        p.tables.unmap(w.address);
        for (const auto &[va, pa] : w.heaps) p.tables.unmap(va), pages.push_back(pa), last = std::max(last, va + kPageBytes - 1);
        if (p.open && !r.hw.removed(p.place, first, last)) return restart = true, false;
        r.m.give_back(pages.data(), pages.size());
        w = {};
        return true;
    }
    void ended(Work &w, bool good) {
        for (uint32_t i = 0; good && i < w.tasks; ++i)
            if (const uint32_t n = r.m.cpu_read<uint32_t>(w.page + 4096 + i * 4); n != 1) die("task %u of %u ran %u times", i, w.tasks, n);
        n.chains += good, w.on = false;
        if (restart || !gone(w)) later.push_back(&w);
    }
    void start() {
        r.m.silent_commands = 0, r.hw.mask_all();
        if (!c.pick(4)) r.m.silent_resets[1] = 1;
        r.start(), ++n.restarts;
        for (auto &p : program) p->open = false;
        restart = false;
        for (Work *&w : on)
            if (w) ended(*w, false), w = nullptr; /* nobody knows how far it got */
        for (Work *w : std::exchange(later, {})) MUST(gone(*w));
    }
    void collect(uint32_t s) {
        const Ended e = r.hw.collect(s);
        if (!e.ended) return;
        MUST(on[s]);
        Work &w = *std::exchange(on[s], nullptr);
        if (e.status == status::kBusFault) restart = true;
        if (e.status == status::kStopped) {
            MUST(w.asked);
            if (e.tail) w.head = e.tail;
            w.on = w.asked = w.hard = false, w.stopped = true, ++n.stopped;
        } else if (e.status == status::kDone) ended(w, true);
        else {
            if (!w.bad && !w.hard) die("a good chain ends with %#x", e.status);
            ended(w, false);
        }
    }
    void stop(uint32_t s, bool hard) {
        Work &w = *on[s];
        if (r.hw.stop(s, hard) == Stop::TakenBack) w.on = w.asked = w.hard = false, on[s] = nullptr, ++n.taken;
        else w.asked = true, w.hard |= hard;
    }
    bool runs(uint32_t s, uint32_t i) const { return on[s] && on[s]->program == i; }
    void close(uint32_t i) { /* with its chains */
        Program &p = *program[i];
        for (uint32_t s = 0; s < 2; ++s)
            if (runs(s, i)) stop(s, true);
        if (p.open && !r.hw.close(p.place)) { restart = true; return; }
        p.open = false;
        for (uint32_t s = 0; s < 2; ++s)
            for (uint32_t k = 0; runs(s, i); ++k) {
                collect(s);
                if (k == 1000) { restart = true; return; }
                r.os.delay(1);
            }
    }
    void fault(uint32_t i) {
        Program &p = *program[i];
        if (!(r.hw.faults() & 0x10001u << p.place)) return;
        const Fault f = r.hw.fault(p.place);
        Work *w = nullptr;
        for (uint32_t s = 0; s < 2; ++s)
            if (runs(s, i) && f.address >= on[s]->heap && f.address < on[s]->heap + uint64_t{on[s]->tasks} * kPageBytes) w = on[s];
        if (w && f.translation()) {
            const uint64_t page = f.address & ~uint64_t{kPageBytes - 1};
            if (!r.m.look_up(p.tables.root(), page)) {
                const uint64_t pa = r.m.take_page(Use::Data, false, p.tables.root()).pa;
                p.tables.map(page, pa), w->heaps.push_back({page, pa}), ++n.grown;
            }
            if (!r.hw.repaired(p.place, page, page + kPageBytes - 1)) restart = true;
        } else if (runs(0, i) || runs(1, i)) ++n.killed, close(i);
        else r.hw.clear_fault(p.place); /* of one that has ended */
    }
    void make(Work &w) {
        w.there = true, w.program = c.pick(3), w.tasks = 1 + c.pick(12), w.head = w.address = next, w.heap = next + 2 * kPageBytes;
        next = w.heap + (w.tasks + 1 + c.pick(200)) * kPageBytes;
        Program &p = *program[w.program];
        w.page = r.m.take_page(Use::Data, false, p.tables.root()).pa, p.tables.map(w.address, w.page);
        static constexpr uint32_t kBad[] = {0x40, 0x48, 0x58, status::kOutOfMemory};
        Script t = script(0, 0, 0, c.pick(2) ? w.heap : 0, c.pick(w.tasks));
        t.tasks = w.tasks, t.us = 1 + c.pick(20), t.count = w.address + 4096;
        switch (c.pick(20)) {
        case 0: t.end = kBad[c.pick(4)], w.bad = true; break;
        case 1: t.read = 64, w.bad = true; break;
        case 2: t.flags = Script::Endless, w.bad = true; break;
        case 3: t.flags = Script::Bus, w.bad = true; break;
        case 4: t.flags = Script::Deaf, w.bad = true; break;
        default: break;
        }
        const Job j = script_job(t);
        r.m.cpu_write(w.page, &j, sizeof(j));
        if (p.open && !r.hw.added(p.place, w.address, w.address + kPageBytes - 1)) restart = true; /* the GPU may know the tables without it */
    }
    void begin(Work &w, uint32_t s) {
        if (on[s] || w.on || std::count(later.begin(), later.end(), &w)) return;
        if (!w.there) make(w);
        Program &p = *program[w.program];
        if (!restart && !p.open) restart = !(p.open = r.hw.open(p.place, p.tables.root()));
        if (restart) return;
        MUST(r.hw.begin(s, p.place, w.head));
        n.resumed += std::exchange(w.stopped, false), on[s] = &w, w.on = true;
    }

  public:
    Numbers n{};
    Random(uint64_t seed, uint32_t steps) : c(seed) {
        for (uint32_t i = 0; i < 3; ++i) program.push_back(std::make_unique<Program>(r.m, 2 + i)), r.m.mark(program[i]->tables.root(), program[i]->tables.root());
        for (uint32_t step = 0; step < steps; ++step) {
            if (restart) start();
            collect(0), collect(1); /* jobs before faults */
            for (uint32_t i = 0; i < 3 && !restart; ++i) fault(i);
            if (restart) continue;
            const uint32_t s = c.pick(2);
            switch (c.pick(8)) {
            case 0: case 1: case 2: begin(work[c.pick(4)], s); break;
            case 3: case 4: if (on[s] && !on[s]->asked) stop(s, false); break;
            case 5: if (!c.pick(6)) close(c.pick(3)); break;
            case 6:
                if (!c.pick(40)) restart = true;
                else if (!c.pick(40)) r.m.loud_commands = c.pick(4), r.m.silent_commands = 1;
                break;
            default: r.os.delay(c.pick(40));
            }
            if (on[s] && on[s]->bad && !c.pick(30)) { /* what does not end by itself */
                if (on[s]->hard) restart = true;
                else stop(s, true);
            }
        }
        r.m.silent_commands = 0;
        start();
        for (Work &w : work)
            if (w.there) MUST(gone(w));
        for (auto &p : program) p->tables.destroy();
        MUST(r.hw.stop() && r.os.power(false));
    }
};

int main(int argc, char **argv) {
    const std::string how = argc > 1 ? argv[1] : "";
    const bool brief = how == "short";
    if (!how.empty() && !brief) {
        Random(std::strtoull(argv[1], nullptr, 10), 1000);
        check(true, "one random run");
        return 0;
    }
    the_model(), regions(), starts(), chains(), held_up(), answers(), endless(), pages_go(), left_over(), two_places();
    all_ok(stops(false, 0, 1, 2), "a soft stop right after the start");
    all_ok(stops(false, brief ? 2 : 10, 1, 2), "a soft stop in a job");
    all_ok(stops(false, brief ? 1 : 6, 2, 2), "a soft stop between two jobs");
    all_ok(stops(true, brief ? 2 : 10, 1, 2), "a hard stop");
    all_ok(both_slots(), "both slots, one is stopped");
    all_ok(growth(1, 2), "new pages for one chain");
    all_ok(growth(2, 1), "new pages for two chains in one space");
    all_ok(growth(2, 2), "two pages each for two chains in one space");
    all_ok(goes(false), "a program goes while its chain runs");
    all_ok(goes(true), "a program goes while its chain waits for a page");
    Numbers all{};
    const uint32_t seeds = brief ? 100 : 1000;
    for (uint32_t seed = 1; seed <= seeds; ++seed) {
        const Numbers n = Random(seed, brief ? 500 : 1000).n;
        for (uint32_t i = 0; i < sizeof(n) / 8; ++i) reinterpret_cast<uint64_t *>(&all)[i] += reinterpret_cast<const uint64_t *>(&n)[i];
    }
    MUST(all.chains && all.stopped && all.resumed && all.taken && all.grown && all.killed && all.restarts);
    std::printf("ok   %u seeds: %llu chains done, %llu stopped, %llu went on, %llu taken back, %llu pages came, %llu killed for a fault, %llu starts\n", seeds, (unsigned long long)all.chains,
                (unsigned long long)all.stopped, (unsigned long long)all.resumed, (unsigned long long)all.taken, (unsigned long long)all.grown, (unsigned long long)all.killed,
                (unsigned long long)all.restarts);
    std::printf("%u checks ok\n", g_checks + 1);
}
