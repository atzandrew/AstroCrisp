// SPDX-License-Identifier: MIT
/* gpu_hw.hpp and gpu_jobs.hpp against a model of the registers, on the computer:
 *   clang++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -I ../../ProjectMalum/drivers/experimental/mali-g610 gpu_test.cpp */
#include "gpu_jobs.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

using namespace astro::gpu;
constexpr uint64_t kBase = 0x1'8000'0000ull;
alignas(4096) static uint8_t g_ram[104 * 4096];

struct Model {
    std::map<uint32_t, uint32_t> reg{{0x0, 0x90930000u}, {0x14, 0x2830u}, {0x18, 0xffu}, {0x100, kCores}, {0x120, 1u}};
    bool hang = false, no_reset = false, no_soft = false, stall = false, powered = true, listens = true, sticks = false, half = false;
    uint32_t resets[2] = {}; /* soft, hard */
    uint32_t dark = 0; /* accesses without power: on the Astro, the end */
    uint32_t waits = ~0u; /* the slot whose job waits for a page */
    uint32_t unseen = 0;  /* so many looks do not see yet that a job has ended */
    bool leftover = false; /* a fault stays although its job goes on */
    uint32_t stale = 0;   /* so many times it does not see a page that is there */
    uint64_t *at(uint64_t pa) { return pa >= kBase && pa < kBase + sizeof g_ram ? reinterpret_cast<uint64_t *>(g_ram + (pa - kBase)) : nullptr; }
    uint64_t *walk(uint32_t as, uint64_t va, bool write) {
        uint64_t table = reg[0x2400 + as * 64] | uint64_t{reg[0x2404 + as * 64]} << 32;
        for (int shift = 39; shift >= 12; shift -= 9) {
            uint64_t *t = at(table);
            if (!t) return nullptr;
            const uint64_t e = t[(va >> shift) & 511];
            if ((e & 3) != 3 || (shift == 12 && write && (e & 1u << 7))) return nullptr;
            table = e & 0xfffffffff000ull;
        }
        return at(table + (va & 4095));
    }
    uint32_t rd32(uint32_t r) { dark += !powered; if (r == 0x1000 && unseen) return --unseen, 0u; return reg[r]; }
    /* Without power everything is forgotten, but not what it is */
    bool power(bool on) {
        if (!on && (reg[0x140] || reg[0x150] || reg[0x160] || listens)) std::abort();
        if (on && sticks) return false;
        if (on != powered) reg = {{0x0, reg[0x0]}, {0x14, reg[0x14]}, {0x18, reg[0x18]}, {0x100, reg[0x100]}, {0x120, reg[0x120]}};
        powered = on;
        return true;
    }
    void wr32(uint32_t r, uint32_t v) {
        dark += !powered;
        for (uint32_t off : {0x1c0u, 0x1d0u, 0x1e0u})
            if (r == off) { if (off == 0x1e0 && (reg[0x140] || reg[0x150])) std::abort(); if (!half || off != 0x1e0) reg[r - 0x80] &= ~v; return; }
        if (r == 0x24 || r == 0x1004 || r == 0x2004) { reg[r - 4] &= ~v; return; }
        reg[r] = v;
        for (uint32_t as = 0; as < 8; ++as) /* a flush of the tables makes the access again */
            if (r == 0x2418 + as * 64 && v == 4u && waits < 3u && (reg[slot(waits, 0x58)] & 15u) == as) { const uint32_t n = waits; waits = ~0u; execute(n); }
        if (r == 0x30) resets[v == 2u]++;
        if (r == 0x30 && (v == 2u || (v == 1u && !no_soft))) { reg[0xf00] = reg[0xf04] = 0u; reg[0x140] = reg[0x150] = reg[0x160] = reg[0x1000] = reg[0x2000] = 0u; for (uint32_t as = 0; as < 8; ++as) reg[0x2400 + as * 64] = 0u; if (!no_reset) reg[0x20] |= kResetDone; }
        if (r == 0x1a0) reg[0x160] |= v;
        if ((r == 0x180 || r == 0x190) && reg[0x160]) reg[r - 0x40] |= v; /* only with the L2 on */
        for (uint32_t n = 0; n < 3; ++n)
            if (r == slot(n, 0x60) && v == kStart) execute(n);
    }
    void execute(uint32_t n) {
        reg[slot(n, 0x60)] = 0u;
        if (hang) return;
        const uint32_t as = reg[slot(n, 0x58)] & 15u;
        const uint64_t head = reg[slot(n, 0x40)] | uint64_t{reg[slot(n, 0x44)]} << 32;
        auto *job = reinterpret_cast<uint32_t *>(walk(as, head, false));
        uint64_t *to = job && (job[4] >> 1 & 127u) == 2u && job[10] == 7u ? walk(as, job[8] | uint64_t{job[9]} << 32, true) : nullptr;
        if (to) *to = job[12] | uint64_t{job[13]} << 32;
        const bool blind = stale && stale--;
        if (blind && to) *to = 0;
        if (job) job[0] = to && !blind ? kDone : 0xc3u;
        if (stall && (!to || blind)) { /* as the real one: it waits for the page */
            reg[0x2000] |= 1u << as, reg[0x241c + as * 64] = 0x3c3u, reg[0x2420 + as * 64] = job ? job[8] : uint32_t(head), reg[0x2424 + as * 64] = job ? job[9] : uint32_t(head >> 32), waits = n;
            return;
        }
        if (leftover) reg[0x2000] |= 1u << as;
        reg[0x1000] |= to ? 1u << n : 1u << (n + 16);
    }
};

struct Os {
    Model *model = nullptr;
    void (*unlocked)() = nullptr; /* once, after the lock for the spaces is free: what another thread does then */
    bool power(bool on) { if (!jobs || !spaces) std::abort(); return model->power(on); }
    void listen(bool on) { if (on && !model->powered) std::abort(); model->listens = on; }
    int jobs = 0, spaces = 0, grown = 0;
    uint32_t looks = 0; /* one takes a microsecond */
    uint64_t time = 0, slow = 0, late = 0; /* how long getting memory takes, and a job computes before it needs some */
    bool endless = false; /* there is always more, and the job always needs it */
    malum::g610::Tables *tables = nullptr; /* whose tiler memory from 4 GB on may grow, 16 KB at a time, */
    uint64_t next = 0;                      /* and what it gets */
    uint32_t there = 0;
    More grow(uintptr_t owner, uint64_t va) {
        if (jobs != 1 || spaces) std::abort();
        time += slow;
        if (endless) return ++grown, More::New;
        if (owner != 1 || !tables || va < 1ull << 32 || va >= (1ull << 32) + 2 * 16384) return More::No;
        const uint32_t piece = 1u << ((va >> 14) & 1);
        if (there & piece) return More::There;
        if (!next || !tables->map(va & ~16383ull, next, 16384, true, false, false)) return More::No;
        ++grown, there |= piece, next = 0;
        return More::New;
    }
    static void delay(unsigned) {}
    uint64_t now() const { return time; }
    void lock_jobs() { if (jobs++ || spaces) std::abort(); }
    void unlock_jobs() { --jobs; }
    void lock_spaces() { if (spaces++) std::abort(); }
    void unlock_spaces() { --spaces; if (auto *const what = unlocked; what && !jobs) unlocked = nullptr, what(); }
    template <class Done> void until(uint32_t limit, Done done) { if (jobs != 1 || spaces) std::abort(); if (late > limit) { time += limit; return; } time += late; for (uint32_t i = uint32_t(late); i < limit && ++looks && !done(); ++i) ++time; }
};

static void check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) std::exit(1);
}

int main() {
    const auto delay = [](unsigned) {};
    Model m;
    Features f{};
    check(astro::gpu::start(m, f, delay) == Result::Ok && m.resets[0] == 1 && !m.resets[1], "starts, with a soft reset only");
    check(m.reg[kShaderConfig] == kVarAlgorithm, "and with the setting for its errata");
    m.no_soft = true;
    check(astro::gpu::start(m, f, delay) == Result::Ok && m.resets[1] == 1 && m.reg[kShaderConfig] == kVarAlgorithm, "a soft reset without an answer: a hard one, and the same settings");
    m.no_soft = false;
    static malum::g610::Tables tables(reinterpret_cast<uint64_t *>(g_ram), kBase, 16, 40);
    check(tables.map(0x100000, kBase + 32 * 4096, 4096, true, false, true) && tables.map(0x200000, kBase + 33 * 4096, 4096, false, false, true), "maps");
    malum::g610::AddressSpaces spaces(m, f, delay);
    check(spaces.install(1, tables.root()), "address space");
    auto *job = reinterpret_cast<uint32_t *>(g_ram + 32 * 4096);
    auto *result = reinterpret_cast<uint64_t *>(g_ram + 32 * 4096 + 256);
    write_value_job(job, 0x100100, 0x4153'5452'4f43'5249ull);
    check(run(m, kComputeSlot, 1, 0x100000, 1000, delay) == Result::Ok && *result == 0x4153'5452'4f43'5249ull && job[0] == kDone, "job writes");
    write_value_job(job, 0x200000, 1);
    check(run(m, kComputeSlot, 1, 0x100000, 1000, delay) == Result::Failed, "a page that is read only is refused");
    write_value_job(job, 0x300000, 1);
    check(run(m, kComputeSlot, 1, 0x100000, 1000, delay) == Result::Failed, "so is one that is not there");
    m.hang = true;
    check(run(m, kComputeSlot, 1, 0x100000, 1000, delay) == Result::TimedOut && m.reg[slot(1, 0x20)] == kHardStop, "a hang ends");
    m.hang = false;

    /* Ten programs, each with its own tables, where the same address is another page */
    constexpr unsigned kOwners = 10;
    Os os;
    os.model = &m;
    Jobs<Model, Os> jobs(m, f, os);
    static malum::g610::Tables own[kOwners];
    bool good = astro::gpu::start(m, f, delay) == Result::Ok;
    const auto page = [](unsigned i) { return g_ram + (52 + i) * 4096; };
    const auto send = [&](unsigned i, uint64_t to, uint64_t value) {
        write_value_job(reinterpret_cast<uint32_t *>(page(i)), to, value);
        return jobs.run(i + 1, own[i].root(), i & 1, 0x100000, 1000);
    };
    const auto wrote = [&](unsigned i, uint64_t value) { return *reinterpret_cast<uint64_t *>(page(i) + 256) == value; };
    for (unsigned i = 0; i < kOwners; ++i) { /* four pages of tables each is what one mapping needs */
        own[i].init(reinterpret_cast<uint64_t *>(g_ram + (64 + 4 * i) * 4096), kBase + (64 + 4 * i) * 4096, 4, 40);
        good &= own[i].map(0x100000, kBase + (52 + i) * 4096, 4096, true, false, true);
    }
    for (unsigned round = 1; round < 4; ++round)
        for (unsigned i = 0; i < kOwners; ++i) good &= send(i, 0x100100, round * 100 + i) == Result::Ok && wrote(i, round * 100 + i);
    check(good && !jobs.restarts, "ten programs in seven address spaces, each writes to its own page");
    m.stall = true;
    check(send(3, 0x300000, 1) == Result::Failed && jobs.restarts == 1, "a job that waits for a missing page is ended");
    check(send(4, 0x100100, 7) == Result::Ok && wrote(4, 7) && send(3, 0x100100, 8) == Result::Ok && wrote(3, 8), "after that, jobs run again, also of the same program");
    const uint32_t calm = jobs.restarts;
    m.leftover = true, m.unseen = 1;
    check(send(4, 0x100100, 21) == Result::Ok && wrote(4, 21) && jobs.restarts == calm, "a job that ends right after a look, with an old fault left: it is done, and no restart");
    m.leftover = false;
    check(!m.reg[0x2000], "and the fault does not stay for the next one");
    /* The tiler's memory. A program of its own tables, which need more pages */
    static uint8_t *const big = g_ram + 34 * 4096;
    malum::g610::Tables more(reinterpret_cast<uint64_t *>(big), kBase + 34 * 4096, 10, 40);
    os.tables = &more, os.next = kBase + 48 * 4096;
    const auto grow = [&](uint64_t to, uint64_t value) {
        write_value_job(reinterpret_cast<uint32_t *>(page(0)), to, value);
        return jobs.run(1, more.root(), 1, 0x100000, 1000);
    };
    check(more.map(0x100000, kBase + 52 * 4096, 4096, true, false, true) && jobs.leave(1), "a program with tiler memory");
    const uint32_t before = jobs.restarts;
    check(grow((1ull << 32) + 0x1008, 77) == Result::Ok && *reinterpret_cast<uint64_t *>(g_ram + 49 * 4096 + 8) == 77 && os.grown == 1 && jobs.grown == 1, "it gets a missing piece, and the job goes on");
    check(grow((1ull << 32) + 0x2000, 78) == Result::Ok && os.grown == 1, "which is there for the next one");
    m.stale = 3, os.looks = 0;
    check(grow((1ull << 32) + 0x3000, 84) == Result::Ok && *reinterpret_cast<uint64_t *>(g_ram + 51 * 4096) == 84 && os.looks == 4 && jobs.grown == 1, "a page that is there but was not seen: once more, and no waiting after the end");
    check(jobs.restarts == before && grow((1ull << 32) + 0x4000, 79) == Result::Failed && jobs.restarts == before + 1, "with no memory left, the job fails");
    check(grow((1ull << 32) + 0x9000, 80) == Result::Failed && grow(0x300000, 81) == Result::Failed && send(4, 1ull << 32, 82) == Result::Failed, "past its end, below it and for another program it fails, too");
    m.stale = ~0u, os.looks = 0;
    check(grow((1ull << 32) + 0x3000, 85) == Result::TimedOut && os.looks == 1000, "one that is never seen: the job's limit ends it");
    m.stale = 0;
    os.endless = true, os.late = 300, os.slow = 5000, os.grown = 0;
    const uint64_t begun = os.time;
    check(grow(0x300000, 86) == Result::TimedOut && os.grown == 3 && os.time - begun - 3 * os.slow == 1000, "pieces do not begin the limit again, and getting them does not count");
    os.endless = false, os.late = os.slow = 0;
    const uint32_t restarts = jobs.restarts;
    check(send(4, 0x100100, 83) == Result::Ok && wrote(4, 83), "and others go on");
    m.hang = true;
    check(send(5, 0x100100, 1) == Result::TimedOut && jobs.restarts == restarts + 1, "a job without end is ended");
    m.hang = false;
    check(send(6, 0x100100, 9) == Result::Ok && wrote(6, 9), "and so do they after that");
    own[6].remove(0x100000, 4096);
    check(jobs.forget_pages(7) && send(6, 0x100100, 10) != Result::Ok, "a page that was taken away is out of reach");
    check(send(2, 0x100100, 11) == Result::Ok && jobs.leave(3), "a program leaves");
    good = true;
    for (uint32_t as = 1; as < 8; ++as) good &= m.reg[0x2400 + as * 64] != uint32_t(own[2].root());
    check(good, "and its tables are nowhere in the GPU");
    m.no_reset = true, m.hang = true;
    check(send(1, 0x100100, 1) == Result::TimedOut && send(0, 0x100100, 1) == Result::Busy, "a GPU that does not come back gets no jobs");
    m.no_reset = m.hang = false;
    check(send(0, 0x100100, 12) == Result::Ok && wrote(0, 12), "until it does");
    /* Without power in between */
    const uint32_t failures = jobs.restarts;
    check(!jobs.rest([] { return false; }) && m.powered && m.listens, "no rest when a job is on its way");
    check(jobs.rest([] { return true; }) && !m.powered && !m.listens && jobs.rests == 1 && jobs.rest([] { return false; }), "a rest takes its power away, and it stays away");
    jobs.changed(1);
    check(jobs.forget_pages(1) && jobs.leave(2) && !m.dark, "without power nobody reads a register: pages go, programs leave");
    check(send(0, 0x100100, 13) == Result::Ok && wrote(0, 13) && send(4, 0x100100, 14) == Result::Ok && wrote(4, 14) && m.listens && jobs.wakes == 1 && jobs.restarts == failures && !m.dark, "the next job brings it back, which is no failure");
    static auto *const all = &jobs;
    m.stall = false, m.hang = true; /* a program that leaves while the GPU does not answer, and a rest just before it gets the lock */
    for (uint32_t as = 1; as < 8; ++as) m.reg[0x2428 + 64 * as] = 1u;
    os.unlocked = [] { check(all->rest([] { return true; }), "a rest between the two halves of leave()"); };
    check(jobs.leave(5) && !m.dark && jobs.restarts == failures, "then it reaches nothing any more");
    m.hang = false, m.stall = true;
    m.sticks = true;
    check(send(0, 0x100100, 15) == Result::Busy && send(0, 0x100100, 15) == Result::Busy && !m.dark && jobs.wakes == 1, "a power that does not come: no job, and no register is read");
    m.sticks = false;
    check(send(0, 0x100100, 16) == Result::Ok && wrote(0, 16) && !m.dark, "until it does");
    m.half = true;
    check(!jobs.rest([] { return true; }) && m.powered && m.listens, "an L2 that does not go off: no rest");
    m.half = false;
    for (uint32_t as = 1; as < 8; ++as) m.reg[0x2418 + 64 * as] = 99u;
    good = jobs.forget_pages(1);
    for (uint32_t as = 1; as < 8; ++as) good &= m.reg[0x2418 + 64 * as] == 99u;
    check(good && send(0, 0x100100, 17) == Result::Ok && wrote(0, 17) && jobs.restarts == failures + 1, "and it is not asked about pages before the next job starts it again");
    m.no_reset = true, m.hang = true;
    check(send(1, 0x100100, 1) == Result::TimedOut && !jobs.rest([] { return true; }) && m.powered, "a broken GPU does not rest: the next job starts it again");
    m.hang = false;
    check(astro::gpu::start(m, f, delay) == Result::NoReset, "no reset is noticed");
    m.no_reset = false;
    m.reg[0] = 0xa8670000u;
    check(astro::gpu::start(m, f, delay) == Result::WrongGpu, "another GPU is refused");
}
