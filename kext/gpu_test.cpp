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
    bool hang = false, no_reset = false, stall = false;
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
    uint32_t rd32(uint32_t r) { return reg[r]; }
    void wr32(uint32_t r, uint32_t v) {
        if (r == 0x24 || r == 0x1004 || r == 0x2004) { reg[r - 4] &= ~v; return; }
        reg[r] = v;
        if (r == 0x30 && v == 1u) { reg[0x140] = reg[0x150] = reg[0x160] = reg[0x1000] = reg[0x2000] = 0u; for (uint32_t as = 0; as < 8; ++as) reg[0x2400 + as * 64] = 0u; if (!no_reset) reg[0x20] |= kResetDone; }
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
        if (job) job[0] = to ? kDone : 0xc3u;
        if (stall && !to) { reg[0x2000] |= 1u << as; return; } /* as the real one: it waits for the page */
        reg[0x1000] |= to ? 1u << n : 1u << (n + 16);
    }
};

struct Os {
    int jobs = 0, spaces = 0;
    static void delay(unsigned) {}
    void lock_jobs() { if (jobs++ || spaces) std::abort(); }
    void unlock_jobs() { --jobs; }
    void lock_spaces() { if (spaces++) std::abort(); }
    void unlock_spaces() { --spaces; }
    template <class Done> void until(uint32_t, Done done) { if (jobs != 1 || spaces) std::abort(); for (int i = 0; i < 3 && !done(); ++i) {} }
};

static void check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) std::exit(1);
}

int main() {
    const auto delay = [](unsigned) {};
    Model m;
    Features f{};
    check(astro::gpu::start(m, f, delay) == Result::Ok, "starts");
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
    m.hang = true;
    check(send(5, 0x100100, 1) == Result::TimedOut && jobs.restarts == 2, "a job without end is ended");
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
    m.no_reset = true;
    check(astro::gpu::start(m, f, delay) == Result::NoReset, "no reset is noticed");
    m.reg[0] = 0xa8670000u;
    check(astro::gpu::start(m, f, delay) == Result::WrongGpu, "another GPU is refused");
}
