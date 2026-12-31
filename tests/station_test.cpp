// SPDX-License-Identifier: MIT
/* kext/astro_connac.cpp and astro_station.cpp against a chip and an access point that are only played here. Shows that the parts fit together,
 * not that the real chip agrees:  clang++ -std=c++20 -Wall -Wextra -Ikext tests/station_test.cpp kext/astro_connac.cpp kext/astro_station.cpp */
#include "astro_station.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
using namespace astro::connac;
using V = std::vector<uint8_t>;

static uint8_t *chip, *ram, *emi;
static uint32_t &reg(uint32_t at) { return *reinterpret_cast<uint32_t *>(chip + at); }
static uint32_t &at(uint32_t pa) { return *reinterpret_cast<uint32_t *>(ram + (pa - uint32_t(kDmaPa))); }
static uint64_t now = 1;
static bool hold_scan;
static uint8_t own_slot = 0xFF; /* where our address was put */
static bool peer_known;
static uint8_t scan_number;
static unsigned rxn[2], txn[4], commands[256], sent_data, sent_deauth, auth_seen, silent_auth, beacons;
static uint64_t pn = 0;
static bool encrypted_seen, blocks_seen;
static uint8_t peer_kinds, radio[22];
static V last_ethernet, last_managed, last_request;
static uint8_t last_key[64], last_mode;
static bool managed_secret;
static V beacon_more; /* for tests/link_test.cpp, which plays more of the access point */
static void (*on_exchange)(const V &body);
static void (*on_data)(const V &frame);
static const uint8_t kMac[6] = {2, 0, 0, 0, 0, 1}, kAp[6] = {2, 0, 0, 0, 0, 2}, kFar[6] = {2, 0, 0, 0, 0, 3};
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static void push(unsigned ring, V v) {
    const uint32_t r = 0x4400u + 0x10u * ring, d = reg(r) + 16u * rxn[ring];
    CHECK(!(at(d + 4) >> 31));
    memcpy(ram + (at(d) - uint32_t(kDmaPa)), v.data(), v.size());
    at(d + 4) = 1u << 31 | uint32_t(v.size()) << 16;
    rxn[ring] = (rxn[ring] + 1) % reg(r + 4);
}
static void put(V &v, uint32_t i, uint32_t w) { memcpy(v.data() + i, &w, 4); }
static void event(uint8_t id, uint8_t seq, V data, bool loading) {
    const uint32_t head = loading ? 28 : 32;
    V v(head);
    put(v, 0, 7u << 29 | uint32_t(head + data.size()));
    v[24] = id, v[25] = seq;
    v.insert(v.end(), data.begin(), data.end());
    push(1, v);
}
/* secret: decrypted by the chip, CCMP. The number of the packet goes into the group of 16 bytes for it */
static void air(const V &frame, unsigned ring, bool secret, bool group = false, uint64_t number = 0, unsigned cipher = 4, unsigned part = 0) {
    V v(20);
    uint32_t w0 = 2u << 29 | 1u << 27;
    if (secret) {
        w0 |= 1u << 25;
        V n(16);
        for (unsigned i = 0; i < 6; ++i) n[i] = uint8_t(number >> 8 * i); /* the lowest first, as MediaTek's driver reads it */
        v.insert(v.end(), n.begin(), n.end());
    }
    V signal(24);
    signal[12] = 220 - 2 * 60;
    v.insert(v.end(), signal.begin(), signal.end());
    v.push_back(0), v.push_back(0);
    v.insert(v.end(), frame.begin(), frame.end());
    put(v, 0, w0 | uint32_t(v.size()));
    put(v, 4, 1u << 22 | 6u << 8 | (group ? 2u : 1u) << 1 | (group ? 1u << 6 : 0u) | part << 24);
    put(v, 8, (secret ? cipher << 12 : 0u) | (frame[0] == 0x88 ? (frame[24] & 15u) << 8 : 0u));
    push(ring, v);
}
static V management(uint8_t type, V body) {
    V f(24);
    f[0] = type;
    memcpy(&f[4], kMac, 6), memcpy(&f[10], kAp, 6), memcpy(&f[16], kAp, 6);
    f.insert(f.end(), body.begin(), body.end());
    return f;
}
static V wireless(const V &e, bool group) {
    V f(24);
    f[0] = 0x08, f[1] = 0x42;
    memset(&f[4], 0xFF, 6);
    if (!group) memcpy(&f[4], kMac, 6);
    memcpy(&f[10], kAp, 6), memcpy(&f[16], kFar, 6);
    const uint8_t snap[] = {0xAA, 0xAA, 3, 0, 0, 0};
    f.insert(f.end(), snap, snap + 6);
    f.insert(f.end(), e.begin() + 12, e.end());
    return f;
}
/* With WMM's two bytes, and a number */
static V in_block(const V &e, uint32_t sequence, uint8_t tid) {
    V f = wireless(e, false);
    f[0] = 0x88;
    f[22] = uint8_t(sequence << 4), f[23] = uint8_t(sequence >> 4);
    f.insert(f.begin() + 24, {tid, 0});
    return f;
}
/* One of several in a frame that the chip has taken apart */
static V of_several(const V &e, uint32_t sequence, uint8_t tid) {
    V f = in_block(e, sequence, uint8_t(tid | 0x80));
    f.insert(f.begin() + 26, e.begin(), e.begin() + 12);
    f.insert(f.begin() + 38, {uint8_t((e.size() - 6) >> 8), uint8_t(e.size() - 6)});
    return f;
}
/* The chip is done with these: 8 bytes, 4 for each, and up to the next 8 */
static std::vector<uint16_t> waiting;
static unsigned per_notice = 1;
static void notice(size_t most = 127) { /* its count has 7 bits */
    const std::vector<uint16_t> rest(waiting.begin() + long(std::min(most, waiting.size())), waiting.end());
    waiting.resize(waiting.size() - rest.size());
    const uint32_t bytes = 8u + 4u * uint32_t(waiting.size());
    V n((bytes + 7u) & ~7u);
    put(n, 0, 6u << 29 | uint32_t(waiting.size()) << 16 | bytes);
    n[6] = 1;
    for (size_t i = 0; i < waiting.size(); ++i) put(n, uint32_t(8 + 4 * i), waiting[i] | 1u << 16);
    waiting = rest;
    push(1, n);
}
static void firmware(unsigned ring, const uint8_t *p, uint32_t length) {
    uint32_t w0, w1;
    memcpy(&w0, p, 4), memcpy(&w1, p + 4, 4);
    const auto told = [&](uint8_t packet) { /* sent: acknowledged with the second try */
        if (packet) event(0x0F, 0, {packet, 0, 0, 0, 4, 2, 0, 0}, false);
    };
    if (ring == 0) {
        const uint8_t *t = p + 32;
        uint32_t from, w3;
        memcpy(&from, t + 8, 4), memcpy(&w3, p + 12, 4);
        const uint16_t token = uint16_t(t[0] | t[1] << 8), bytes = uint16_t(t[12] | t[13] << 8);
        CHECK(token & 0x8000 && bytes & 0x8000 && length == 64 && (w0 & 0xFFFF) == 32u + (bytes & 0x7FFFu));
        const uint8_t *f = ram + (from - uint32_t(kDmaPa));
        last_ethernet.assign(f, f + (bytes & 0x7FFF));
        encrypted_seen = w3 >> 1 & 1;
        CHECK(w1 >> 26 == own_slot);
        CHECK(p[20] || !(last_ethernet[12] == 0x88 && last_ethernet[13] == 0x8E));
        told(p[20]);
        if (on_data) on_data(last_ethernet);
        blocks_seen = !(p[8 + 3] >> 5 & 1);
        ++sent_data;
        waiting.push_back(uint16_t(token & 0x7FFF));
        if (waiting.size() >= per_notice) notice();
        return;
    }
    if (ring == 3 && (w1 >> 13 & 3) == 2) { /* 802.11 */
        const uint8_t *f = p + 32;
        CHECK(!memcmp(f + 4, kAp, 6) && !memcmp(f + 10, kMac, 6));
        uint32_t w3;
        memcpy(&w3, p + 12, 4);
        last_managed.assign(f, f + length - 32);
        managed_secret = w3 >> 1 & 1;
        CHECK(managed_secret == !!(f[1] & 0x40));
        CHECK(w1 >> 26 == own_slot && peer_known && p[20] && p[21] == 2);
        told(p[20]);
        if (f[0] == 0xB0 && f[24] == 3) {
            ++auth_seen;
            if (on_exchange) on_exchange(V(f + 24, f + length - 32));
        } else if (f[0] == 0xB0) {
            if (auth_seen++ >= silent_auth) air(management(0xB0, {0, 0, 2, 0, 0, 0}), 1, false);
        } else if (f[0] == 0x00) {
            last_request = last_managed;
            const Bytes all{f + 28, length - 32 - 28}, e = element(all, 0), s = element(all, 48);
            CHECK(e.length == 6 && !memcmp(e.data + 2, "test", 4) && s.length == 22);
            air(management(0x10, {0x11, 0, 0, 0, 1, 0xC0}), 1, false);
        } else if (f[0] == 0xC0) ++sent_deauth;
        return;
    }
    const uint8_t id = p[36], seq = p[39];
    const uint8_t *m = p + 64;
    if (ring == 2) {
        if (id == 0) return;
        if (id == 2) reg(0xC1140) = 6;
        event(0, seq, {0, 0, 0, 0}, true);
        return;
    }
    ++commands[id];
    if (id == 0x07) memcpy(last_key, m, 64);
    if (id == 0x12) last_mode = m[53];
    if (id == 0x11) own_slot = m[1] ? m[3] : 0xFF;
    if (id == 0x13) peer_known = true;
    if (id == 0x14) peer_known = false;
    if (id == 0x13) peer_kinds = m[13];
    if (id == 0x12 && !m[1]) memcpy(radio, m + 68, 22);
    if (id == 0x1C) CHECK(m[10] == 4 && (m[2] ? !m[3] : m[3])); /* any radio; the release says only whose it was */
    if (id == 0x12) CHECK(m[90] == 4);
    if (id == 0x1C && !m[2]) event(0x10, 0, {0, m[1], 0, m[3], 0, 0, 0, 0}, false);
    if (id == 0x03) {
        V b(12);
        b[8] = 100, b[10] = 0x11;
        const uint8_t ies[] = {0, 4, 't', 'e', 's', 't', 1, 2, 0x82, 0x0C, 3, 1, 6};
        b.insert(b.end(), ies, ies + sizeof(ies));
        b.insert(b.end(), beacon_more.begin(), beacon_more.end());
        air(management(0x80, b), 1, false);
        scan_number = m[0];
        if (!hold_scan) event(0x0D, 0, {scan_number, 0, 0, 0}, false);
    }
}
static void run() {
    static const uint32_t regs[] = {0x4300, 0x4310, 0x4330, 0x43F0};
    for (unsigned n = 0; n < 4; ++n)
        while (reg(regs[n] + 4) && txn[n] != reg(regs[n] + 8)) {
            const uint32_t d = reg(regs[n]) + 16 * txn[n], length = at(d + 4) >> 16 & 0x3FFF;
            firmware(n, ram + (at(d) - uint32_t(kDmaPa)), length);
            at(d + 4) |= 1u << 31;
            txn[n] = (txn[n] + 1) % 32;
        }
}
static V got, told;
static unsigned begun;
static unsigned got_count;
int main() {
    chip = (uint8_t *)calloc(1, kChipBytes), ram = (uint8_t *)calloc(1, kDmaBytes), emi = (uint8_t *)calloc(1, kEmiBytes);
    reg(0xC1140) = 2;
    static Wifi w(Host{(uintptr_t)chip, (uintptr_t)emi, (uintptr_t)ram, [](uint32_t us) { now += us, run(); }, [] { return 0u; }, [](uint32_t, uint32_t us) { run(), now += us; },
                       [](const char *f, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e) { printf(f, a, b, c, d, e); }});
    V image(64 + 40 + 36);
    put(image, 64 + 20, 64);
    image[64 + 40 + 2] = 1;
    CHECK(w.start(image.data(), image.size()));
    V own(4096);
    memcpy(&own[4], kMac, 6);
    CHECK(w.configure(own.data()));
    static Station s(w, [] { return now; }, [](void *, const uint8_t *f, uint32_t n) { got.assign(f, f + n), ++got_count; }, [](void *, const Event &e) {
        Network n;
        CHECK(Wifi::network(e, n) && !strcmp((char *)n.name, "test") && n.dbm == -60);
        ++beacons; }, nullptr, [](void *, unsigned what, Bytes b) {
        if (what == 1) ++begun;
        else told.assign(b.data, b.data + b.length); });
    const auto turn = [&](unsigned n = 6) { while (n--) run(), s.poll(1000); };
    CHECK(s.scan(nullptr));
    turn();
    CHECK(!s.scanning() && beacons == 1 && commands[0x11] == 1);

    /* The end of a stopped scan comes when the next one runs: that is not its end */
    hold_scan = true;
    CHECK(s.scan(nullptr));
    turn(), s.stop_scan();
    const uint8_t stopped = scan_number;
    CHECK(s.scan(nullptr));
    turn(), event(0x0D, 0, {stopped, 0, 0, 0}, false), turn();
    CHECK(s.scanning() && scan_number != stopped);
    event(0x0D, 0, {scan_number, 0, 0, 0}, false), turn();
    CHECK(!s.scanning());
    hold_scan = false;

    const uint8_t ies[] = {1, 4, 0x82, 0x84, 0x0C, 0x6C}, rsn[22] = {48, 20, 1, 0, 0, 0xF, 0xAC, 4, 1, 0, 0, 0xF, 0xAC, 4, 1, 0, 0, 0xF, 0xAC, 2, 0, 0};
    Station::Target t{};
    memcpy(t.bssid, kAp, 6);
    t.channel = 6, t.name = (const uint8_t *)"test", t.name_length = 4, t.capabilities = 0x11, t.beacon_interval = 100, t.elements = {ies, 6}, t.rsn = {rsn, 22};
    silent_auth = 2; /* the first two get lost */
    CHECK(s.join(t));
    for (unsigned i = 0; i < 900 && s.state() != Station::State::Up; ++i) turn(1);
    CHECK(s.state() == Station::State::Up && auth_seen == 3);

    V login(60), plain(98);
    memcpy(&login[0], kAp, 6), memcpy(&login[6], kMac, 6), login[12] = 0x88, login[13] = 0x8E;
    memcpy(&plain[0], kFar, 6), memcpy(&plain[6], kMac, 6), plain[12] = 8, plain[20] = 0x5A;
    CHECK(s.send(plain.data(), 98) == Wifi::Sent::No && s.send(login.data(), 60) == Wifi::Sent::Yes);
    turn();
    CHECK(sent_data == 1 && last_ethernet == login && !encrypted_seen);
    air(wireless(login, false), 0, false), turn();
    CHECK(got_count == 1 && got.size() == 60 && got[12] == 0x88);
    air(wireless(plain, false), 0, false), turn();
    CHECK(got_count == 1); /* not encrypted: refused */
    const uint8_t key[16] = {1};
    CHECK(s.key(true, 0, key, 0) && s.key(false, 1, key, 7));
    for (unsigned i = 0; i < 400; ++i) { /* more than there are tokens */
        CHECK(s.send(plain.data(), 98) == Wifi::Sent::Yes);
        turn(2);
        air(wireless(plain, false), 0, true, false, ++pn), turn(1);
    }
    CHECK(!w.sending()); /* every buffer is back */
    CHECK(sent_data == 401 && encrypted_seen && last_ethernet == plain && got_count == 401 && got.size() == 98 && got[20] == 0x5A && !memcmp(&got[6], kFar, 6));
    /* Two, and many, in one notice */
    for (const unsigned many : {2u, 40u}) {
        per_notice = many;
        for (unsigned i = 0; i < 10u * many; ++i) { CHECK(s.send(plain.data(), 98) == Wifi::Sent::Yes); turn(1); }
        CHECK(waiting.empty() && !w.sending());
    }
    /* None comes back: refused after the last buffer, and goes on with the notices */
    per_notice = 1000;
    for (unsigned i = 0; i < 128u; ++i) { CHECK(s.send(plain.data(), 98) == Wifi::Sent::Yes); turn(1); }
    CHECK(s.send(plain.data(), 98) == Wifi::Sent::Full && waiting.size() == 128u);
    notice(), notice(), turn();
    CHECK(!w.sending() && s.send(plain.data(), 98) == Wifi::Sent::Yes);
    notice(), turn(), per_notice = 1;
    air(wireless(plain, false), 0, true, false, pn), turn();
    CHECK(got_count == 401); /* the same once more: refused */
    air(wireless(plain, true), 0, true, true, 7), air(wireless(plain, true), 0, true, true, 8), turn();
    CHECK(got_count == 402 && got[0] == 0xFF);
    air(wireless(login, false), 0, false), turn();
    CHECK(got_count == 402); /* not encrypted although there is a key */
    air(management(0xC0, {7, 0}), 1, false), turn();
    CHECK(s.state() == Station::State::Failed && s.reason() == 7);
    s.leave(), turn();
    auth_seen = silent_auth = 0;
    CHECK(s.state() == Station::State::Idle && s.join(t));
    for (unsigned i = 0; i < 900 && s.state() != Station::State::Up; ++i) turn(1);
    CHECK(s.state() == Station::State::Up);
    CHECK(!(peer_kinds & 0x10) && !blocks_seen);
    s.leave(), turn();
    CHECK(sent_deauth == 1 && s.state() == Station::State::Idle);
    s.set_mac(kMac);
    silent_auth = 100, auth_seen = 0;
    CHECK(s.join(t));
    for (unsigned i = 0; i < 9000 && s.state() != Station::State::Failed; ++i) turn(1);
    CHECK(s.state() == Station::State::Failed && auth_seen == 4);

    /* 802.11n: blocks, whose frames come in any order */
    V more = {1, 4, 0x82, 0x84, 0x0C, 0x6C, 221, 7, 0x00, 0x50, 0xF2, 0x02, 1, 1, 0, 45, 26, 0x6E, 0, 3, 0xFF, 0xFF};
    more.resize(15 + 28);
    more.push_back(61), more.push_back(22), more.push_back(6);
    more.resize(15 + 28 + 24);
    t.elements = {more.data(), uint32_t(more.size())};
    s.leave(), auth_seen = silent_auth = 0;
    CHECK(s.join(t));
    for (unsigned i = 0; i < 900 && s.state() != Station::State::Up; ++i) turn(1);
    CHECK(s.state() == Station::State::Up && peer_kinds == 0x13 && s.key(true, 0, key, 0));
    CHECK(s.send(plain.data(), 98) == Wifi::Sent::Yes);
    turn();
    CHECK(blocks_seen);
    static std::vector<unsigned> order;
    unsigned sequence = 4090, want = 0;
    pn = 0;
    event(0x0A, 0, {0, 1, 0x02 | 3 << 2, 0x10, 0, 0, uint8_t(sequence << 4), uint8_t(sequence >> 4)}, false), turn();
    srand(1);
    for (unsigned round = 0; round < 300; ++round) {
        unsigned n = 1 + unsigned(rand()) % 60, lost = round % 5 == 4 && n > 2 ? unsigned(rand()) % (n - 1) : n;
        std::vector<unsigned> mix(n);
        for (unsigned i = 0; i < n; ++i) mix[i] = i;
        for (unsigned i = n; i-- > 1;) std::swap(mix[i], mix[unsigned(rand()) % (i + 1)]);
        const unsigned before = got_count;
        for (const unsigned i : mix) {
            if (i == lost) continue;
            V frame = plain;
            frame[30] = uint8_t(i), frame[31] = uint8_t(round);
            air(in_block(frame, (sequence + i) & 0xFFF, 3), 0, true, false, pn + 1 + i);
            const unsigned had = got_count;
            run(), s.poll(100);
            if (got_count > had) CHECK(got[31] == uint8_t(round));
        }
        if (lost < n) { /* what follows the gap comes after a while */
            CHECK(got_count < before + n - 1 && s.due());
            now = s.due(), turn(1);
        }
        CHECK(got_count == before + n - (lost < n) && got[30] == n - 1 && !s.due());
        sequence = (sequence + n) & 0xFFF, pn += n;
        want += n;
    }
    /* The same with up to four in each frame: those of one come one after the other, the frames in any order */
    for (unsigned round = 0; round < 300; ++round) {
        const unsigned n = 1 + unsigned(rand()) % 40, lost = round % 5 == 4 && n > 2 ? unsigned(rand()) % (n - 1) : n;
        std::vector<unsigned> mix(n), several(n);
        unsigned all = 0, had = 0;
        for (unsigned i = 0; i < n; ++i) mix[i] = i, several[i] = 1 + unsigned(rand()) % 4, all += i == lost ? 0 : several[i];
        for (unsigned i = n; i-- > 1;) std::swap(mix[i], mix[unsigned(rand()) % (i + 1)]);
        const unsigned before = got_count;
        unsigned last_seen = 0;
        for (const unsigned i : mix) {
            if (i == lost) continue;
            for (unsigned k = 0; k < several[i]; ++k) {
                V frame = plain;
                memcpy(&frame[0], kMac, 6), memcpy(&frame[6], kFar, 6);
                frame[30] = uint8_t(i), frame[31] = uint8_t(k);
                const unsigned part = several[i] == 1 ? 0 : !k ? 3 : k + 1 == several[i] ? 1 : 2;
                air(part ? of_several(frame, (sequence + i) & 0xFFF, 3) : in_block(frame, (sequence + i) & 0xFFF, 3), 0, true, false, pn + 1 + i, 4, part);
                had = got_count;
                run(), s.poll(100);
                if (got_count == had) continue;
                CHECK(got.size() == plain.size() && got[20] == 0x5A && got[30] * 256u + got[31] >= last_seen);
                last_seen = got[30] * 256u + got[31];
            }
        }
        if (lost < n) {
            CHECK(s.due());
            now = s.due(), turn(1);
        }
        if (got_count != before + all || s.due()) printf("round %u: %u frames, lost %u, %u of %u, due %u\n", round, n, lost, got_count - before, all, unsigned(s.due() != 0));
        CHECK(got_count == before + all && !s.due());
        sequence = (sequence + n) & 0xFFF, pn += n;
    }
    /* A later part with nothing in front, and a first one that is not for us */
    const unsigned quiet = got_count;
    V theirs = plain;
    memcpy(&theirs[0], kMac, 6), memcpy(&theirs[6], kFar, 6);
    air(of_several(theirs, sequence, 3), 0, true, false, ++pn, 4, 1), turn(), sequence = (sequence + 1) & 0xFFF;
    V strange = plain;
    memset(&strange[0], 0xAA, 6), memcpy(&strange[6], kFar, 6);
    air(of_several(strange, sequence, 3), 0, true, false, ++pn, 4, 3), air(of_several(theirs, sequence, 3), 0, true, false, pn, 4, 1), turn(), sequence = (sequence + 1) & 0xFFF;
    CHECK(got_count == quiet && !s.due());
    /* A jump over more than the window, then one of long ago */
    const unsigned before = got_count;
    air(in_block(plain, (sequence + 5) & 0xFFF, 3), 0, true, false, pn + 6), turn();
    CHECK(got_count == before);
    air(in_block(plain, (sequence + 200) & 0xFFF, 3), 0, true, false, pn + 201), turn();
    CHECK(got_count == before + 1);
    event(0x0B, 0, {0, 3, 0, 0}, false), turn();
    CHECK(got_count == before + 2 && !s.due());
    air(in_block(plain, sequence, 3), 0, true, false, pn + 1), turn();
    CHECK(got_count == before + 2);
    /* A frame whose last part is missing holds nothing back once the next frame is here: at the front, and behind a gap */
    const auto start_block = [&](unsigned first) {
        event(0x0A, 0, {0, 1, 0x02 | 3 << 2, 0x10, 0, 0, uint8_t(first << 4), uint8_t(first >> 4)}, false), turn();
    };
    unsigned had = got_count;
    pn += 1000, start_block(100);
    air(of_several(theirs, 100, 3), 0, true, false, ++pn, 4, 3);
    for (unsigned i = 101; i < 109; ++i) air(in_block(plain, i, 3), 0, true, false, ++pn);
    turn(1);
    CHECK(got_count == had + 9 && !s.due());
    air(in_block(plain, 110, 3), 0, true, false, pn + 2), air(of_several(theirs, 111, 3), 0, true, false, pn + 3, 4, 3), air(in_block(plain, 112, 3), 0, true, false, pn + 4), turn(1);
    CHECK(got_count == had + 9 && s.due());
    air(in_block(plain, 109, 3), 0, true, false, pn + 1), turn(1), pn += 4;
    CHECK(got_count == had + 13 && !s.due());
    /* Frames without a class have numbers from another counter: they do not disturb the block, and it does not disturb them */
    had = got_count;
    event(0x0A, 0, {0, 1, 0x02, 0x10, 0, 0, 0x40, 0x06}, false), turn(); /* class 0, from 100 on */
    V other = wireless(plain, false);
    other[22] = uint8_t(1500 << 4), other[23] = uint8_t(1500 >> 4);
    air(in_block(plain, 101, 0), 0, true, false, pn + 2), air(other, 0, true, false, pn + 3), turn(1);
    CHECK(got_count == had + 1);
    air(in_block(plain, 100, 0), 0, true, false, pn + 1), turn(1), pn += 3;
    CHECK(got_count == had + 3 && !s.due());
    for (unsigned i = 102; i < 302; ++i) air(in_block(plain, i, 0), 0, true, false, ++pn), turn(1);
    CHECK(got_count == had + 203);
    air(other, 0, true, false, pn - 200), turn(1);
    CHECK(got_count == had + 203); /* a copy */
    /* A new key: what waits, and what is still in the ring, goes on by the old key's numbers. Then those of the new one count from the start */
    had = got_count;
    air(in_block(plain, 303, 0), 0, true, false, pn + 2), turn(1);
    air(in_block(plain, 304, 0), 0, true, false, pn + 3);
    CHECK(got_count == had && s.due() && s.key(true, 0, key, 0) && got_count == had + 2 && !s.due());
    pn = 0;
    for (unsigned i = 305; i < 342; ++i) air(in_block(plain, i, 0), 0, true, false, ++pn), turn(1);
    CHECK(got_count == had + 39);
    /* The first piece of a frame that was cut, also when the chip has made Ethernet's of it */
    had = got_count;
    V piece = wireless(plain, false);
    piece[1] |= 4;
    air(piece, 0, true, false, ++pn), turn(1);
    const auto ready_made = [&](uint16_t control, uint16_t number, bool told) {
        V v(told ? 52 : 36);
        put(v, 20, control), put(v, 28, uint32_t(number) << 4);
        if (told) ++pn;
        for (unsigned i = 0; told && i < 6; ++i) v[36 + i] = uint8_t(pn >> 8 * i);
        V frame = plain;
        memcpy(&frame[0], kMac, 6), memcpy(&frame[6], kFar, 6);
        v.insert(v.end(), frame.begin(), frame.end());
        put(v, 0, 2u << 29 | 1u << 28 | (told ? 1u << 25 : 0u) | uint32_t(v.size())), put(v, 4, 1u << 23 | 6u << 8 | 1u << 1), put(v, 8, 4u << 12);
        push(0, v), turn(1);
    };
    ready_made(0x4608, 1, true);
    CHECK(got_count == had);
    ready_made(0x4208, 2, true);
    CHECK(got_count == had + 1 && !s.unnumbered());
    ready_made(0x4208, 3, false); /* no number: goes on, and is counted */
    CHECK(got_count == had + 2 && s.unnumbered() == 1);
    /* 802.11ac at 80 MHz: channel 36, the second 20 MHz above, the middle at 42 */
    more[15] = 45, more[17] = 0x6F, more[43] = 61, more[45] = 36, more[46] = 5;
    const uint8_t ac[] = {191, 12, 0x32, 0, 0x80, 0x01, 0xFA, 0xFF, 0, 0, 0xFA, 0xFF, 0, 0, 192, 5, 1, 42, 0, 0, 0};
    more.insert(more.end(), ac, ac + sizeof(ac));
    more[2] = 0x8C, more[3] = 0x98, more[4] = 0xB0, more[5] = 0x6C;
    t.elements = {more.data(), uint32_t(more.size())}, t.channel = 36;
    s.leave(), auth_seen = 0;
    CHECK(s.join(t));
    for (unsigned i = 0; i < 900 && s.state() != Station::State::Up; ++i) turn(1);
    turn();
    CHECK(s.state() == Station::State::Up && peer_kinds == 0x38);
    CHECK(radio[1] == 2 && radio[2] == 36 && radio[3] == 1 && radio[12] == 5 && radio[15] == 1 && radio[16] == 42 && !radio[17]);

    /* WPA3: the exchange is somebody else's, here only its way. Then management frames that nobody can forge */
    V strong(rsn, rsn + 22);
    strong[19] = 8, strong[20] = 0xC0;
    t.elements = {ies, 6}, t.channel = 6, t.rsn = {strong.data(), 22}, t.sae = true;
    const auto until = [&](Station::State state) {
        for (unsigned i = 0; i < 9000 && s.state() != state; ++i) turn(1);
        CHECK(s.state() == state);
    };
    const auto wpa3 = [&](uint8_t way) {
        s.leave(), turn(), auth_seen = begun = 0, told.clear(), pn = 0;
        CHECK(s.join(t));
        until(Station::State::Exchange);
        CHECK(begun == 1 && !auth_seen);
        const V commit = {3, 0, 1, 0, way, 0, 19, 0, 0xAB}, confirm = {3, 0, 2, 0, 0, 0, 0xCD};
        CHECK(s.say({commit.data(), uint32_t(commit.size())}));
        turn();
        CHECK(auth_seen == 1 && V(last_managed.begin() + 24, last_managed.end()) == commit);
        air(management(0xB0, commit), 1, false), turn();
        CHECK(told == commit);
        CHECK(s.say({confirm.data(), uint32_t(confirm.size())}));
        air(management(0xB0, confirm), 1, false), turn();
        CHECK(told == confirm && s.accepted());
        until(Station::State::Up);
        turn();
        CHECK(last_mode == 11);
        const Bytes all{last_request.data() + 28, uint32_t(last_request.size() - 28)}, r = element(all, 48), x = element(all, 244);
        CHECK(r.length == 22 && !memcmp(r.data, strong.data(), 22) && x.length == (way ? 3u : 0u));
        CHECK(s.key(true, 0, key, 0) && s.key(false, 1, key, 0) && s.key(false, 4, key, 9));
        turn();
        CHECK(last_key[0] == 1 && !last_key[2] && last_key[11] == 6 && last_key[12] == 3 && last_key[13] == 16 && last_key[14] == 0);
    };
    const auto guarded = [](uint8_t type, V body) { V f = management(type, body); f[1] = 0x40; return f; };
    const auto to_all = [](uint8_t type, uint8_t index, uint8_t number) {
        V f = management(type, {3, 0, 76, 16, index, 0, number, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8});
        memset(&f[4], 0xFF, 6);
        return f;
    };
    wpa3(126);
    /* its question gets an answer, once */
    last_managed.clear();
    air(guarded(0xD0, {8, 0, 0x34, 0x12}), 1, true, false, 1), turn();
    CHECK(managed_secret && last_managed.size() == 28 && last_managed[24] == 8 && last_managed[25] == 1 && last_managed[26] == 0x34 && last_managed[27] == 0x12);
    last_managed.clear();
    air(guarded(0xD0, {8, 0, 0x34, 0x12}), 1, true, false, 1), turn(); /* a copy */
    air(management(0xD0, {8, 0, 0x34, 0x12}), 1, false), turn();       /* a lie */
    CHECK(last_managed.empty());
    /* lies about a goodbye: without proof, with an old number, with the wrong key, not checked by the chip, not to be read */
    air(management(0xC0, {3, 0}), 1, false), air(management(0xA0, {3, 0}), 1, false), turn();
    air(to_all(0xC0, 4, 9), 1, true, true, 0, 6), air(to_all(0xC0, 5, 10), 1, true, true, 0, 6), air(to_all(0xC0, 4, 10), 1, false, true), turn();
    air(guarded(0xC0, {3, 0}), 1, false), turn();
    CHECK(s.state() == Station::State::Up && !s.due() && last_managed.empty());
    /* "I do not know you": asks; with an answer all is well */
    air(management(0xC0, {7, 0}), 1, false), turn(1);
    turn(1);
    CHECK(managed_secret && last_managed.size() == 28 && last_managed[24] == 8 && last_managed[25] == 0);
    air(guarded(0xD0, {8, 1, last_managed[26], last_managed[27]}), 1, true, false, 2), turn();
    CHECK(!s.due());
    for (unsigned i = 0; i < 3000; ++i) turn(1);
    CHECK(s.state() == Station::State::Up);
    /* without one it is true */
    air(management(0xA0, {6, 0}), 1, false);
    until(Station::State::Failed);
    CHECK(s.reason() == 6);
    /* real ones; the older way from the password */
    wpa3(0);
    air(guarded(0xC0, {3, 0}), 1, true, false, 1), turn();
    CHECK(s.state() == Station::State::Failed && s.reason() == 3);
    wpa3(126);
    air(to_all(0xC0, 4, 10), 1, true, true, 0, 6), turn();
    CHECK(s.state() == Station::State::Failed);
    wpa3(126);
    last_managed.clear();
    s.leave(), turn();
    CHECK(managed_secret && last_managed[0] == 0xC0);
    /* nobody says anything: gives up */
    CHECK(s.join(t));
    until(Station::State::Failed);
    s.leave(), turn();
    /* and WPA2 is as before */
    t.sae = false, t.rsn = {rsn, 22}, auth_seen = 0;
    CHECK(s.join(t));
    until(Station::State::Up);
    turn();
    CHECK(last_mode == 7 && !s.key(false, 4, key, 0) && !element({last_request.data() + 28, uint32_t(last_request.size() - 28)}, 244).length);
    printf("%u frames in blocks\n", want);
    puts("ok");
    return 0;
}
