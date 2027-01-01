// SPDX-License-Identifier: MIT
/* A Mali-G57 for the tests: registers, time, RAM with the CPU's caches, page walk, two job slots, address spaces, interrupts, resets and power.
 *
 * It is strict. What the hardware would punish some day (a register without power, a page that was given back and can still be reached, a start in a
 * closed space, old translations, bytes that are still in a cache) ends the test at once, with the last events and the seed.
 *
 * Time only passes when somebody asks for it: delay and sleep (test_os.hpp), and a little with each register. Who comes first is up to a Chooser: by a
 * seed, or all orders one after the other.
 *
 * Jobs: a Write Value job does what it says. A Null job has a Script in its bytes 32 to 127, and a fragment job reads what it points to. Chains lie in
 * the program's memory and are found through its tables, as in the GPU.
 *
 * Where no source says what the hardware does, it does the worst that is possible: see "Not known". */
#pragma once
#include "../g57_hw.hpp"
#include "../g57_types.hpp"
#include <algorithm>
#include <array>
#include <bitset>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

namespace g57test {
using namespace astro::g57;

/* ---- The end of a test, and what has happened before ---- */

struct Trace {
    struct Event { uint64_t time; const char *what; uint64_t a, b, c; };
    std::array<Event, 64> event{};
    uint64_t count = 0;
    void operator()(uint64_t time, const char *what, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0) { event[count++ % event.size()] = {time, what, a, b, c}; }
    void print() const {
        for (uint64_t i = count > event.size() ? count - event.size() : 0; i < count; ++i) {
            const Event &e = event[i % event.size()];
            std::fprintf(stderr, "  %10llu  ", (unsigned long long)e.time);
            std::fprintf(stderr, e.what, (unsigned long long)e.a, (unsigned long long)e.b, (unsigned long long)e.c);
            std::fputc('\n', stderr);
        }
    }
};
inline Trace *g_trace;              /* of the model that lives */
inline std::string g_repeat;        /* how to run this again */

[[noreturn, gnu::format(printf, 1, 2)]] inline void die(const char *format, ...) {
    std::fflush(stdout);
    if (g_trace) g_trace->print();
    std::fprintf(stderr, "FAIL: ");
    va_list v;
    va_start(v, format), std::vfprintf(stderr, format, v), va_end(v);
    std::fprintf(stderr, "%s%s\n", g_repeat.empty() ? "" : "\n  again with: ", g_repeat.c_str());
    std::fflush(stderr);
    std::_Exit(1);
}
#define MUST(x) ((x) ? void(0) : ::g57test::die("%s:%d: %s", __FILE__, __LINE__, #x))
inline uint32_t g_checks;
inline void check(bool good, const char *what) {
    if (!good) die("%s", what);
    ++g_checks, std::printf("ok   %s\n", what), std::fflush(stdout);
}
/* Whether `test` ends with a message that has `text` in it. In a process of its own */
template <class Test> bool dies(const char *text, Test test) {
    int pipes[2];
    if (pipe(pipes)) return false;
    std::fflush(stdout), std::fflush(stderr);
    const pid_t child = fork();
    if (!child) {
        dup2(pipes[1], 2), close(pipes[0]), close(pipes[1]);
        test();
        std::_Exit(0);
    }
    close(pipes[1]);
    std::string said;
    char part[4096];
    for (ssize_t n; (n = read(pipes[0], part, sizeof(part))) > 0;) said.append(part, size_t(n));
    close(pipes[0]);
    int how = 0;
    waitpid(child, &how, 0);
    if (WIFEXITED(how) && WEXITSTATUS(how) == 1 && said.find(text) != std::string::npos) return true;
    std::fprintf(stderr, "expected an end with \"%s\", got status %x and:\n%s\n", text, unsigned(how), said.c_str());
    return false;
}

/* ---- Who comes first ---- */

class Chooser {
    std::mt19937_64 random_;
    std::vector<std::pair<uint32_t, uint32_t>> path_;
    size_t at_ = 0;

  public:
    const bool all; /* all orders, with next() between them. Otherwise by the seed */
    explicit Chooser(uint64_t seed) : random_(seed), all(false) { g_repeat = "seed " + std::to_string(seed); }
    Chooser() : all(true) { g_repeat.clear(); }
    /* 0 to n - 1. Part of the order */
    uint32_t pick(uint32_t n) {
        if (n < 2u) return 0u;
        if (!all) return uint32_t(random_() % n);
        if (at_ == path_.size()) path_.push_back({0u, n});
        if (path_[at_].second != n) die("the test does not repeat itself: choice %zu has %u ways and had %u", at_, n, path_[at_].second);
        return path_[at_++].first;
    }
    /* Of no importance for the order: the smallest in `all` */
    uint32_t some(uint32_t n) { return all || n < 2u ? 0u : uint32_t(random_() % n); }
    uint64_t number() { return all ? 0u : random_(); }
    /* The next order, for a model that begins anew. False: that were all */
    bool next() {
        path_.resize(at_), at_ = 0;
        while (!path_.empty() && ++path_.back().first == path_.back().second) path_.pop_back();
        return !path_.empty();
    }
};

/* ---- RAM, and the two caches that do not see each other ---- */

inline constexpr uint32_t kLine = 64, kPageBytes = G57_PAGE, kPageLines = kPageBytes / kLine;

struct Copy {
    std::bitset<kPageLines> there, dirty, old; /* `old`: memory has changed since, and this has not */
    uint8_t bytes[kPageBytes];
};
enum class Use : uint8_t { Data, Table };
struct Page {
    uint64_t pa = 0, owner = 0; /* `owner`: 0, or the mark of the program whose spaces alone may reach it (Model::mark) */
    Use use = Use::Data;
    bool cached = false;        /* by the CPU */
    uint8_t *ram = nullptr;     /* null: all zeros */
    std::unique_ptr<Copy> cpu, gpu;
    void *backing = nullptr;    /* what a table page has to come back with */
    Page() = default;
    Page(const Page &) = delete;
    ~Page() { std::free(ram); }
    uint8_t *memory() {
        if (!ram) {
            ram = static_cast<uint8_t *>(std::aligned_alloc(kPageBytes, kPageBytes));
            std::memset(ram, use == Use::Table ? 0xa5 : 0, kPageBytes); /* a table page is as its last owner left it */
        }
        return ram;
    }
};

/* ---- Jobs ---- */

struct Script {
    enum : uint32_t {
        Endless = 1,   /* the task `at` never ends by itself. A hard stop ends it */
        Deaf = 2,      /* and no stop does. Only a reset */
        Expect = 4,    /* what it reads has to be `value` + number of the task, or the test ends */
        Copies = 8,    /* it writes what it has read */
        Bus = 16,      /* the access of task `at` ends with a fault of the bus */
        Execute = 32,  /* it reads in order to execute */
    };
    uint32_t tasks = 1, us = 5, end = 0, at = 0; /* `end`: the job ends with this status in task `at` */
    uint32_t flags = 0, step = kLine;
    uint64_t count = 0;                          /* 32 bits for each task, which adds 1 */
    uint64_t read = 0, write = 0, heap = 0;      /* 64 bytes at `step` times the task's number. Each 32 bits of a write are `value` + the number */
    uint32_t value = 0, heap_step = kPageBytes;
    uint32_t words[2]{};
};
static_assert(sizeof(Script) == 72);
inline constexpr uint32_t kNullJob = 1, kValueJob = 2, kFragmentJob = 9, kJobBytes = 128;
using Job = std::array<uint32_t, kJobBytes / 4>;

inline Job job_header(uint32_t type, uint64_t next) {
    Job w{};
    w[4] = type << 1 | 1u << 16, w[6] = uint32_t(next), w[7] = uint32_t(next >> 32);
    return w;
}
inline Job script_job(const Script &s, uint64_t next = 0) {
    Job w = job_header(kNullJob, next);
    std::memcpy(&w[8], &s, sizeof(s));
    return w;
}
inline Job value_job(uint64_t to, uint64_t value, uint64_t next = 0) {
    Job w = job_header(kValueJob, next);
    w[8] = uint32_t(to), w[9] = uint32_t(to >> 32), w[10] = 7u /* 64 bits */, w[12] = uint32_t(value), w[13] = uint32_t(value >> 32);
    return w;
}

/* ---- The GPU ---- */

inline constexpr uint64_t kNever = ~0ull;

class Model {
  public:
    struct Counts { uint64_t accesses, chains, done, stopped, terminated, failed, bus_ends, stops_soft, stops_hard, stops_late, resets, faults, lost_faults, commands; };
    Chooser &choose;
    Trace trace;
    uint64_t now = 1'000'000;
    Counts counts{};

    /* ---- What a test may ask for ---- */
    uint32_t silent_resets[3]{};     /* [1] soft, [2] hard: so many get no answer */
    uint32_t silent_commands = 0;    /* commands to an address space that never end, after `loud_commands` that do */
    uint32_t loud_commands = 0;
    bool silent_clean = false, silent_power = false;
    bool racing = false;             /* with all orders: before each register access, the slots may go on */
    uint32_t ahead_us = 50;          /* with a seed: what is due within this time may come before a register access */
    uint64_t pa_bits = 40;
    /* A read at `va` has faulted, and its chain is gone. Nothing waits for it. With ThreadOs: only before the threads begin, or from a hook */
    void late_fault(uint32_t space, uint64_t va) {
        Place &s = place_[space];
        MUST(s.open && !(raw_[2] & 0x10001u << space));
        ++counts.faults, trace(now, "space %llu: a fault at %#llx is left over", space, va);
        s.fault_status = 0xc4u | 2u << 8, s.fault_address = va, raw_[2] |= 1u << space;
    }

  private:
    enum Unit : uint32_t { kSlot0, kSlot1, kSpace0, kReset = kSpace0 + kSpaces, kClean, kPower0, kPower1, kPower2, kUnits };
    uint64_t due_[kUnits];
    std::unordered_map<uint64_t, std::unique_ptr<Page>> pages_;
    std::vector<uint64_t> gone_;        /* places that were given back, for the next that needs one */
    std::set<Page *> l2_;               /* pages with something in the L2 */
    std::map<uint64_t, uint64_t> mark_; /* root, owner */

    bool dark_ = true, resetting_ = false, mute_ = false /* the GPU has left something without an answer. Then cutting the power in any state is right */, must_reset_ = false, cleaned_ = false;
    uint32_t raw_[3]{}, mask_[3]{}, state_ = 0, job_config_ = 0, core_config_ = 0, coherency_ = 0;
    uint64_t since_reset_ = 0;          /* chains */
    struct Part { uint32_t there, ready, changing, want; } part_[3] = {{kFourCores, 0, 0, 0}, {1, 0, 0, 0}, {1, 0, 0, 0}};

    struct Lines { int level; uint64_t at; bool operator<(const Lines &o) const { return level != o.level ? level < o.level : at < o.at; } };
    struct Place {
        uint64_t root_next, attributes_next, format_next, lock;
        uint64_t root;
        bool open, active, locked;
        uint32_t command, fault_status;
        uint64_t fault_address;
        std::map<uint64_t, uint64_t> tlb;                 /* page of 4 KB, entry */
        std::map<Lines, std::array<uint64_t, 8>> walked;  /* eight entries of a table that lie in one line */
    } place_[kSpaces]{};

    struct Slot {
        uint64_t head_next, cores_next;
        uint32_t config_next, command_next;
        bool running, header, begun, stalled, again, flag; /* `again`: makes an access once more that has waited */
        uint64_t job, tail;
        uint32_t config, status, task, stop, stop_after;  /* `stop`: 1 softly, 2 hard */
        Job word;
    } slot_[kSlots]{};

  public:
    explicit Model(Chooser &c) : choose(c) {
        std::fill(std::begin(due_), std::end(due_), kNever);
        g_trace = &trace;
    }
    ~Model() { if (g_trace == &trace) g_trace = nullptr; }
    Model(const Model &) = delete;

    /* ---- RAM ---- */

    Page &page(uint64_t pa) {
        const auto p = pages_.find(pa / kPageBytes);
        if (p == pages_.end()) die("%#llx is no memory, or was given back", (unsigned long long)pa);
        return *p->second;
    }
    bool has(uint64_t pa) const { return pages_.count(pa / kPageBytes); }
    size_t pages() const { return pages_.size(); }
    /* 16 KB. Likes places that somebody has just given back */
    Page &take_page(Use use, bool cached, uint64_t owner = 0) {
        uint64_t n;
        if (!gone_.empty() && choose.some(2) == 0) {
            const size_t at = choose.some(uint32_t(gone_.size()));
            n = gone_[at], gone_[at] = gone_.back(), gone_.pop_back();
        } else {
            static constexpr uint64_t kPieces[] = {0x40000000, 0x100000000, 0x23c000000};
            uint64_t from = kPieces[choose.some(3)];
            if (!choose.all && !choose.some(16)) from = (1ull << pa_bits) - 4096ull * kPageBytes;
            n = from / kPageBytes + choose.some(4096);
        }
        while (has(n * kPageBytes)) ++n;
        if (n >= 1ull << pa_bits >> 14) return take_page(use, cached, owner);
        auto p = std::make_unique<Page>();
        p->pa = n * kPageBytes, p->owner = owner, p->use = use, p->cached = cached;
        return *(pages_[n] = std::move(p));
    }
    /* Nothing in the GPU may lead to these pages */
    void must_be_gone(const uint64_t *pa, size_t count) {
        if (!count) return;
        std::set<uint64_t> all;
        for (size_t i = 0; i < count; ++i) {
            Page &p = page(pa[i]);
            all.insert(p.pa);
            if (p.gpu && p.gpu->dirty.any()) die("page %#llx is given back, and the L2 still has to write to it", (unsigned long long)p.pa);
        }
        const auto among = [&](uint64_t to) { return all.count(to & ~uint64_t{kPageBytes - 1}) != 0; };
        for (uint32_t n = 0; n < kSpaces && !dark_; ++n) {
            Place &s = place_[n];
            for (const auto &[va, entry] : s.tlb)
                if (among(address(entry)))
                    die("page %#llx is given back, and the GPU still has a translation to it (space %u, %#llx)", (unsigned long long)address(entry), n, (unsigned long long)va << 12);
            if (!s.open) continue;
            if (among(s.root)) die("the root of space %u is given back while the space is open", n);
            for (const auto &[at, line] : s.walked)
                for (const uint64_t e : line)
                    if (at.level < 3 && (e & 3u) == 3u && among(address(e)))
                        die("page table %#llx is given back, and the GPU still knows the way to it (space %u)", (unsigned long long)address(e), n);
            reach(s.root, 0, 0, [&](uint64_t to, uint64_t va) {
                if (among(to)) die("page %#llx is given back while the tables of space %u lead to it (%#llx)", (unsigned long long)to, n, (unsigned long long)va);
            });
        }
    }
    /* They belong to somebody else from now on */
    void give_back(const uint64_t *pa, size_t count) {
        must_be_gone(pa, count);
        for (size_t i = 0; i < count; ++i) l2_.erase(&page(pa[i])), pages_.erase(pa[i] / kPageBytes), gone_.push_back(pa[i] / kPageBytes);
    }
    void give_back(uint64_t pa) { give_back(&pa, 1); }

    /* Only spaces with this root may reach pages with this owner. 0 takes the mark away */
    void mark(uint64_t root, uint64_t owner) { owner ? void(mark_[root] = owner) : void(mark_.erase(root)); }

    /* ---- The CPU's side ---- */

    void cpu_write(uint64_t pa, const void *from, uint64_t bytes) {
        each_line(pa, bytes, [&](Page &p, uint32_t line, uint32_t at, uint32_t n, uint64_t done) {
            const uint8_t *const f = static_cast<const uint8_t *>(from) + done;
            if (!p.cached) {
                if (p.gpu && p.gpu->there[line]) p.gpu->old[line] = true;
                std::memcpy(p.memory() + at, f, n);
                return;
            }
            load(p, line);
            std::memcpy(p.cpu->bytes + at, f, n), p.cpu->dirty[line] = true;
        });
    }
    void cpu_read(uint64_t pa, void *to, uint64_t bytes) {
        each_line(pa, bytes, [&](Page &p, uint32_t line, uint32_t at, uint32_t n, uint64_t done) {
            if (p.gpu && p.gpu->dirty[line]) die("the CPU reads %#llx while the GPU's result is still in the L2", (unsigned long long)p.pa + at);
            if (p.cached) load(p, line);
            if (p.cached && p.cpu->old[line]) die("the CPU reads %#llx from its cache, as it was before the GPU wrote there", (unsigned long long)p.pa + at);
            std::memcpy(static_cast<uint8_t *>(to) + done, (p.cached ? p.cpu->bytes : p.memory()) + at, n);
        });
    }
    template <class T> T cpu_read(uint64_t pa) { T v; return cpu_read(pa, &v, sizeof(v)), v; }
    /* dc cvac, and dc civac with `empty` */
    void cpu_clean(uint64_t pa, uint64_t bytes, bool empty) {
        each_line(pa, bytes, [&](Page &p, uint32_t line, uint32_t at, uint32_t, uint64_t) {
            if (!p.cpu || !p.cpu->there[line]) return;
            if (p.cpu->dirty[line]) {
                if (p.cpu->old[line]) die("an old line of the CPU's cache goes over what the GPU has written at %#llx", (unsigned long long)p.pa + at);
                std::memcpy(p.memory() + line * kLine, p.cpu->bytes + line * kLine, kLine);
                if (p.gpu && p.gpu->there[line]) p.gpu->old[line] = true;
                p.cpu->dirty[line] = false;
            }
            if (empty) p.cpu->there[line] = p.cpu->old[line] = false;
        });
    }
    /* What is really there, wherever it is now. For looking, not for a driver */
    template <class T> T peek(uint64_t pa) {
        T v;
        each_line(pa, sizeof(T), [&](Page &p, uint32_t line, uint32_t at, uint32_t n, uint64_t done) {
            const uint8_t *const from = p.gpu && p.gpu->dirty[line] ? p.gpu->bytes : p.cpu && p.cpu->dirty[line] ? p.cpu->bytes : p.memory();
            std::memcpy(reinterpret_cast<uint8_t *>(&v) + done, from + at, n);
        });
        return v;
    }

    /* ---- Registers ---- */

    uint32_t rd32(uint32_t at) {
        touch(at, false);
        if (at >= reg::space(0) && at < reg::space(kSpaces)) {
            const Place &s = place_[(at - reg::space(0)) / 0x40];
            switch ((at - reg::space(0)) % 0x40) {
            case reg::kFaultStatus: return s.fault_status;
            case reg::kFaultAddress: return uint32_t(s.fault_address);
            case reg::kFaultAddress + 4: return uint32_t(s.fault_address >> 32);
            case reg::kSpaceStatus: return s.active;
            case reg::kRoot: return uint32_t(s.root_next);
            case reg::kRoot + 4: return uint32_t(s.root_next >> 32);
            default: break;
            }
        }
        if (at >= reg::slot(0) && at < reg::slot(kSlots)) {
            const Slot &s = slot_[(at - reg::slot(0)) / 0x80];
            switch ((at - reg::slot(0)) % 0x80) {
            case 0x0: return uint32_t(s.job);
            case 0x4: return uint32_t(s.job >> 32);
            case reg::kTail: return uint32_t(s.tail);
            case reg::kTail + 4: return uint32_t(s.tail >> 32);
            case 0x18: return s.config;
            case reg::kCommandNow: return 0;
            case reg::kJobStatus: return s.running ? 8u : s.status;
            case reg::kHeadNext: return uint32_t(s.head_next);
            case reg::kHeadNext + 4: return uint32_t(s.head_next >> 32);
            case reg::kCommandNext: return s.command_next;
            default: break;
            }
        }
        for (uint32_t i = 0; i < 3; ++i) {
            if (at == reg::kRaw[i]) return raw_[i];
            if (at == reg::kRaw[i] + reg::kMask) return mask_[i];
            if (at == reg::kRaw[i] + reg::kSeen) return raw_[i] & mask_[i];
            const uint32_t k = reg::kCores + i * 0x10;
            if (at == k) return part_[i].there;
            if (at == k + reg::kReady) return part_[i].ready;
            if (at == k + reg::kChanging) return part_[i].changing;
            if (at == k + 4 || at == k + reg::kReady + 4 || at == k + reg::kChanging + 4) return 0;
        }
        switch (at) {
        case reg::kId: return kProduct << 16;
        case reg::kTilerFeatures: return 0x809;
        case reg::kMmuFeatures: return uint32_t(pa_bits) << 8 | 48;
        case reg::kSpaces: return 0xff;
        case reg::kJobState: return state_;
        case reg::kJobConfig: return job_config_;
        case reg::kCoreConfig: return core_config_;
        case reg::kCoherency: return coherency_;
        default: break;
        }
        if (at < 0x100) return 0; /* what it can do, and its own faults: nobody decides by it here */
        die("register %#x is read, which the model does not know", at);
    }
    void wr32(uint32_t at, uint32_t v) {
        touch(at, true);
        if (at >= reg::space(0) && at < reg::space(kSpaces)) return space_write((at - reg::space(0)) / 0x40, (at - reg::space(0)) % 0x40, v);
        if (at >= reg::slot(0) && at < reg::slot(kSlots)) return slot_write((at - reg::slot(0)) / 0x80, (at - reg::slot(0)) % 0x80, v);
        for (uint32_t i = 0; i < 3; ++i) {
            if (at == reg::kRaw[i] + reg::kMask) return void(mask_[i] = v);
            if (at == reg::kRaw[i] + reg::kClear) {
                if (i == 1) cleared_jobs(v & raw_[1], v);
                raw_[i] &= ~v;
                return;
            }
            const uint32_t k = reg::kCores + i * 0x10;
            if (at == k + reg::kOn || at == k + reg::kOff) return power_write(i, v, at == k + reg::kOn);
        }
        switch (at) {
        case reg::kCommand: return command_write(v);
        case reg::kJobConfig: job_config_ = v; return;
        case reg::kCoreConfig: core_config_ = v; return;
        case reg::kCoherency:
            if (part_[2].ready) die("the coherency is set after the L2 is on");
            coherency_ = v;
            return;
        default: die("register %#x is written, which the model does not know", at);
        }
    }

    /* ---- Interrupts, time and power, for whoever plays macOS ---- */

    uint32_t raw(uint32_t i) const { return raw_[i]; }
    uint32_t mask(uint32_t i) const { return mask_[i]; }
    bool line(uint32_t i) const { return !dark_ && (raw_[i] & mask_[i]); }
    bool line() const { return line(0) || line(1) || line(2); }
    bool dark() const { return dark_; }
    bool running(uint32_t n) const { return slot_[n].running; }
    bool waiting(uint32_t n) const { return slot_[n].command_next; }
    bool stalled(uint32_t n) const { return slot_[n].running && slot_[n].stalled; }
    bool empty() const { return !slot_[0].running && !slot_[1].running && !slot_[0].command_next && !slot_[1].command_next; }
    bool open(uint32_t n) const { return place_[n].open; }
    bool knows(uint32_t n, uint64_t va) const { return place_[n].tlb.count(va >> 12); }
    uint64_t next_due() const { return *std::min_element(std::begin(due_), std::end(due_)); }
    void pass(uint64_t us) { pass_until(now + us); }
    void pass_until(uint64_t time) {
        for (uint64_t t; (t = next_due()) <= time;) now = std::max(now, t), fire();
        now = std::max(now, time);
    }
    /* The domains and the clock */
    void power(bool on) {
        trace(now, on ? "power on" : "power off");
        if (on == !dark_) die("power is switched %s twice", on ? "on" : "off");
        if (!on && !mute_ && !must_reset_ && !resetting_) {
            if (!empty()) die("power goes off while a chain is on a slot");
            if (part_[0].ready | part_[0].changing) die("power goes off while the cores are on");
            if (mask_[0] | mask_[1] | mask_[2]) die("power goes off while interrupts are let through");
            for (const Page *p : l2_)
                if (p->gpu->dirty.any()) die("power goes off while the L2 has bytes of page %#llx that are nowhere else", (unsigned long long)p->pa);
        }
        forget_all();
        dark_ = !on;
    }

    /* A table entry's way, straight from memory. 0: there is nothing. For looking */
    uint64_t look_up(uint64_t root, uint64_t va) {
        uint64_t at = root;
        for (int level = 0;; ++level) {
            const uint64_t e = table_entry(at + (va >> (39 - 9 * level) & 511) * 8);
            if (!(e & 1)) return 0;
            if (level == 3 || !(e & 2)) return e;
            at = address(e);
        }
    }

  private:
    static uint64_t address(uint64_t entry) { return entry & 0xfffffffff000ull; }
    template <class Each> void each_line(uint64_t pa, uint64_t bytes, Each each) {
        for (uint64_t done = 0; done < bytes;) {
            Page &p = page(pa + done);
            const uint32_t at = uint32_t((pa + done) % kPageBytes), n = uint32_t(std::min<uint64_t>(kLine - at % kLine, bytes - done));
            each(p, at / kLine, at, n, done);
            done += n;
        }
    }
    static void load(Page &p, uint32_t line) {
        if (!p.cpu) p.cpu = std::make_unique<Copy>();
        if (p.cpu->there[line]) return;
        std::memcpy(p.cpu->bytes + line * kLine, p.memory() + line * kLine, kLine);
        p.cpu->there[line] = true;
    }

    /* Everything that page tables lead to: each(where, address) */
    template <class Each> void reach(uint64_t table, int level, uint64_t va, Each each) {
        const uint64_t *const entry = table_at(table);
        for (uint64_t i = 0; i < 512; ++i) {
            const uint64_t e = __atomic_load_n(entry + i, __ATOMIC_RELAXED);
            if (!(e & 1)) continue;
            const uint64_t at = va | i << (39 - 9 * level);
            each(address(e), at);
            if (level < 3 && e & 2) reach(address(e), level + 1, at, each);
        }
    }
    uint64_t table_entry(uint64_t pa) { return __atomic_load_n(table_at(pa), __ATOMIC_RELAXED); }
    uint64_t *table_at(uint64_t pa) {
        Page &p = page(pa);
        if (p.use != Use::Table) die("the page walk comes to %#llx, which is no page table", (unsigned long long)pa);
        return reinterpret_cast<uint64_t *>(p.memory() + pa % kPageBytes);
    }

    /* ---- The GPU's memory accesses ---- */

    enum class Way { Ok, Stalls, Ends };
    struct Found { Way way; uint64_t pa; };

    /* A fault of a space: the first one counts until its bit is cleared */
    Found fault(uint32_t slot, uint32_t n, uint64_t va, uint32_t status, uint32_t access, bool bus) {
        Place &s = place_[n];
        slot_[slot].stalled = true, due_[slot] = kNever;
        if (raw_[2] & 0x10001u << n) ++counts.lost_faults, trace(now, "slot %llu: fault at %#llx is lost, space %llu has one", slot, va, n);
        else {
            ++counts.faults, trace(now, "slot %llu: fault %#llx at %#llx", slot, status, va);
            s.fault_status = status | access << 8 | slot << 16, s.fault_address = va;
            raw_[2] |= (bus ? 0x10000u : 1u) << n;
        }
        return {Way::Stalls, 0};
    }
    /* `access`: as in FAULTSTATUS, 1 execute, 2 read, 3 write */
    Found find(uint32_t slot, uint64_t va, uint32_t access) {
        const uint32_t n = slot_[slot].config & 15u;
        Place &s = place_[n];
        if (!s.open) return closed(slot, n, va, access);
        if (s.locked && inside(s, va, va)) { /* waits for the end of the command, without a fault */
            slot_[slot].stalled = true, due_[slot] = kNever;
            return {Way::Stalls, 0};
        }
        uint64_t e = 0;
        if (const auto t = s.tlb.find(va >> 12); t != s.tlb.end()) e = t->second;
        else {
            if (va >> 48) return fault(slot, n, va, 0xc0, access, false);
            uint64_t at = s.root;
            for (int level = 0;; ++level) {
                const int shift = 39 - 9 * level;
                const auto [line, fresh] = s.walked.try_emplace(Lines{level, va >> (shift + 3)});
                if (fresh)
                    for (uint64_t i = 0; i < 8; ++i) line->second[i] = table_entry(at + (va >> (shift + 3) & 63) * 64 + i * 8);
                e = line->second[va >> shift & 7];
                if (!(e & 1)) return fault(slot, n, va, 0xc1u + uint32_t(level), access, false);
                if (level == 3 && !(e & 2)) die("space %u: the last entry for %#llx is %#llx", n, (unsigned long long)va, (unsigned long long)e);
                if (level == 3) break;
                if (!(e & 2)) {
                    if (level < 2) die("space %u: a block of 1 GB or more at %#llx", n, (unsigned long long)va);
                    if (e & 0x1ff000) die("space %u: a block for %#llx is at %#llx", n, (unsigned long long)va, (unsigned long long)address(e));
                    e |= va & 0x1ff000;
                    break;
                }
                if ((e & 0xfff) != 3u) die("space %u: table entry %#llx for %#llx", n, (unsigned long long)e, (unsigned long long)va);
                at = address(e);
            }
            s.tlb[va >> 12] = e;
        }
        if (!(e & 1u << 10)) return fault(slot, n, va, 0xd8, access, false);
        if (!(e & 1u << 6) || (access == 3u && e & 1u << 7) || (access == 1u && e >> 54 & 1)) return fault(slot, n, va, 0xcb, access, false);
        const uint64_t pa = address(e) | (va & 4095);
        if (!has(pa)) die("slot %u reaches %#llx through %#llx (space %u): no memory, or given back", slot, (unsigned long long)pa, (unsigned long long)va, n);
        const Page &p = page(pa);
        if (p.use != Use::Data) die("slot %u reaches a page table through %#llx (space %u)", slot, (unsigned long long)va, n);
        const auto m = mark_.find(s.root);
        if (p.owner && (m == mark_.end() || m->second != p.owner)) die("slot %u reaches another program's page through %#llx (space %u)", slot, (unsigned long long)va, n);
        return {Way::Ok, pa};
    }
    /* Not known: how a job ends whose space is closed below it. Status 0x48 and the one of the stop are both possible, each with another fault bit */
    Found closed(uint32_t slot, uint32_t n, uint64_t va, uint32_t access) {
        const uint32_t how = choose.pick(4);
        if (how & 1u) fault(slot, n, va, 0xc0, access, false);
        finish(slot, how & 2u ? status::kBusFault : slot_[slot].stop == 2u ? status::kTerminated : 0x42u /* read fault */, slot_[slot].job);
        return {Way::Ends, 0};
    }
    Copy &l2(Page &p, uint32_t line) {
        if (!p.gpu) p.gpu = std::make_unique<Copy>(), l2_.insert(&p);
        if (!p.gpu->there[line]) {
            if (p.cpu && p.cpu->dirty[line]) die("the GPU reaches %#llx, whose bytes are still in the CPU's cache", (unsigned long long)p.pa + line * kLine);
            std::memcpy(p.gpu->bytes + line * kLine, p.memory() + line * kLine, kLine);
            p.gpu->there[line] = true;
        }
        if (p.gpu->old[line]) die("the GPU reads %#llx from its L2, as it was before the CPU wrote there", (unsigned long long)p.pa + line * kLine);
        return *p.gpu;
    }
    void gpu_read(uint64_t pa, void *to, uint32_t bytes) {
        each_line(pa, bytes, [&](Page &p, uint32_t line, uint32_t at, uint32_t n, uint64_t done) { std::memcpy(static_cast<uint8_t *>(to) + done, l2(p, line).bytes + at, n); });
    }
    void gpu_write(uint64_t pa, const void *from, uint32_t bytes) {
        each_line(pa, bytes, [&](Page &p, uint32_t line, uint32_t at, uint32_t n, uint64_t done) {
            Copy &c = l2(p, line);
            if (p.cpu && p.cpu->dirty[line]) die("the GPU writes to %#llx while the CPU's cache has other bytes for it", (unsigned long long)p.pa + at);
            /* The CPU may have read the line at any time without being asked to. So it has the old one until somebody empties its cache */
            if (p.cached) load(p, line), p.cpu->old[line] = true;
            std::memcpy(c.bytes + at, static_cast<const uint8_t *>(from) + done, n), c.dirty[line] = true;
        });
        cleaned_ = false;
    }
    void l2_clean(bool empty) {
        for (Page *p : l2_) {
            for (uint32_t line = 0; line < kPageLines && p->gpu->dirty.any(); ++line)
                if (p->gpu->dirty[line]) std::memcpy(p->memory() + line * kLine, p->gpu->bytes + line * kLine, kLine), p->gpu->dirty[line] = false;
            if (empty) p->gpu.reset();
        }
        if (empty) l2_.clear();
    }

    /* ---- Time ---- */

    void touch(uint32_t at, bool write) {
        ++counts.accesses;
        if (dark_) die("register %#x is %s without power", at, write ? "written" : "read");
        if (choose.all) {
            pass(0);
            while (racing) {
                uint32_t ready[2], n = 0;
                for (uint32_t i = 0; i < 2; ++i)
                    if (due_[i] != kNever) ready[n++] = i;
                const uint32_t which = choose.pick(n + 1);
                if (!which) break;
                due_[ready[which - 1]] = kNever, slot_goes_on(ready[which - 1]);
            }
        } else {
            const uint64_t next = next_due();
            if (next != kNever && next > now && next <= now + ahead_us && !choose.some(8)) pass_until(next);
            else pass(choose.some(8) ? 0 : choose.some(4));
        }
        const bool harmless = (at >= reg::kGpuRaw && at <= reg::kStatus) || at == reg::kJobRaw + reg::kMask || at == reg::kMmuRaw + reg::kMask;
        if (resetting_ && !harmless) die("register %#x is %s during a reset", at, write ? "written" : "read");
    }
    void fire() {
        uint32_t ready[kUnits], n = 0;
        for (uint32_t i = 0; i < kUnits; ++i)
            if (due_[i] <= now) ready[n++] = i;
        const uint32_t unit = ready[choose.some(n)];
        due_[unit] = kNever;
        if (unit <= kSlot1) slot_goes_on(unit);
        else if (unit < kReset) space_done(unit - kSpace0);
        else if (unit == kReset) reset_done();
        else if (unit == kClean) l2_clean(true), cleaned_ = true, raw_[0] |= kCleanDone, trace(now, "L2 is clean");
        else {
            Part &p = part_[unit - kPower0];
            p.ready = p.want, p.changing = 0;
            raw_[0] |= 1u << 9 | (part_[0].changing | part_[1].changing | part_[2].changing ? 0u : 1u << 10);
        }
    }

    /* ---- Reset and power ---- */

    void forget_all() {
        for (Page *p : l2_) p->gpu.reset(); /* what was only there is lost */
        l2_.clear();
        for (Place &s : place_) s = {};
        for (Slot &s : slot_) s = {};
        for (Part &p : part_) p.ready = p.changing = p.want = 0;
        for (uint32_t i = 0; i < 3; ++i) raw_[i] = mask_[i] = 0;
        state_ = job_config_ = core_config_ = coherency_ = 0, since_reset_ = 0;
        resetting_ = mute_ = must_reset_ = cleaned_ = false;
        std::fill(std::begin(due_), std::end(due_), kNever);
    }
    void reset_done() {
        forget_all();
        raw_[0] = kResetDone, ++counts.resets;
        trace(now, "reset");
    }
    void command_write(uint32_t v) {
        if (v == 1u || v == 2u) {
            resetting_ = true;
            trace(now, v == 1u ? "soft reset is asked for" : "hard reset is asked for");
            if (silent_resets[v]) --silent_resets[v], mute_ = true, due_[kReset] = kNever;
            else due_[kReset] = now + 50 + choose.some(50);
            return;
        }
        if (v != 8u) die("GPU command %u", v);
        if (resetting_) die("the L2 is cleaned during a reset");
        if (!part_[2].ready) die("the L2 is cleaned while it is off");
        if (silent_clean) mute_ = true;
        else due_[kClean] = now + 2 + choose.some(50);
    }
    void power_write(uint32_t i, uint32_t parts, bool on) {
        Part &p = part_[i];
        if (i == 2u && !on && parts) die("the L2 is switched off by register (GPU2017-1336)");
        if (parts & ~p.there) die("parts %#x are switched, and %#x are there", parts, p.there);
        if (p.changing & parts) die("parts %#x are switched while they change", parts);
        if (on && i < 2u && !part_[2].ready) die("cores or tiler are switched on before the L2");
        if (on && !(coherency_ & 31u)) die("parts are switched on before the coherency is set");
        if (!on && !empty()) die("parts are switched off while a chain is on a slot");
        if (!on && i == 0u && !cleaned_) die("the cores are switched off before the L2 is clean (TTRX-921)");
        const uint32_t to = on ? p.ready | parts : p.ready & ~parts;
        if (to == p.ready) return;
        if (i == 0u && to != 0u && to != p.there) die("only some of the cores are on (GPU2017-861)");
        p.changing = p.ready ^ to, p.want = to;
        if (silent_power) mute_ = true;
        else due_[kPower0 + i] = now + 1 + choose.some(30);
    }

    /* ---- Address spaces ---- */

    static bool inside(const Place &s, uint64_t first, uint64_t last) {
        const uint32_t width = uint32_t(s.lock & 63u) + 1u;
        if (width >= 48u) return true;
        const uint64_t from = s.lock >> width << width, to = from + ((1ull << width) - 1u);
        return first <= to && last >= from;
    }
    static void half(uint64_t &to, bool high, uint32_t v) { to = high ? uint64_t{v} << 32 | uint32_t(to) : (to >> 32 << 32) | v; }
    void space_write(uint32_t n, uint32_t at, uint32_t v) {
        Place &s = place_[n];
        if (s.active) die("space %u gets %#x at %#x while it is busy with command %u", n, v, at, s.command);
        switch (at) {
        case reg::kRoot: case reg::kRoot + 4: return half(s.root_next, at & 4, v);
        case reg::kAttributes: case reg::kAttributes + 4: return half(s.attributes_next, at & 4, v);
        case reg::kFormat: case reg::kFormat + 4: return half(s.format_next, at & 4, v);
        case reg::kLock: case reg::kLock + 4: return half(s.lock, at & 4, v);
        case reg::kSpaceCommand: break;
        default: die("space %u: register %#x is written", n, at);
        }
        if (v < 1u || v > 5u) die("space %u: command %u", n, v);
        if (v >= 4u && !s.locked) die("space %u is flushed without a lock before it", n);
        const uint32_t size = uint32_t(s.lock & 63u);
        if (v == 2u && (size < 14u || (size < 47u && s.lock & ((2ull << size) - 1u) & ~63ull))) die("space %u: lock region %#llx", n, (unsigned long long)s.lock);
        if (v == 5u && !part_[2].ready) die("space %u is flushed while the L2 is off", n);
        ++counts.commands;
        s.active = true, s.command = v;
        if (silent_commands && !loud_commands) { --silent_commands, mute_ = true, trace(now, "space %llu: command %llu gets no answer", n, v); return; }
        if (loud_commands) --loud_commands;
        due_[kSpace0 + n] = now + 1 + choose.some(3) + (!choose.all && !choose.some(64) ? choose.some(1000) : 0);
    }
    void space_done(uint32_t n) {
        Place &s = place_[n];
        s.active = false;
        switch (s.command) {
        case 1: update(n); break;
        case 2: s.locked = true; return;
        case 3: s.locked = false; break;
        case 5: l2_clean(true); [[fallthrough]];
        case 4:
            std::erase_if(s.tlb, [&](const auto &t) { return inside(s, t.first << 12, t.first << 12 | 4095); });
            std::erase_if(s.walked, [&](const auto &w) {
                const int shift = 39 - 9 * w.first.level + 3;
                return inside(s, w.first.at << shift, (w.first.at << shift) + ((1ull << shift) - 1));
            });
            s.locked = false;
            break;
        }
        trace(now, "space %llu: command %llu done, %#llx", n, s.command, s.command == 1 ? s.root : s.lock);
        for (uint32_t i = 0; i < kSlots; ++i) /* what has waited tries again */
            if (slot_[i].running && slot_[i].stalled && (slot_[i].config & 15u) == n) slot_[i].stalled = false, slot_[i].again = true, due_[i] = now + 1;
    }
    void update(uint32_t n) {
        Place &s = place_[n];
        const uint32_t mode = s.format_next & 15u;
        if (mode == 1u) { /* unmapped */
            s.open = false, s.root = 0;
            s.tlb.clear(), s.walked.clear();
            return;
        }
        if (mode != 6u || (s.format_next >> 6 & 31u) != 7u || (s.format_next >> 14 & 3u)) die("space %u: format %#llx", n, (unsigned long long)s.format_next);
        if (!s.attributes_next) die("space %u is opened without memory attributes", n);
        if (!s.root_next || s.root_next & 4095u) die("space %u is opened with root %#llx", n, (unsigned long long)s.root_next);
        for (uint32_t i = 0; i < kSlots; ++i)
            if ((slot_[i].running && (slot_[i].config & 15u) == n) || (slot_[i].command_next && (slot_[i].config_next & 15u) == n))
                die("space %u is opened while slot %u has a chain in it", n, i);
        if (s.root != s.root_next && (!s.tlb.empty() || !s.walked.empty())) die("space %u gets a new owner, and the GPU still has translations of the old one", n);
        s.open = true, s.root = s.root_next;
        reach(s.root, 0, 0, [&](uint64_t to, uint64_t va) {
            if (!has(to)) die("space %u is opened with tables that lead to %#llx, which was given back (%#llx)", n, (unsigned long long)to, (unsigned long long)va);
        });
    }

    /* ---- Job slots ---- */

    void cleared_jobs(uint32_t ended, uint32_t v) {
        /* What is there is written down only now, and only for the slots that are cleared */
        for (uint32_t n = 0; n < kSlots; ++n) {
            if (ended & 0x10000u << n && slot_[n].status == status::kBusFault) must_reset_ = true; /* whoever clears it has seen it */
            if (!(v & 0x10001u << n)) continue;
            state_ = (state_ & ~(0x10001u << n)) | uint32_t(slot_[n].running) << n | uint32_t(slot_[n].command_next != 0u) << (16 + n);
            if (slot_[n].command_next && !slot_[n].running && due_[n] == kNever) due_[n] = now + choose.some(3);
        }
    }
    void slot_write(uint32_t n, uint32_t at, uint32_t v) {
        Slot &s = slot_[n];
        if (at >= reg::kHeadNext && at < reg::kCommandNext && s.command_next) die("slot %u: %#x is written while the next chain is set", n, at);
        switch (at) {
        case reg::kHeadNext: case reg::kHeadNext + 4: return half(s.head_next, at & 4, v);
        case reg::kCoresNext: case reg::kCoresNext + 4: return half(s.cores_next, at & 4, v);
        case reg::kConfigNext: s.config_next = v; return;
        case reg::kCommandNext:
            if (v > 1u) die("slot %u: next command %u", n, v);
            if (v) start_checks(n);
            s.command_next = v;
            if (!s.running) due_[n] = v ? now + choose.some(4) : kNever;
            return;
        case reg::kCommandNow: return stop_write(n, v);
        default: die("slot %u: register %#x is written", n, at);
        }
    }
    void start_checks(uint32_t n) {
        const Slot &s = slot_[n];
        const uint32_t space = s.config_next & 15u;
        if (s.command_next) die("slot %u gets a second next chain", n);
        if (!s.head_next || s.head_next & 127u) die("slot %u: chain at %#llx", n, (unsigned long long)s.head_next);
        if (s.cores_next != kFourCores) die("slot %u: cores %#llx", n, (unsigned long long)s.cores_next);
        if (part_[0].ready != kFourCores || !part_[1].ready || !part_[2].ready) die("slot %u gets a chain, and not all parts are on", n);
        if (!(core_config_ >> 29 & 1u)) die("slot %u gets a chain without bit 29 of 0xf04 (TTRX-2968)", n);
        if (!job_config_) die("slot %u gets a chain before the GPU is set up", n);
        if (must_reset_) die("slot %u gets a chain after status 0x48 and before a reset (TTRX-3076)", n);
        if (!since_reset_ && (n != kFragment || space != kKernelSpace)) die("the first chain after a start is not the dummy job (TTRX-3485)");
        if (s.config_next >> 15 & 1u && since_reset_) die("slot %u gets a chain that writes no progress, and could not go on after a stop", n);
        if ((s.config_next >> 8 & 3u) != 3u || !(s.config_next >> 12 & 1u)) die("slot %u gets a chain without a flush at its start or end", n);
        if (space >= kSpaces || !place_[space].open) die("slot %u gets a chain in space %u, which is closed", n, space);
        if (place_[space].active && place_[space].command == 1u) die("slot %u gets a chain in space %u, which is being changed", n, space);
        /* A stop that is on its way to the one before must not hit this one */
        if ((s.running || raw_[1] & 0x10001u << n) && s.flag == (s.config_next >> 11 & 1u)) die("slot %u: two chains in a row have the same flag", n);
    }
    void stop_write(uint32_t n, uint32_t v) {
        Slot &s = slot_[n];
        if (v == 2u || v == 3u) die("slot %u is stopped without the chain's flag", n);
        if (v < 2u || v > 7u) die("slot %u: command %u", n, v);
        const bool hard = v & 1u;
        ++(hard ? counts.stops_hard : counts.stops_soft);
        if (!s.running || s.flag != (v >= 6u)) { ++counts.stops_late, trace(now, "slot %llu: a stop finds nothing", n); return; }
        trace(now, hard ? "slot %llu: hard stop" : "slot %llu: soft stop", n);
        s.stop = std::max(s.stop, hard ? 2u : 1u);
        s.stop_after = hard ? 0u : choose.pick(choose.all ? 2 : 5); /* erratum 9435 */
        const Script t = script(s);
        const bool deaf = is_script(s) && !s.header && t.flags & Script::Deaf && s.task == t.at;
        if (hard && !s.stalled && !deaf) due_[n] = now + 1 + choose.some(5);
    }
    static bool is_script(const Slot &s) { return (s.word[4] >> 1 & 127u) == kNullJob; }
    static Script script(const Slot &s) { Script t; return std::memcpy(static_cast<void *>(&t), &s.word[8], sizeof(t)), t; }

    void finish(uint32_t n, uint32_t status, uint64_t tail) {
        Slot &s = slot_[n];
        const uint32_t flush = s.config >> 12 & 3u;
        if (flush) l2_clean(flush == 3u); /* ASSUMED also after a stop: a stage on the phone settles it */
        s.running = s.stalled = false, s.status = status, s.tail = tail, due_[n] = kNever;
        raw_[1] |= (status == status::kDone ? 1u : 0x10000u) << n;
        ++(status == status::kDone ? counts.done : status == status::kStopped ? counts.stopped : status == status::kTerminated ? counts.terminated : counts.failed);
        if (status == status::kBusFault) ++counts.bus_ends;
        trace(now, "slot %llu: ends with %#llx, tail %#llx", n, status, tail);
        if (s.command_next && status == status::kDone) due_[n] = now + choose.some(2); /* after a failure only when the bit is cleared */
    }
    void slot_goes_on(uint32_t n) {
        Slot &s = slot_[n];
        if (!s.running) {
            if (!s.command_next || raw_[1] & 0x10000u << n) return;
            const uint32_t space = s.config_next & 15u;
            if (!place_[space].open) die("slot %u starts a chain in space %u, which is closed", n, space);
            s.running = s.header = true, s.begun = s.stalled = s.again = false, s.stop = 0;
            s.flag = s.config_next >> 11 & 1u, s.config = s.config_next, s.job = s.head_next, s.tail = 0;
            s.head_next = 0, s.command_next = 0;
            l2_clean(true); /* the flush at the start */
            ++since_reset_, ++counts.chains;
            trace(now, "slot %llu: starts %#llx in space %llu", n, s.job, space);
            due_[n] = now + 1;
            return;
        }
        /* Not known: whether a hard stop comes before such an access, or only when that has faulted again */
        const bool first = std::exchange(s.again, false) && place_[s.config & 15u].open && s.stop == 2u && choose.pick(2);
        if (s.stop == 2u && !first) {
            if (!place_[s.config & 15u].open) closed(n, s.config & 15u, s.job, 2);
            else finish(n, status::kTerminated, s.job);
            return;
        }
        if (s.header) {
            if (s.stop) return finish(n, status::kStopped, s.begun || choose.pick(2) ? s.job : 0);
            if (!take_header(n)) return;
        } else if (!task(n)) return;
        due_[n] = now + std::max(1u, is_script(s) ? script(s).us : 5u);
    }
    /* False: it waits or has ended */
    bool take_header(uint32_t n) {
        Slot &s = slot_[n];
        const Found f = find(n, s.job, 2);
        if (f.way != Way::Ok) return false;
        if (s.job & 127u) return finish(n, 0x40, s.job), false;
        gpu_read(f.pa, s.word.data(), kJobBytes);
        if (since_reset_ == 1 && (s.word[0] || s.word[1])) die("the dummy job has run before, so it does nothing now (TTRX-3485)");
        s.header = false, s.task = s.word[1];
        const uint32_t type = s.word[4] >> 1 & 127u;
        const bool good = type == kNullJob || type == kValueJob || (type == kFragmentJob && n == kFragment);
        if (!good) finish(n, 0x40 /* wrong descriptor */, s.job);
        return good;
    }
    bool task(uint32_t n) {
        Slot &s = slot_[n];
        const uint32_t type = s.word[4] >> 1 & 127u, k = s.task;
        const Script t = type == kNullJob ? script(s) : Script{};
        const Found header = s.config >> 15 & 1u ? Found{Way::Ok, 0} : find(n, s.job, 3); /* for the progress */
        if (header.way != Way::Ok) return false;
        if (k < t.tasks) {
            /* First all addresses, as a task that waits for a page begins again */
            uint64_t from = 0, to = 0, count = 0, heap = 0;
            const auto at = [&](uint64_t va, uint32_t access, uint64_t &pa) {
                const Found f = find(n, va, access);
                return pa = f.pa, f.way == Way::Ok;
            };
            if (type == kNullJob) {
                if (k == t.at && t.flags & Script::Bus) return fault(n, s.config & 15u, t.read, 0xc0, 2, true), false;
                if (t.read && !at(t.read + uint64_t{k} * t.step, t.flags & Script::Execute ? 1 : 2, from)) return false;
                if (t.write && !at(t.write + uint64_t{k} * t.step, 3, to)) return false;
                if (t.count && !at(t.count + uint64_t{k} * 4, 3, count)) return false;
                if (t.heap && !at(t.heap + uint64_t{k} * t.heap_step, 3, heap)) return false;
                if (k == t.at && t.end) return progress(header.pa, t.end, k), finish(n, t.end, s.job), false;
                if (k == t.at && t.flags & (Script::Endless | Script::Deaf)) return false; /* and no time at which it goes on */
                std::array<uint32_t, kLine / 4> line{};
                if (from) gpu_read(from, line.data(), kLine);
                if (from && t.flags & Script::Expect && line[0] != t.value + k)
                    die("slot %u: task %u reads %#x at %#llx and not %#x", n, k, line[0], (unsigned long long)(t.read + uint64_t{k} * t.step), t.value + k);
                if (!(t.flags & Script::Copies)) line.fill(t.value + k);
                if (to) gpu_write(to, line.data(), kLine);
                if (heap) gpu_write(heap, line.data(), 4);
                if (count) {
                    uint32_t old;
                    gpu_read(count, &old, 4), ++old, gpu_write(count, &old, 4);
                }
            } else if (type == kValueJob) {
                if (s.word[10] != 7u) return finish(n, 0x40, s.job), false;
                if (!at(uint64_t{s.word[9]} << 32 | s.word[8], 3, to)) return false;
                gpu_write(to, &s.word[12], 8);
            } else {
                if (!at((uint64_t{s.word[11]} << 32 | s.word[10]) & ~63ull, 2, from)) return false;
                uint32_t frame[16];
                gpu_read(from, frame, sizeof(frame));
            }
            s.begun = true, ++s.task;
            progress(header.pa, 0, s.task);
            if (s.task < t.tasks) {
                if (s.stop && !s.stop_after--) return finish(n, status::kStopped, s.job), false;
                return true;
            }
        }
        progress(header.pa, status::kDone, s.task);
        const uint64_t next = uint64_t{s.word[7]} << 32 | s.word[6];
        if (!next) return finish(n, status::kDone, 0), false;
        s.job = next, s.header = true, s.begun = true;
        return true;
    }
    void progress(uint64_t header, uint32_t status, uint32_t task) {
        if (!header) return;
        const uint32_t words[2] = {status, task};
        gpu_write(header, words, sizeof(words));
    }
};

/* Page tables made in the simplest way, for the kernel's own space and for tests without Space */
class PlainSpace {
    Model &m_;
    std::vector<uint64_t> pages_;
    uint64_t left_ = 0, at_ = 0, root_;
    uint64_t table() {
        if (!left_) {
            Page &p = m_.take_page(Use::Table, false);
            std::memset(p.memory(), 0, kPageBytes);
            pages_.push_back(at_ = p.pa), left_ = 4;
        }
        return --left_, at_ += 4096, at_ - 4096;
    }
    uint64_t &entry(uint64_t pa) { return reinterpret_cast<uint64_t *>(m_.page(pa).memory())[pa % kPageBytes / 8]; }
    void set(uint64_t va, uint64_t value) {
        uint64_t at = root_;
        for (int shift = 39; shift > 12; shift -= 9) {
            uint64_t &e = entry(at + (va >> shift & 511) * 8);
            if (!e) e = table() | 3u;
            at = e & 0xfffffffff000ull;
        }
        entry(at + (va >> 12 & 511) * 8) = value;
    }

  public:
    enum class May { Write, Read, Execute };
    explicit PlainSpace(Model &m) : m_(m), root_(table()) {}
    uint64_t root() const { return root_; }
    void map(uint64_t va, uint64_t pa, uint64_t bytes = kPageBytes, May may = May::Write) {
        const uint64_t flags = 3u | 1u << 10 | 1u << 6 | 3u << 8 | (may == May::Write ? 0u : 1u << 7) | (may == May::Execute ? 0u : 1ull << 54);
        for (uint64_t i = 0; i < bytes; i += 4096) set(va + i, (pa + i) | flags);
    }
    void unmap(uint64_t va, uint64_t bytes = kPageBytes) { for (uint64_t i = 0; i < bytes; i += 4096) set(va + i, 0); }
    /* A new page at `va` */
    uint64_t add(uint64_t va, bool cached = false) {
        const uint64_t pa = m_.take_page(Use::Data, cached).pa;
        return map(va, pa), pa;
    }
    void destroy() { m_.give_back(pages_.data(), pages_.size()), pages_.clear(); }
};

} // namespace g57test
