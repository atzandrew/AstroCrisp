// SPDX-License-Identifier: MIT
/* ufs_command.hpp and ufs_host.hpp on the computer: the list of commands, a model of the controller, and QEMU's controller.
 *   clang++ -std=c++20 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined ufs_test.cpp && ./a.out [qemu-system-aarch64] */
#include "ufs_host.hpp"
#include "ufs_clocks.hpp"
#include "ufs_partitions.hpp"
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <map>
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

/* What may change something, looked at apart from may_change(): macOS's partitions are the blocks 1000 to 1999 and 5000 to 5099 of unit 2 */
static const Window kOwn{2, {{1000, 2000}, {5000, 5100}}};
static bool harmless(const Upiu &u, bool starting) {
    const uint8_t *b = u.b, *c = b + 16;
    if (b[0] == 0x16) {
        uint8_t only[32] = {0x16};
        only[3] = b[3], only[5] = 0x81, only[12] = 6, only[13] = 1;
        return starting && !memcmp(only, b, 32);
    }
    if (b[0] != 1 || b[2] != 2) return false;
    uint8_t same[32] = {1, b[1], 2, b[3]};
    same[16] = c[0];
    if (c[0] == 0x35) return !b[1] && !memcmp(same, b, 32);
    if (c[0] != 0x2a || b[1] != 0x20) return false;
    const uint64_t first = uint64_t{c[2]} << 24 | c[3] << 16 | c[4] << 8 | c[5], n = c[7] * 256u + c[8];
    memcpy(same + 12, b + 12, 4), memcpy(same + 18, c + 2, 4), memcpy(same + 23, c + 7, 2);
    if (memcmp(same, b, 32) || !n || be32(b + 12) != n * 4096) return false;
    for (uint64_t i = first; i < first + n; ++i)
        if (!((i >= 1000 && i < 2000) || (i >= 5000 && i < 5100))) return false;
    return true;
}
static void the_changes() {
    unsigned let = 0, tried = 0;
    const auto look = [&](const Upiu &u) {
        for (int starting = 0; starting < 2; ++starting) {
            ++tried;
            CHECK(!may_change(u, Window{}, starting) || (starting && u.b[0] == 0x16));
            const bool ok = may_change(u, kOwn, starting);
            let += ok;
            CHECK(ok == harmless(u, starting) && !(ok && may_send(u)));
        }
    };
    /* Every place around the edges, with every length near them */
    for (uint32_t edge : {0u, 1000u, 2000u, 5000u, 5100u, 0xffffffffu})
        for (int d = -260; d <= 260; ++d)
            for (uint32_t n : {0u, 1u, 2u, 3u, 99u, 100u, 101u, 255u, 256u, 257u, 1000u, 1001u, 65535u}) look(write(2, edge + uint32_t(d), uint16_t(n)));
    for (int op = 0; op < 256; ++op)
        for (int unit = 0; unit < 256; ++unit)
            for (int flags : {0, 0x20, 0x40, 0x60}) {
                Upiu u = write(uint8_t(unit), 1000, 1);
                u.b[1] = uint8_t(flags), u.b[16] = uint8_t(op);
                look(u);
                u = synchronize(uint8_t(unit));
                u.b[1] = uint8_t(flags), u.b[16] = uint8_t(op);
                look(u);
            }
    for (int function = 0; function < 256; ++function)
        for (int op = 0; op < 256; ++op)
            for (int id = 0; id < 256; ++id) {
                Upiu u = query(uint8_t(op), uint8_t(id), 0, 0);
                u.b[5] = uint8_t(function);
                look(u);
            }
    std::mt19937_64 random(2);
    const Upiu good[] = {write(2, 1000, 1), write(2, 1744, 256), write(2, 5000, 100), synchronize(2), start_storage()};
    for (int i = 0; i < 10'000'000; ++i) {
        Upiu u = good[random() % std::size(good)];
        for (uint64_t changes = random() % 4; changes--;) u.b[random() % 32] = uint8_t(random() % 3 ? 1u << random() % 8 : random());
        look(u);
    }
    /* The link: nothing of the storage's side is ever set, and no command but these three and its start */
    for (uint32_t command = 0; command < 256; ++command)
        for (uint32_t attribute = 0; attribute < 65536; ++attribute)
            if (may_tell(command, attribute)) CHECK(command == 1 || command == 3 || (command == 0x16 && !attribute) || (command == 2 && attribute >= 0x155e));
    printf("changes: %u commands tried, %u let through, all inside\n", tried, let);
}

/* A partition table as on the Astro: many small ones, a large one, and macOS's two */
struct Table {
    static constexpr uint64_t kBlocks = 31240192;
    std::vector<uint8_t> first = std::vector<uint8_t>(kTableBytes), last = std::vector<uint8_t>(kSpareBytes);
    uint64_t spare = kBlocks - 5; /* the usual place; on the Astro it is kBlocks - 8 */
    Guid own[2]{{{1, 2, 3, 200}}, {{9, 8, 7, 201}}};
    static void num(uint8_t *p, uint64_t v, int n) { for (int i = 0; i < n; ++i) p[i] = uint8_t(v >> 8 * i); }
    uint8_t *entry(int i) { return first.data() + 4096 + i * 128; }
    void put(int i, const uint8_t *type, Guid number, uint64_t from, uint64_t to) {
        memcpy(entry(i), type, 16), memcpy(entry(i) + 16, number.b, 16), num(entry(i) + 32, from, 8), num(entry(i) + 40, to, 8);
    }
    static void header(uint8_t *h, const uint8_t *entries, uint64_t at, uint64_t other, uint64_t entries_at) {
        memcpy(h, "EFI PART", 8), num(h + 8, 0x10000, 4), num(h + 12, 92, 4), num(h + 24, at, 8), num(h + 32, other, 8), num(h + 40, 6, 8), num(h + 48, kBlocks - 9, 8);
        memset(h + 56, 0x5a, 16), num(h + 72, entries_at, 8), num(h + 80, 128, 4), num(h + 84, 128, 4);
        num(h + 88, crc32(entries, 128 * 128), 4), num(h + 16, 0, 4), num(h + 16, crc32(h, 92), 4);
    }
    void seal() {
        uint8_t *const copy = last.data() + (spare - (kBlocks - 8)) * 4096;
        memcpy(copy, entry(0), 128 * 128);
        header(first.data(), entry(0), 1, kBlocks - 1, 2);
        header(last.data() + 7 * 4096, copy, kBlocks - 1, 1, spare);
    }
    Table() {
        const uint8_t linux_type[16] = {0xaf, 0x3d, 0xc6, 0x0f};
        for (int i = 0; i < 57; ++i) put(i, linux_type, {{uint8_t(i + 1), 77}}, 8 + uint64_t(i) * 1000, 8 + uint64_t(i) * 1000 + 999);
        put(57, kApfs.b, own[0], 10'000'000, 19'999'999);
        put(60, kSystemContainer.b, own[1], 20'000'000, 20'524'287);
        seal();
    }
    const char *find(Window &w, uint32_t count = 2) { return find_own(first.data(), last.data(), kBlocks, 2, own, count, w); }
};
static void the_table(const char *real) {
    CHECK(crc32(reinterpret_cast<const uint8_t *>("123456789"), 9) == 0xcbf43926u);
    Window w;
    Table t;
    CHECK(!t.find(w) && w.unit == 2 && w.spans[0].first == 10'000'000 && w.spans[0].end == 20'000'000 && w.spans[1].first == 20'000'000 && w.spans[1].end == 20'524'288);
    CHECK(!w.holds(2, 9'999'999, 1) && !w.holds(2, 20'524'288, 1) && !w.holds(1, 10'000'000, 1) && w.holds(2, 19'999'999, 1));
    CHECK(!t.find(w, 1) && !w.spans[1].end && !w.holds(2, 20'000'000, 1));
    CHECK(t.find(w, 0) && t.find(w, 3) && !w.open());
    const auto refused = [&](auto change, bool seal = true) {
        Table bad;
        change(bad);
        if (seal) bad.seal();
        w = kOwn;
        const char *why = bad.find(w);
        CHECK(why && !w.open() && !w.holds(2, 1000, 1));
        return std::string(why);
    };
    printf("tables that are refused: %s; ", refused([](Table &b) { b.own[0].b[5] = 1; }).c_str());
    printf("%s; ", refused([](Table &b) { b.own[0] = {{30, 77}}; }).c_str()); /* the name of somebody else's partition */
    printf("%s; ", refused([](Table &b) { Table::num(b.entry(57) + 32, 50'000, 8); }).c_str());
    printf("%s; ", refused([](Table &b) { Table::num(b.entry(60) + 40, Table::kBlocks - 5, 8); }).c_str());
    printf("%s; ", refused([](Table &b) { memcpy(b.entry(60) + 16, b.own[0].b, 16); }).c_str());
    printf("%s\n", refused([](Table &b) { b.own[1] = b.own[0]; }).c_str());
    for (size_t at = 0; at < 92; ++at) refused([&](Table &b) { b.first[at] ^= 4; }, false), refused([&](Table &b) { b.last[7 * 4096 + at] ^= 4; }, false);
    for (size_t at = 4096; at < 5 * 4096; at += 13) refused([&](Table &b) { b.first[at] ^= 1; }, false), refused([&](Table &b) { b.last[at + 2 * 4096] ^= 1; }, false);
    for (uint64_t place = Table::kBlocks - 12; place < Table::kBlocks; ++place) { /* the entries of the second copy at other places */
        Table other;
        if (place >= Table::kBlocks - 8 && place <= Table::kBlocks - 5) {
            other.spare = place;
            other.last.assign(kSpareBytes, 0);
            other.seal();
            CHECK(!other.find(w));
        } else {
            Table::num(other.last.data() + 7 * 4096 + 72, place, 8);
            CHECK(other.find(w) && !w.open());
        }
    }
    refused([](Table &b) { b.spare = Table::kBlocks - 8; Table::num(b.entry(60) + 40, Table::kBlocks - 8, 8); });
    if (!real) return;
    /* The Astro's own table, if somebody has a copy of its start: whole, and nothing in it is macOS's */
    std::ifstream f(real, std::ios::binary);
    std::vector<uint8_t> begin(6 * 4096), h(4096);
    CHECK(f.read(reinterpret_cast<char *>(begin.data()), ssize_t(begin.size())));
    const uint64_t blocks = le64(begin.data() + 4096 + 32) + 1;
    CHECK(good_header(begin.data() + 4096, begin.data() + 8192, 1, blocks - 1, 2));
    printf("the real table is whole, of %llu blocks\n", static_cast<unsigned long long>(blocks));
}

/* The clocks: from the Astro's values while the storage rests to those while it is busy, one after the other from the source on */
struct Clocks {
    uint32_t pll = 0x3e0, power = 2, switches = 0x86860202, gates = 0x10002900;
    int broken = 0;
    struct Block {
        Clocks *c;
        int which;
        uint32_t rd32(uint32_t at) const {
            if (which == 0) { CHECK(at == 0xd0); return c->switches; }
            if (which == 1) { CHECK(at == 0x350 || at == 0x354 || at == 0x35c); return at == 0x350 ? c->pll : at == 0x354 ? 0x031d89d8 : c->power; }
            CHECK(at == 0xac);
            return c->gates;
        }
        void wr32(uint32_t at, uint32_t v) const {
            if (which == 0) {
                CHECK(at == 0xd8 && v == 0x80800000 && c->pll == 0x3e1 && c->power == 1);
                if (c->broken != 2) c->switches &= ~v;
            } else if (which == 1) {
                CHECK(at == 0x350 || at == 0x35c); /* never its frequency */
                if (at == 0x35c) {
                    CHECK((v & ~3u) == 0 && (v != 1 || c->power == 3 || c->power == 1));
                    c->power = v;
                } else {
                    CHECK(v == 0x3e1 && c->power == 1);
                    if (c->broken != 1) c->pll = v;
                }
            } else {
                CHECK(at == 0xa8 && v == 0x30002800 && !(c->switches & 0x80800000));
                if (c->broken != 3) c->gates &= ~v;
            }
        }
    };
    const char *on() {
        Block top{this, 0}, plls{this, 1}, infra{this, 2};
        return clocks_on(top, plls, infra, [](uint32_t) {});
    }
};
static void the_clocks() {
    Clocks c;
    CHECK(!c.on() && c.pll == 0x3e1 && c.power == 1 && c.switches == 0x06060202 && c.gates == 0x100);
    CHECK(!c.on());
    for (int broken = 1; broken <= 3; ++broken) {
        Clocks b;
        b.broken = broken;
        CHECK(b.on());
    }
    Clocks other;
    other.switches = 0x81860202;
    CHECK(other.on() && other.pll == 0x3e0 && other.gates == 0x10002900); /* nothing touched */
    printf("clocks: ok\n");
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
    CHECK(times(host, "write(kDoorbell") == 1 && times(host, "wr32(") == 1 + 2); /* once in a comment, and the reference clock */
    CHECK(times(host, "write(kLink,") == 1 && times(host, "starting = true;") == 1 && times(driver, "host.window)") == 1);
    const size_t issue = host.find("bool issue("), check = host.find("if (!may_send(u) && !may_change(u, window, starting)) return false;"), bell = host.find("write(kDoorbell");
    CHECK(issue < check && check < bell);
    const std::string clocks = text("ufs_clocks.hpp");
    CHECK(times(clocks, "wr32(") == 2 && times(clocks, "top.wr32(kSwitchesClear, kStopped)") == 1 && times(clocks, "infra.wr32(kGatesClear, kNeeded)") == 1 && times(clocks, "pll_on(") == 1);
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
    /* What start() needs, only with "able": UniPro, the reset pin, the storage's own start, and what has been written */
    bool able = false, pin = true, was_reset = false, waits = false;
    int link_starts = 0, link_fails = 0, init_polls = 0, resets = 0, speed = 0;
    uint32_t argument[3]{}, own_clock = 0;
    std::map<uint32_t, uint32_t> attributes;
    std::map<uint64_t, uint8_t> cache, kept; /* the first byte of each block written: in its cache, and safe */
    void reset(bool high) {
        CHECK(able);
        if (!high) was_reset = true, cache.clear(), ++resets;
        pin = high;
    }
    void tell(uint32_t command) {
        CHECK(able && hce && !(hcs & 1u << 31));
        const uint32_t attribute = argument[0] >> 16;
        CHECK(!(argument[0] & 0xffff) && (command == 0x16 || attribute));
        uint32_t result = 0;
        is |= 1u << 10;
        if (command == 0x16) {
            CHECK(pin && attributes.count(0xd0a8) && !attributes[0xd0a8] && attributes.count(0x155e));
            if (link_fails) --link_fails, result = 1;
            else if (++link_starts >= 2) hcs |= 0xf, asleep = 0, waits = was_reset;
            else hcs |= 1;
        } else if (command == 2) {
            attributes[attribute] = argument[2];
            if (attribute == 0x1571) {
                CHECK(argument[2] == 0x11 && attributes[0x1568] == 3 && attributes[0x1583] == 3 && attributes[0x1560] == 2 && attributes[0x1580] == 2 && attributes[0x156a] == 2);
                CHECK(!waits && !idle);
                speed = 3, is |= 1u << 4, hcs = (hcs & ~0x700u) | 0x100;
            }
        } else {
            CHECK(command == 1 || command == 3);
            argument[2] = attribute == 0x1561 || attribute == 0x1581 ? 2 : attribute == 0x1587 ? (command == 3 ? 4 : 3) : attributes.count(attribute) ? attributes[attribute] : attribute == 0xd0a6 ? 0x40 : 0;
        }
        argument[1] = result;
    }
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
        case 0x94: case 0x98: case 0x9c: return argument[(r - 0x94) / 4];
        case 0x140: return own_clock;
        default: return 0;
        }
    }
    void wr32(uint32_t r, uint32_t v) {
        switch (r) {
        case 0x20: is &= ~v; break;
        case 0x24: ie = v; break;
        case 0x18: idle = v; break;
        case 0x34:
            CHECK(!v || (able && own_clock & 0x80));
            hce = v, bell = hidden = 0, run = 0;
            if (able) hcs = v ? 8 : 0, link_starts = 0, speed = 0, attributes.clear(), is = 0;
            break;
        case 0x90: tell(v); break;
        case 0x94: case 0x98: case 0x9c: CHECK(able); argument[(r - 0x94) / 4] = v; break;
        case 0x140: CHECK(able); own_clock = v; break;
        case 0x50: CHECK(!run && !(v & 1023)); low = v; break;
        case 0x54: CHECK(!run); high = v; break;
        case 0x58: CHECK(run && hce && v && !(v & (v - 1)) && !(bell & v)); bell |= v, hidden |= v; if (!held) serve(); break;
        case 0x60: CHECK(!v || (!asleep && (hcs & 0xf) == 0xf)); run = v; break;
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
        const uint8_t *u = at(ucd, 32);
        uint8_t *a = at(ucd + (d[6] >> 16) * 4, (d[6] & 0xffff) * 4);
        Upiu sent;
        memcpy(sent.b, u, 32);
        CHECK(u[3] == n && (known(sent) || harmless(sent, true)));
        CHECK(direction == (u[0] == 1 && u[1] & 0x20 ? 1u : u[0] == 1 && u[1] & 0x40 ? 2u : 0u));
        if (waits) CHECK(u[0] == 0 || u[0] == 0x16); /* not started: no SCSI yet */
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
            if (u[12] == 6) {
                CHECK(waits);
                init_polls = 3;
            }
            if (u[12] == 5) {
                a[23] = u[13] == 1 && !init_polls ? 0 : 1;
                if (init_polls && !--init_polls) waits = false;
            }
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
            } else if (u[16] == 0x2a) {
                const uint64_t first = be32(u + 18), blocks = uint32_t(u[23] << 8 | u[24]);
                std::vector<uint8_t> data;
                const uint32_t *p = reinterpret_cast<uint32_t *>(at(ucd + (d[7] >> 16) * 4, (d[7] & 0xffff) * 16));
                for (uint32_t i = 0; i < (d[7] & 0xffff); ++i, p += 4) {
                    const uint32_t bytes = (p[3] & 0x3ffff) + 1;
                    const uint8_t *from = at(uint64_t{p[1]} << 32 | p[0], bytes);
                    data.insert(data.end(), from, from + bytes);
                }
                CHECK(data.size() == blocks * 4096);
                for (uint64_t i = 0; i < blocks; ++i) cache[first + i] = data[i * 4096];
                const_cast<uint32_t *>(d)[2] = 0;
                bell &= ~(1u << n);
                return;
            } else if (u[16] == 0x35) {
                for (auto &[block, byte] : cache) kept[block] = byte;
                cache.clear();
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
    CHECK(!h.window.open() && m.kept.empty() && m.cache.empty());
    printf("model: ok, %u commands\n", m.commands);
}

/* From nothing, writing, and after a fault */
static void the_start() {
    Model m;
    Host<Model> h;
    connect(h, m, m.ram.data(), kBase);
    h.mediatek = true;
    m.able = true, m.hce = m.run = m.hcs = m.ie = 0, m.bell = 0;
    const auto pin = [&](bool high) { m.reset(high); };
    CHECK(h.take_over(no_wait));
    CHECK(!h.issue(0, start_storage(), 0)); /* only while starting */
    const char *why = h.start(no_wait, pin);
    if (why) printf("%s\n", why);
    CHECK(!why && !h.starting && h.gear == 3 && h.lanes == 2 && m.speed == 3 && m.resets == 1 && !m.waits && m.ie == kWanted && m.idle == kSleepAfter && !h.issued);
    CHECK(m.attributes[0xd0a6] == 0xd && !m.attributes[0xd0a8]);
    CHECK(!h.issue(0, start_storage(), 0) && !h.tell(kSet, kPowerDown, *new uint32_t(1), no_wait));
    /* Writing: nowhere, then only inside */
    const uint64_t from = kBase + kMemory + 4096;
    const auto put = [&](uint32_t slot, uint32_t first, uint16_t blocks, uint32_t bytes) {
        uint32_t pieces = 0;
        CHECK(h.piece(slot, pieces, from, bytes));
        return h.issue(slot, write(2, first, blocks), pieces);
    };
    memset(m.at(from, 1 << 20), 0x77, 1 << 20);
    CHECK(!put(4, 1000, 1, 4096) && !h.issue(4, synchronize(2), 0));
    h.window = kOwn;
    CHECK(!put(4, 999, 1, 4096) && !put(4, 2000, 1, 4096) && !put(4, 1900, 101, 101 * 4096));
    CHECK(!put(4, 1000, 2, 4096) && !put(4, 1000, 1, 8192) && !h.issue(4, write(2, 1000, 1), 0)); /* the pieces have to fit */
    CHECK(put(4, 1000, 2, 8192) && put(5, 1744, 256, 1 << 20));
    CHECK(h.answer(4).result == Result::Ok && h.answer(5).result == Result::Ok);
    h.release(4), h.release(5);
    CHECK(m.cache.size() == 258 && m.cache.at(1001) == 0x77 && m.kept.empty());
    CHECK(ask(h, 4, synchronize(2)).result == Result::Ok && m.kept.size() == 258 && m.cache.empty());
    /* A fault with two commands under way. The pieces in their slots stay, so they can be sent again */
    m.held = 1;
    CHECK(put(0, 1100, 1, 4096) && put(7, 1101, 1, 4096));
    const uint32_t open = h.issued;
    m.held = 0, m.link_fails = 2;
    CHECK(!h.start(no_wait, pin) && !h.issued && m.resets == 2 && !m.kept.count(1100) && !m.cache.count(1100));
    CHECK(open == 0x81 && h.issue(0, write(2, 1100, 1), 1) && h.issue(7, write(2, 1101, 1), 1));
    CHECK(h.answer(0).result == Result::Ok && h.answer(7).result == Result::Ok && m.cache.size() == 2 && m.cache.at(1100) == 0x77);
    h.release(0), h.release(7);
    /* A link that never comes up ends with the controller off, and without an end the storage's start does so, too */
    m.link_fails = 1000;
    CHECK(h.start(no_wait, pin) && !m.hce && !h.starting);
    m.link_fails = 0, m.held = 1;
    CHECK(h.start(no_wait, pin) && !m.hce && !h.starting && !h.issued);
    printf("start and writing in the model: ok\n");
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
    printf("QEMU's controller: capabilities %08x, version %x, state %x\n", q.rd32(0), q.rd32(8), q.rd32(0x30));
    Host<Qemu> h;
    connect(h, q, ram + (1 << 20) / 4, 0x40000000ull + (1 << 20));
    const auto sleep = [](uint32_t us) { usleep(us); };
    CHECK(h.take_over(sleep)); /* it is off */
    h.mediatek = true; /* QEMU takes the settings of the link, too: one lane, gear 4 */
    if (const char *why = h.start(sleep, [](bool) {})) {
        printf("%s\n", why);
        CHECK(!"QEMU's controller does not start");
    }
    printf("started from nothing, state %x, gear %u, lanes %u\n", q.rd32(0x30), h.gear, h.lanes);
    CHECK(!h.take_over(sleep)); /* and now it runs */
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
    /* Writing, also over a start after it, and what QEMU then has in its files */
    h.window = {2, {{1000, 2000}, {5000, 5100}}};
    auto *mine = reinterpret_cast<uint8_t *>(ram) + (4 << 20);
    for (uint32_t i = 0; i < 1 << 20; ++i) mine[i] = uint8_t(i * 7 + i / 4096);
    const auto put = [&](uint32_t first, uint16_t n) {
        uint32_t count = 0;
        CHECK(h.piece(9, count, to, n * 4096u));
        return h.issue(9, write(2, first, n), count);
    };
    CHECK(!put(999, 1) && !put(2000, 1) && !put(5099, 2));
    CHECK(put(1744, 256));
    while (!h.ended()) usleep(100);
    CHECK(h.answer(9).result == Result::Ok);
    h.release(9);
    CHECK(put(5000, 100));
    while (!h.ended()) usleep(100);
    CHECK(h.answer(9).result == Result::Ok);
    h.release(9);
    CHECK(ask(h, 3, synchronize(2)).result == Result::Ok);
    CHECK(!h.start(sleep, [](bool) {}));
    std::ifstream after(disk, std::ios::binary);
    std::vector<uint8_t> all(disk_bytes);
    CHECK(after.read(reinterpret_cast<char *>(all.data()), disk_bytes));
    for (uint64_t i = 0; i < disk_bytes; ++i) {
        const uint64_t block = i / 4096;
        const bool a1 = block >= 1744 && block < 2000, b1 = block >= 5000 && block < 5100;
        const uint64_t k = i - (a1 ? 1744 : 5000) * 4096ull;
        CHECK(all[i] == (a1 || b1 ? uint8_t(k * 7 + k / 4096) : Model::data(i)));
    }
    printf("written and read back: only what was meant has changed\n");
    CHECK(h.stop([](uint32_t us) { usleep(us); }));
    kill(q.pid, SIGTERM);
    waitpid(q.pid, nullptr, 0);
    for (const std::string &name : {ram_file, disk, other}) unlink(name.c_str());
    rmdir(folder.c_str());
    printf("QEMU's controller: ok\n");
}

/* All, or with PART=lists, changes, rest or qemu only one part, so that they can run side by side */
int main(int count, char **words) {
    const char *const only = getenv("PART");
    const auto part = [&](const char *name) { return !only || !strcmp(only, name); };
    if (part("lists")) the_list(), the_source();
    if (part("changes")) the_changes();
    if (part("rest")) the_clocks(), the_table(count > 2 ? words[2] : nullptr), the_model(), the_start();
    if (part("qemu") && count > 1) qemu(words[1]);
    printf("all ok\n");
}
