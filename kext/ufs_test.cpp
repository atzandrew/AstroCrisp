// SPDX-License-Identifier: MIT
/* ufs_command.hpp and ufs_host.hpp on the computer: the list of commands, a model of the controller, and QEMU's controller.
 *   clang++ -std=c++20 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined ufs_test.cpp && ./a.out [qemu-system-aarch64] */
#include "ufs_host.hpp"
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
using namespace astro::ufs;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

/* Written apart from may_send(): whatever is let through has to be exactly what one of the makers makes, with a sensible unit */
static bool known(const Upiu &u) {
    const uint8_t *b = u.b, *c = b + 16;
    std::vector<Upiu> all{nop()};
    if (b[0] == 0x16 && (b[12] == 1 || b[12] == 3 || b[12] == 5)) {
        Upiu q = query(b[12], b[13], b[14], uint16_t(b[18] << 8 | b[19]));
        q.b[15] = b[15]; /* selector */
        all.push_back(q);
    }
    if (b[0] == 0x01 && (b[2] < 0x80 || (b[2] == 0x81 && c[0] == 0xa0))) {
        const uint32_t n = be32(b + 12);
        const auto add = [&](std::initializer_list<int> free) {
            Upiu s = scsi(b[2], c[0], n);
            s.b[1] = b[1] & 0x40;
            for (int i : free) s.b[16 + i] = c[i];
            if (n == 0 || b[1] == 0x40) all.push_back(s);
        };
        switch (c[0]) {
        case 0x00: case 0x25: add({}); break;
        case 0x03: add({4}); break;
        case 0x12: if (c[1] < 2) add({1, 2, 3, 4}); break;
        case 0x28: add({2, 3, 4, 5, 7, 8}); break;
        case 0x88: add({2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13}); break;
        case 0x9e: if (c[1] == 0x10) add({1, 10, 11, 12, 13}); break;
        case 0xa0: add({6, 7, 8, 9}); break;
        }
    }
    for (Upiu &a : all) {
        a.b[3] = b[3]; /* the slot's number */
        if (!memcmp(a.b, b, 32)) return true;
    }
    return false;
}

static void the_list() {
    unsigned let = 0, tried = 0;
    const auto look = [&](const Upiu &u) {
        ++tried;
        if (!may_send(u)) return;
        ++let;
        if (!known(u)) {
            printf("let through:");
            for (uint8_t x : u.b) printf(" %02x", x);
            CHECK(!" a command that is not on the list");
        }
    };
    /* Every kind, flag and unit; every SCSI command with every second byte; every query */
    for (int kind = 0; kind < 256; ++kind)
        for (int flags = 0; flags < 256; ++flags)
            for (int unit = 0; unit < 256; ++unit) {
                Upiu u{};
                u.b[0] = uint8_t(kind), u.b[1] = uint8_t(flags), u.b[2] = uint8_t(unit);
                look(u);
                if (may_send(u)) CHECK((kind == 0 && !flags && !unit) || (kind == 1 && !(flags & ~0x40) && unit < 0x80));
            }
    std::string commands;
    for (int op = 0; op < 256; ++op) {
        bool any = false;
        for (int second = 0; second < 256; ++second)
            for (int unit : {0, 2, 0x7f, 0x80, 0x81, 0xb0, 0xc4, 0xd0, 0xff})
                for (int flags : {0, 0x20, 0x40, 0x60}) {
                    Upiu u = scsi(uint8_t(unit), uint8_t(op), flags ? 4096 : 0);
                    u.b[1] = uint8_t(flags), u.b[17] = uint8_t(second);
                    look(u);
                    any |= may_send(u);
                    if (may_send(u)) CHECK(!(flags & 0x20) && (unit < 0x80 || (unit == 0x81 && op == 0xa0)));
                }
        if (any) commands += (commands.empty() ? "" : " ") + std::string("0123456789abcdef").substr(size_t(op >> 4), 1) + "0123456789abcdef"[op & 15];
    }
    printf("SCSI commands that are let through: %s\n", commands.c_str());
    CHECK(commands == "00 03 12 25 28 88 9e a0");
    std::string queries;
    for (int function = 0; function < 256; ++function)
        for (int op = 0; op < 256; ++op) {
            Upiu u = query(uint8_t(op), 1, 0, 64);
            u.b[5] = uint8_t(function);
            look(u);
            if (may_send(u)) queries += std::to_string(function) + ":" + std::to_string(op) + " ";
        }
    printf("queries that are let through: %s\n", queries.c_str());
    CHECK(queries == "1:1 1:3 1:5 ");
    /* Good commands with some bytes changed, and any bytes at all */
    std::mt19937_64 random(1);
    const Upiu good[] = {nop(), query(1, 2, 2, 64), query(5, 1, 0, 0), inquiry(2, 36), read_capacity(2), read(2, 1000, 256, 1 << 20), read(2, 1ull << 33, 1, 4096), scsi(2, 0x00, 0), scsi(0x81, 0xa0, 4096)};
    for (int i = 0; i < 20'000'000; ++i) {
        Upiu u = good[random() % std::size(good)];
        for (uint64_t changes = random() % 4; changes--;) u.b[random() % 32] = uint8_t(random() % 3 ? 1u << random() % 8 : random());
        look(u);
    }
    for (int i = 0; i < 5'000'000; ++i) {
        Upiu u;
        for (int k = 0; k < 4; ++k) {
            const uint64_t r = random();
            memcpy(u.b + 8 * k, &r, 8);
        }
        look(u);
    }
    for (uint32_t reg = 0; reg < 0x2300; ++reg)
        for (uint32_t v : {0u, 1u, 2u, ~0u})
            if (may_write(reg, v)) CHECK(reg == 0x20 || reg == 0x24 || reg == 0x50 || reg == 0x54 || reg == 0x58 || reg == 0x60 || (reg == 0x18 && v < 0x1800) || (!v && (reg == 0x80 || reg == 0x34)));
    printf("%u commands tried, %u let through, all known\n", tried, let);
}

/* The doorbell is written in one place, and the controller's registers through one function */
static void the_source() {
    std::string folder = __FILE__;
    folder.resize(folder.rfind('/') == std::string::npos ? 0 : folder.rfind('/') + 1);
    const auto text = [&](const char *name) {
        std::ifstream f(folder + name);
        std::stringstream s;
        s << f.rdbuf();
        return s.str();
    };
    const auto times = [](const std::string &in, const char *what) {
        int n = 0;
        for (size_t at = 0; (at = in.find(what, at)) != std::string::npos; ++at) ++n;
        return n;
    };
    const std::string host = text("ufs_host.hpp"), driver = text("astro_ufs.cpp");
    CHECK(!host.empty());
    CHECK(times(host, "write(kDoorbell") == 1 && times(host, "wr32(") == 1 + 1); /* and once in a comment */
    const size_t issue = host.find("bool issue("), check = host.find("if (!may_send(u)) return false;"), bell = host.find("write(kDoorbell");
    CHECK(issue < check && check < bell);
    if (!driver.empty()) CHECK(!times(driver, "wr32(") && !times(driver, "kDoorbell") && !times(driver, ".list[") && !times(driver, ".write("));
}

constexpr uint64_t kBase = 0x1'8000'0000ull;
constexpr uint32_t kMemory = kSlotsMost * kSlotBytes, kRam = kMemory + 4096 + (4 << 20);

/* The storage of the model: 4 units, number 2 has the data */
struct Model {
    std::vector<uint32_t> ram = std::vector<uint32_t>(kRam / 4);
    uint32_t cap = 0x3587071f, is = 0, ie = 0x100, hcs = 0x10f, hce = 1, low = 0x1000, high = 0, bell = 0, run = 1, task_run = 1, held = 0;
    uint32_t idle = 0x3e8, asleep = 3; /* the link sleeps by itself as on the Astro, and takes a few looks to wake up */
    uint32_t hidden = 0; /* rung, and not answered yet */
    int attention = 0, broken = 0;
    unsigned commands = 0;
    static uint8_t data(uint64_t at) { return uint8_t((at * 0x9e3779b97f4a7c15ull) >> 56); }
    uint8_t *at(uint64_t pa, uint64_t n) {
        CHECK(pa >= kBase && pa + n <= kBase + kRam);
        return reinterpret_cast<uint8_t *>(ram.data()) + (pa - kBase);
    }
    void barrier() {}
    uint32_t rd32(uint32_t r) {
        switch (r) {
        case 0x00: return cap;
        case 0x20: return is;
        case 0x24: return ie;
        case 0x18: return idle;
        case 0x30: if (!idle && asleep) --asleep; return asleep ? hcs & ~7u : hcs;
        case 0x34: return hce;
        case 0x50: return low;
        case 0x54: return high;
        case 0x58: return bell;
        case 0x60: return run;
        case 0x78: return 0;
        default: return 0;
        }
    }
    void wr32(uint32_t r, uint32_t v) {
        switch (r) {
        case 0x20: is &= ~v; break;
        case 0x24: ie = v; break;
        case 0x18: idle = v; break;
        case 0x34: CHECK(v == 0); hce = 0, bell = 0; break;
        case 0x50: CHECK(!run && !(v & 1023)); low = v; break;
        case 0x54: CHECK(!run); high = v; break;
        case 0x58: CHECK(run && hce && v && !(v & (v - 1)) && !(bell & v)); bell |= v, hidden |= v; if (!held) serve(); break;
        case 0x60: CHECK(!v || !asleep); run = v; break;
        case 0x80: CHECK(!v); task_run = 0; break;
        default: CHECK(!"a register that is not to be written");
        }
    }
    void serve() {
        for (uint32_t n = 0; n < 32; ++n)
            if (hidden & 1u << n) one(n);
        hidden = 0;
        is |= 1;
    }
    void one(uint32_t n) {
        ++commands;
        const uint32_t *d = reinterpret_cast<uint32_t *>(at((uint64_t{high} << 32 | low) + n * 32, 32));
        const uint64_t ucd = uint64_t{d[5]} << 32 | d[4];
        CHECK(!(ucd & 127) && d[0] >> 28 == 1 && d[0] >> 24 & 1 && !(d[0] >> 23 & 1) && (d[2] & 255) == 15);
        const uint32_t direction = d[0] >> 25 & 3;
        CHECK(direction == 0 || direction == 2); /* never from the memory to the storage */
        const uint8_t *u = at(ucd, 32);
        uint8_t *a = at(ucd + (d[6] >> 16) * 4, (d[6] & 0xffff) * 4);
        Upiu sent;
        memcpy(sent.b, u, 32);
        CHECK(known(sent) && u[3] == n);
        if (broken) {
            const_cast<uint32_t *>(d)[2] = 7;
            bell &= ~(1u << n);
            return;
        }
        a[3] = u[3];
        std::vector<uint8_t> in;
        if (u[0] == 0) a[0] = 0x20;
        if (u[0] == 0x16) {
            a[0] = 0x36;
            memcpy(a + 12, u + 12, 4);
            if (u[12] == 5) a[23] = u[13] == 1 ? 0 : 1;
            if (u[12] == 3) a[23] = 0x11;
            if (u[12] == 1 && u[13] == 9) a[6] = 0xf9;
            if (u[12] == 1) a[32] = 45, a[33] = u[13];
        }
        if (u[0] == 1) {
            a[0] = 0x21, a[2] = u[2];
            if (attention) {
                --attention, a[7] = 2, a[33] = 18, a[34] = 0x70, a[36] = 6, a[34 + 12] = 0x29;
            } else if (u[16] == 0x28 || u[16] == 0x88) {
                const uint64_t first = u[16] == 0x28 ? be32(u + 18) : be64(u + 18), blocks = u[16] == 0x28 ? uint32_t(u[23] << 8 | u[24]) : be32(u + 26);
                CHECK(blocks * 4096 == be32(u + 12));
                for (uint64_t i = 0; i < blocks * 4096; ++i) in.push_back(data(first * 4096 + i));
            } else if (u[16] == 0x9e) {
                in.resize(32);
                put64(in.data(), (119ull << 30) / 4096 - 1), put32(in.data() + 8, 4096);
            } else if (u[16] == 0x12) {
                in.resize(20, 'x'), a[1] = 0x20, a[15] = 16; /* 16 bytes less */
            }
        }
        const uint32_t *p = reinterpret_cast<uint32_t *>(at(ucd + (d[7] >> 16) * 4, (d[7] & 0xffff) * 16));
        size_t done = 0;
        for (uint32_t i = 0; i < (d[7] & 0xffff) && done < in.size(); ++i, p += 4) {
            const uint32_t bytes = (p[3] & 0x3ffff) + 1;
            CHECK(!(p[0] & 3) && !(bytes & 3) && !p[2] && !(p[3] >> 18));
            const size_t now = std::min<size_t>(bytes, in.size() - done);
            memcpy(at(uint64_t{p[1]} << 32 | p[0], now), in.data() + done, now);
            done += now;
        }
        CHECK(done == in.size());
        const_cast<uint32_t *>(d)[2] = 0;
        bell &= ~(1u << n);
    }
};
static const auto no_wait = [](uint32_t) {};

template <class Regs> static void connect(Host<Regs> &h, Regs &r, uint32_t *ram, uint64_t base) {
    h.regs = &r;
    h.memory = ram, h.memory_pa = base;
    h.list = ram + kMemory / 4, h.list_pa = base + kMemory;
}
template <class Regs> static Answer ask(Host<Regs> &h, uint32_t n, const Upiu &u, uint32_t pieces = 0) {
    CHECK(h.issue(n, u, pieces));
    for (int i = 0; !(h.ended() & 1u << n); ++i) CHECK(i < 100000);
    const Answer a = h.answer(n);
    h.release(n);
    return a;
}

static void the_model() {
    Model m;
    Host<Model> h;
    connect(h, m, m.ram.data(), kBase);
    /* What it does not take over, and leaves as it is */
    for (int what = 0; what < 5; ++what) {
        Model other;
        Host<Model> g;
        connect(g, other, other.ram.data(), kBase);
        (what == 0 ? other.hce : what == 1 ? other.hcs : what == 2 ? other.bell : other.cap) = what == 2 ? 4u : what == 3 ? ~0u : what == 4 ? 0x3487071fu : 0u;
        CHECK(g.take_over(no_wait) != nullptr);
        CHECK(other.low == 0x1000 && other.run == 1 && other.ie == 0x100 && other.idle == 0x3e8 && !other.commands);
    }
    CHECK(!h.take_over(no_wait) && h.slots == 32 && m.idle == kSleepAfter && !m.asleep && m.ie == kWanted && !m.task_run);
    CHECK(ask(h, 0, nop()).result == Result::Ok);
    CHECK(ask(h, 5, query(kReadFlag, 1, 0, 0)).value == 0);
    CHECK(ask(h, 5, query(kReadAttribute, 2, 0, 0)).value == 0x11);
    CHECK(ask(h, 5, query(kReadDescriptor, 9, 0, 64)).result == Result::Refused);
    CHECK(ask(h, 5, query(kReadDescriptor, 2, 2, 64)).result == Result::Ok && h.answer_byte(5, 32) == 45 && h.answer_byte(5, 33) == 2);
    /* What is not on the list never gets to the controller */
    const unsigned before = m.commands;
    for (int op = 0; op < 256; ++op) {
        if (op == 0 || op == 3 || op == 0x12 || op == 0x25 || op == 0x28 || op == 0x88 || op == 0x9e || op == 0xa0) continue;
        CHECK(!h.issue(1, scsi(2, uint8_t(op), 0), 0) && !h.issue(1, scsi(2, uint8_t(op), 4096), 0));
    }
    for (int op : {0, 2, 4, 6, 7, 8}) CHECK(!h.issue(1, query(uint8_t(op), 1, 0, 0), 0));
    CHECK(m.commands == before && !h.issued && !m.bell);
    /* Reading, in pieces of odd sizes */
    uint32_t pieces = 0;
    const uint64_t to = kBase + kMemory + 4096;
    CHECK(h.piece(31, pieces, to + 64, 8128) && h.piece(31, pieces, to + 16384, (1 << 20) - 8128) && pieces == 5);
    CHECK(!h.piece(31, pieces, to + 2, 4096) && !h.piece(31, pieces, to, 6) && !h.piece(31, pieces, to, 0));
    CHECK(ask(h, 31, read(2, 12345, 256, 1 << 20), pieces).result == Result::Ok);
    const uint8_t *got = m.at(to, 2 << 20);
    for (uint32_t i = 0; i < 1 << 20; ++i) CHECK(got[i < 8128 ? 64 + i : 16384 + i - 8128] == Model::data(12345ull * 4096 + i));
    pieces = 0;
    CHECK(h.piece(3, pieces, to, 4096) && ask(h, 3, read(2, (1ull << 32) + 7, 1, 4096), pieces).result == Result::Ok);
    for (uint32_t i = 0; i < 4096; ++i) CHECK(got[i] == Model::data(((1ull << 32) + 7) * 4096 + i));
    pieces = 0;
    CHECK(h.piece(3, pieces, to, 36) && ask(h, 3, inquiry(2, 36), pieces).missing == 16);
    m.attention = 1;
    Answer a = ask(h, 3, scsi(2, 0, 0));
    CHECK(a.result == Result::Again && a.sense == 6 && a.code == 0x29);
    CHECK(ask(h, 3, scsi(2, 0, 0)).result == Result::Ok);
    /* All slots at a time, and only so many pieces */
    CHECK(h.events() == kDone);
    m.held = 1;
    for (uint32_t n = 0; n < 32; ++n) CHECK(h.issue(n, scsi(2, 0, 0), 0) && !h.issue(n, scsi(2, 0, 0), 0));
    CHECK(!h.ended() && m.bell == ~0u && !h.issue(32, nop(), 0));
    CHECK(!(h.events() & kDone));
    m.serve();
    CHECK(h.events() == kDone && !h.events() && h.ended() == ~0u);
    for (uint32_t n = 0; n < 32; ++n) {
        CHECK(h.answer(n).result == Result::Ok);
        h.release(n);
    }
    m.held = 0;
    pieces = 0;
    for (uint32_t i = 0; i < kPieces; ++i) CHECK(h.piece(0, pieces, to, 4096));
    CHECK(!h.piece(0, pieces, to, 4096) && kPieces >= 257);
    m.broken = 1;
    CHECK(ask(h, 3, scsi(2, 0, 0)).result == Result::Failed);
    CHECK(h.stop(no_wait) && !m.hce && !m.ie);
    printf("model: ok, %u commands\n", m.commands);
}

/* QEMU's own controller and storage, over QEMU's test socket. The memory is shared, the registers go over the socket */
struct Qemu {
    int fd = -1;
    uint64_t bar = 0;
    pid_t pid = 0;
    std::string line(const std::string &say) {
        CHECK(write(fd, say.data(), say.size()) == ssize_t(say.size()));
        for (;;) {
            std::string s;
            for (char c; read(fd, &c, 1) == 1 && c != '\n';) s += c;
            CHECK(!s.empty());
            if (s.rfind("IRQ", 0)) return s;
        }
    }
    uint32_t get(uint64_t pa) {
        char s[64];
        snprintf(s, sizeof s, "readl 0x%llx\n", static_cast<unsigned long long>(pa));
        return uint32_t(strtoull(line(s).c_str() + 3, nullptr, 0));
    }
    void put(uint64_t pa, uint32_t v) {
        char s[64];
        snprintf(s, sizeof s, "writel 0x%llx 0x%x\n", static_cast<unsigned long long>(pa), v);
        CHECK(line(s) == "OK");
    }
    void barrier() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
    uint32_t rd32(uint32_t r) { return get(bar + r); }
    void wr32(uint32_t r, uint32_t v) { put(bar + r, v); }
    static ssize_t read(int f, void *p, size_t n) { return ::read(f, p, n); }
    static ssize_t write(int f, const void *p, size_t n) { return ::write(f, p, n); }
};

static void qemu(const char *program) {
    std::string folder = std::string(getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp") + "/ufs_test_XXXXXX";
    CHECK(mkdtemp(folder.data()));
    const std::string ram_file = folder + "/ram", disk = folder + "/disk", other = folder + "/other";
    constexpr size_t ram_bytes = 128u << 20, disk_bytes = 64u << 20;
    for (const std::string &name : {disk, other}) {
        std::ofstream f(name, std::ios::binary);
        std::string s(1 << 20, 0);
        for (size_t m = 0; m < disk_bytes >> 20; ++m) {
            for (size_t i = 0; i < s.size(); ++i) s[i] = char(Model::data((m << 20) + i));
            f << s;
        }
    }
    int file = open(ram_file.c_str(), O_RDWR | O_CREAT, 0600);
    CHECK(file >= 0 && !ftruncate(file, ram_bytes));
    auto *ram = static_cast<uint32_t *>(mmap(nullptr, ram_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0));
    CHECK(ram != MAP_FAILED);
    int ends[2];
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, ends));
    Qemu q;
    q.fd = ends[0];
    fcntl(ends[0], F_SETFD, FD_CLOEXEC);
    q.pid = fork();
    if (!q.pid) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        const std::string add = "socket,id=t,fd=" + std::to_string(ends[1]), backend = "memory-backend-file,id=m,share=on,size=128M,mem-path=" + ram_file;
        const std::string d0 = "if=none,id=d0,format=raw,file=" + other, d2 = "if=none,id=d2,format=raw,file=" + disk;
        execlp(program, program, "-machine", "virt,highmem=off,memory-backend=m", "-m", "128M", "-accel", "qtest", "-display", "none", "-nodefaults", "-object", backend.c_str(), "-chardev", add.c_str(),
               "-qtest", "chardev:t", "-qtest-log", "/dev/null", "-device", "ufs,serial=1,addr=1", "-drive", d0.c_str(), "-drive", d2.c_str(), "-device", "ufs-lu,drive=d0,lun=0", "-device", "ufs-lu,drive=d2,lun=2", nullptr);
        _exit(127);
    }
    close(ends[1]);
    /* PCI, and what Linux does before it hands over: controller on, link up. Test only: the driver can do neither */
    const uint64_t config = 0x3f000000ull + (1u << 15);
    printf("QEMU's PCI device: %08x\n", q.get(config));
    q.put(config + 0x10, 0x10000000);
    q.put(config + 4, 6);
    q.bar = 0x10000000;
    q.put(q.bar + 0x34, 1);
    CHECK(q.get(q.bar + 0x34) == 1);
    q.put(q.bar + 0x90, 0x16);
    printf("QEMU's controller: capabilities %08x, version %x, state %x\n", q.rd32(0), q.rd32(8), q.rd32(0x30));
    Host<Qemu> h;
    connect(h, q, ram + (1 << 20) / 4, 0x40000000ull + (1 << 20));
    if (const char *why = h.take_over([](uint32_t us) { usleep(us); })) {
        printf("%s\n", why);
        CHECK(!"QEMU's controller is not taken over");
    }
    CHECK(ask(h, 0, nop()).result == Result::Ok);
    const Answer flag = ask(h, 1, query(kReadFlag, 1, 0, 0));
    CHECK(flag.result == Result::Ok);
    CHECK(ask(h, 1, query(kReadDescriptor, 0, 0, 255)).result == Result::Ok);
    printf("storage: descriptor of %u bytes, %u units, version %02x%02x, fDeviceInit %u\n", h.answer_byte(1, 32), h.answer_byte(1, 32 + 6), h.answer_byte(1, 32 + 0x10), h.answer_byte(1, 32 + 0x11), flag.value);
    CHECK(ask(h, 1, query(kReadDescriptor, 2, 2, 64)).result == Result::Ok);
    uint64_t blocks = 0;
    for (uint32_t i = 0; i < 8; ++i) blocks = blocks << 8 | h.answer_byte(1, 32 + 0xb + i);
    printf("unit 2: on %u, blocks of 2^%u bytes, %llu of them\n", h.answer_byte(1, 32 + 3), h.answer_byte(1, 32 + 0xa), static_cast<unsigned long long>(blocks));
    CHECK(blocks << h.answer_byte(1, 32 + 0xa) == disk_bytes);
    const uint64_t to = 0x40000000ull + (4 << 20);
    const uint8_t *got = reinterpret_cast<uint8_t *>(ram) + (4 << 20);
    uint32_t pieces = 0;
    CHECK(h.piece(2, pieces, to, 32));
    Answer a = ask(h, 2, read_capacity(2), pieces);
    for (int i = 0; a.result == Result::Again && i < 3; ++i) a = ask(h, 2, read_capacity(2), pieces);
    printf("its capacity: overall %x, response %x, status %x, sense %x/%x/%x, missing %u: %llu blocks of %u\n", a.overall, a.response, a.status, a.sense, a.code, a.qualifier, a.missing, static_cast<unsigned long long>(be64(got)) + 1, be32(got + 8));
    CHECK(a.result == Result::Ok && be64(got) == blocks - 1 && be32(got + 8) == 4096);
    for (uint32_t first : {0u, 1u, 777u, uint32_t(blocks) - 256}) {
        pieces = 0;
        CHECK(h.piece(9, pieces, to + 256, 4096) && h.piece(9, pieces, to + (1 << 20), (1 << 20) - 4096));
        CHECK(ask(h, 9, read(2, first, 256, 1 << 20), pieces).result == Result::Ok);
        for (uint32_t i = 0; i < 1 << 20; ++i) CHECK(got[i < 4096 ? 256 + i : (1 << 20) + i - 4096] == Model::data(uint64_t{first} * 4096 + i));
    }
    pieces = 0;
    CHECK(h.piece(9, pieces, to, 4096));
    a = ask(h, 9, read(2, blocks, 1, 4096), pieces);
    CHECK(a.result == Result::Refused);
    printf("past the end: status %x, sense %x/%x\n", a.status, a.sense, a.code);
    for (uint32_t n = 0; n < h.slots; ++n) {
        pieces = 0;
        CHECK(h.piece(n, pieces, to + n * 8192, 8192) && h.issue(n, read(2, n * 5, 2, 8192), pieces));
    }
    for (uint32_t left = h.issued; left;) {
        const uint32_t now = h.ended();
        for (uint32_t n = 0; n < 32; ++n)
            if (now & 1u << n) {
                CHECK(h.answer(n).result == Result::Ok);
                for (uint32_t i = 0; i < 8192; ++i) CHECK(got[n * 8192 + i] == Model::data(n * 5ull * 4096 + i));
                h.release(n);
            }
        left = h.issued;
    }
    CHECK(h.events() & kDone);
    CHECK(h.stop([](uint32_t us) { usleep(us); }));
    kill(q.pid, SIGTERM);
    waitpid(q.pid, nullptr, 0);
    for (const std::string &name : {ram_file, disk, other}) unlink(name.c_str());
    rmdir(folder.c_str());
    printf("QEMU's controller: ok\n");
}

int main(int count, char **words) {
    the_list();
    the_source();
    the_model();
    if (count > 1) qemu(words[1]);
    printf("all ok\n");
}
