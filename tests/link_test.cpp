// SPDX-License-Identifier: MIT
/* A whole WPA3 and WPA2 join on this computer: astro_link.cpp with Malum's exchange (SaeJoin) and handshake (Wpa2Supplicant), as wifi_native_boot.cpp uses
 * them, against the chip of station_test.cpp and an access point played here. After kext/build.py:
 *   M=~/Build/ProjectMalum; g++ -std=c++20 -O1 -g -fsanitize=address,undefined -Ibuild/kext -Ikext -I$M/core/kext -I$M/drivers/cyw43455 -I$M/drivers/bcm2712
 *     tests/link_test.cpp kext/astro_{connac,station,link}.cpp build/tests/wifi_native_{sae,sae_join,wpa2}.cpp
 * with copies of those three files of Malum in build/tests, so that they find our cyw43455_link.hpp */
#define main station_main
#include "station_test.cpp"
#undef main
#include "wifi_native_sae_join.hpp"
#include "wifi_native_wpa2.hpp"
using namespace malum::wifi_native;
using namespace malum::wifi_native::native;
using Link = ControlLink;

extern "C" {
void kpi_IOSleep(unsigned ms) { now += 1000u * ms, run(); }
void *kpi_IOMallocData(size_t n) { return malloc(n); }
void kpi_IOFreeData(void *p, size_t) { free(p); }
void kpi_clock_get_uptime(uint64_t *t) { *t = now * 1000u; }
void kpi_absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
void malum_darwin_iolog_tramp(const char *f, const uint64_t *, size_t) { printf("  %s", f); }
}

static void randoms(void *to, uint32_t n) { for (uint32_t i = 0; i < n; ++i) static_cast<uint8_t *>(to)[i] = uint8_t(rand()); }
static ByteView view(const V &v) { return {v.data(), v.size()}; }

/* ---- The access point ---- */
static const uint8_t kRsn2[] = {48, 20, 1, 0, 0, 0xF, 0xAC, 4, 1, 0, 0, 0xF, 0xAC, 4, 1, 0, 0, 0xF, 0xAC, 2, 0, 0},
                     kRsn3[] = {48, 20, 1, 0, 0, 0xF, 0xAC, 4, 1, 0, 0, 0xF, 0xAC, 4, 1, 0, 0, 0xF, 0xAC, 8, 0xC0, 0}, kHash[] = {244, 1, 0x20};
static struct Ap {
    bool sae, hash, wrong, started, done;
    SaeExchange exchange;
    uint8_t pmk[32], anonce[32], kck[16], kek[16], tk[16], gtk[16], igtk[16];
    unsigned replies;
} ap;

static V key_frame(uint16_t info, uint8_t replay, const V &data, bool sign) {
    V f(14 + 99);
    memcpy(&f[0], kMac, 6), memcpy(&f[6], kAp, 6), f[12] = 0x88, f[13] = 0x8E;
    f[14] = 2, f[15] = 3, f[16] = uint8_t((95 + data.size()) >> 8), f[17] = uint8_t(95 + data.size());
    info |= ap.sae ? 0 : 2;
    f[18] = 2, f[19] = uint8_t(info >> 8), f[20] = uint8_t(info), f[22] = 16, f[30] = replay;
    memcpy(&f[31], ap.anonce, 32);
    f[111] = uint8_t(data.size() >> 8), f[112] = uint8_t(data.size());
    f.insert(f.end(), data.begin(), data.end());
    if (sign) {
        uint8_t mic[20];
        if (ap.sae) Wpa2Supplicant::aes_cmac(ap.kck, &f[14], f.size() - 14, mic);
        else Wpa2Supplicant::hmac_sha1(ap.kck, 16, &f[14], f.size() - 14, mic);
        memcpy(&f[95], mic, 16);
    }
    return f;
}
static void greet(const V &e) {
    V f = wireless(e, false);
    memcpy(&f[16], kAp, 6);
    air(f, 0, false);
}
/* RFC 3394 */
static V wrap(V p) {
    if (p.size() % 8) for (p.push_back(0xDD); p.size() % 8;) p.push_back(0);
    const size_t n = p.size() / 8;
    V r(8, 0xA6);
    r.insert(r.end(), p.begin(), p.end());
    for (unsigned j = 0; j < 6; ++j)
        for (size_t i = 1; i <= n; ++i) {
            uint8_t b[16];
            memcpy(b, &r[0], 8), memcpy(b + 8, &r[8 * i], 8);
            aes128_encrypt_block(ap.kek, b, b);
            b[7] = uint8_t(b[7] ^ (n * j + i));
            memcpy(&r[0], b, 8), memcpy(&r[8 * i], b + 8, 8);
        }
    return r;
}
static void exchange(const V &body) {
    if (!ap.started) {
        ap.started = true;
        const char *password = ap.wrong ? "somethingelse" : "correcthorse";
        CHECK(ap.exchange.start({(const uint8_t *)password, strlen(password)}, {(const uint8_t *)"test", 4}, kAp, kMac, ap.hash, randoms));
        CHECK((body[4] == 126) == ap.hash);
        const auto own = ap.exchange.frame();
        air(management(0xB0, V(own.bytes, own.bytes + own.count)), 1, false);
    }
    const auto step = ap.exchange.input(view(body));
    if (step == SaeExchange::Step::Failed) return; /* says nothing, as many do */
    const auto own = ap.exchange.frame();
    if (step == SaeExchange::Step::Accepted) memcpy(ap.pmk, ap.exchange.pmk(), 32);
    /* the real one confirms after our confirm; here both have made theirs at the same time */
    if (step == SaeExchange::Step::Send) air(management(0xB0, V(own.bytes, own.bytes + own.count)), 1, false);
}
static void from_station(const V &f) {
    if (f[12] != 0x88 || f[13] != 0x8E) return;
    ++ap.replies;
    if (ap.replies == 2) return void(ap.done = true);
    uint8_t ptk[48];
    if (ap.sae) {
        V c;
        c.insert(c.end(), kMac, kMac + 6), c.insert(c.end(), kAp, kAp + 6); /* the smaller first */
        const bool ours = memcmp(&f[31], ap.anonce, 32) < 0;
        c.insert(c.end(), ours ? &f[31] : ap.anonce, (ours ? &f[31] : ap.anonce) + 32);
        c.insert(c.end(), ours ? ap.anonce : &f[31], (ours ? ap.anonce : &f[31]) + 32);
        kdf_sha256(ap.pmk, "Pairwise key expansion", c.data(), c.size(), ptk, 384);
    } else Wpa2Supplicant::derive_ptk(ap.pmk, kAp, kMac, ap.anonce, &f[31], ptk);
    memcpy(ap.kck, ptk, 16), memcpy(ap.kek, ptk + 16, 16), memcpy(ap.tk, ptk + 32, 16);
    V plain = f;
    uint8_t mic[20];
    memset(&plain[95], 0, 16);
    if (ap.sae) Wpa2Supplicant::aes_cmac(ap.kck, &plain[14], plain.size() - 14, mic);
    else Wpa2Supplicant::hmac_sha1(ap.kck, 16, &plain[14], plain.size() - 14, mic);
    if (memcmp(mic, &f[95], 16)) return void(puts("  the access point: wrong key"));
    /* message 2 has to repeat what the request for association had */
    const Bytes asked{last_request.data() + 28, uint32_t(last_request.size() - 28)}, r = element(asked, 48), x = element(asked, 244);
    V want(r.data, r.data + r.length);
    want.insert(want.end(), x.data, x.data + x.length);
    CHECK(V(f.begin() + 113, f.end()) == want && x.length == (ap.hash ? 3u : 0u));
    V data(ap.sae ? kRsn3 : kRsn2, (ap.sae ? kRsn3 : kRsn2) + 22);
    if (ap.hash) data.insert(data.end(), kHash, kHash + 3);
    data.insert(data.end(), {0xDD, 0x16, 0, 0xF, 0xAC, 1, 1, 0}), data.insert(data.end(), ap.gtk, ap.gtk + 16);
    if (ap.sae) data.insert(data.end(), {0xDD, 0x1C, 0, 0xF, 0xAC, 9, 4, 0, 9, 0, 0, 0, 0, 0}), data.insert(data.end(), ap.igtk, ap.igtk + 16);
    greet(key_frame(0x13C8, 2, wrap(data), true));
}

/* ---- What wifi_native_boot.cpp does on its thread ---- */
static struct Driver {
    Link *link;
    SaeJoin sae;
    Wpa2Supplicant wpa2;
    PendingEapolReply reply;
    InstalledKey keys;
    V early;
    bool accepted;
    unsigned frames;
} d;
static void receive(void *, ByteView f) {
    if (!eapol_frame(f)) return void(++d.frames);
    if (!d.wpa2.armed()) return d.early.assign(f.bytes, f.bytes + f.count);
    Wpa2Supplicant::Result r{};
    d.wpa2.process_eapol(f, aes128_decrypt_block, r);
    if (r.reply_len) (void)stage_pending_eapol(d.reply, r);
}
static Link::Station join(bool sae, const char *password) {
    d.link->disconnect();
    d.sae.reset(), d.wpa2.reset(), d.reply = {}, d.keys = {}, d.early.clear(), d.accepted = false, d.frames = 0;
    StationBss bss{};
    JoinSecret secret{};
    secret.set((const uint8_t *)password, unsigned(strlen(password)), true);
    const ByteView name{(const uint8_t *)"test", 4};
    if (!sae) CHECK(secret.make_wpa2_key(name));
    CHECK(d.link->join_native(name, {}, kAnyBssid, bss, sae, false, secret.bytes, secret.count, secret.text));
    CHECK(d.link->sae() == sae && d.link->fw_supplicant() && bss.sae_h2e == ap.hash);
    if (sae) CHECK(d.sae.arm({secret.bytes, secret.count}, name, kMac, now));
    else {
        CHECK(d.wpa2.arm(secret.bytes, bss.bssid, kMac, {}, 1));
        memcpy(ap.pmk, secret.bytes, 32);
    }
    bool greeted = false;
    for (unsigned i = 0; i < 20000 && d.link->station() != Link::Station::Connected && d.link->station() != Link::Station::Failed; ++i) {
        now += 1000;
        run();
        (void)d.link->service();
        if (sae && d.sae.service(*d.link, bss, randoms, now) == SaeJoin::Result::Accepted) d.accepted = true;
        if (d.accepted && !d.wpa2.armed() && d.link->station() == Link::Station::Associated) {
            uint8_t ies[kRsnIeMax + kRsnxeMax], more[kRsnxeMax];
            unsigned n = 0, all = d.link->association_rsn(ies, more, n);
            memcpy(ies + all, more, n);
            CHECK(d.wpa2.arm_sae(d.sae.pmk(), bss, kMac, {ies, all + n}, 5));
            if (d.early.size()) receive(nullptr, view(d.early));
        }
        if (!sae) {
            Wpa2Supplicant::Result r{};
            if (confirm_assoc_rsn(d.wpa2, *d.link, r).done && r.reply_len) (void)stage_pending_eapol(d.reply, r);
        }
        if (d.reply.active && service_pending_eapol(d.reply, d.keys, *d.link, now).done) d.reply = {};
        if (d.link->station() == Link::Station::Associated && !greeted) {
            greeted = true;
            greet(key_frame(0x0088, 1, {}, false));
        }
    }
    return d.link->station();
}

int main() {
    chip = (uint8_t *)calloc(1, kChipBytes), ram = (uint8_t *)calloc(1, kDmaBytes), emi = (uint8_t *)calloc(1, kEmiBytes);
    reg(0xC1140) = 2;
    static Wifi w(Host{(uintptr_t)chip, (uintptr_t)emi, (uintptr_t)ram, [](uint32_t us) { now += us, run(); }, [] { return 0u; }, [](uint32_t, uint32_t us) { run(), now += us; },
                       [](const char *f, uint32_t a, uint32_t b, uint32_t c, uint32_t e, uint32_t g) { printf(f, a, b, c, e, g); }});
    V image(64 + 40 + 36), own(4096);
    put(image, 64 + 20, 64);
    image[64 + 40 + 2] = 1;
    memcpy(&own[4], kMac, 6);
    CHECK(w.start(image.data(), image.size()) && w.configure(own.data()));
    g_radio = {&w, [] { return 0u; }, [] {}, nullptr, 0u};
    static Link link;
    d.link = &link;
    CHECK(link.prepare_station(receive, [](void *, unsigned what, ByteView f) { d.sae.event(what, f); }, nullptr, nullptr));
    on_exchange = exchange, on_data = from_station;
    randoms(ap.anonce, 32), randoms(ap.gtk, 16), randoms(ap.igtk, 16);
    const auto access_point = [](bool sae, bool hash, bool wrong) {
        ap.sae = sae, ap.hash = hash, ap.wrong = wrong, ap.started = ap.done = false, ap.replies = 0;
        beacon_more.assign(sae ? kRsn3 : kRsn2, (sae ? kRsn3 : kRsn2) + 22);
        if (hash) beacon_more.insert(beacon_more.end(), kHash, kHash + 3);
    };
    for (const bool hash : {true, false}) {
        printf("WPA3, hash to element %u\n", hash);
        access_point(true, hash, false);
        CHECK(join(true, "correcthorse") == Link::Station::Connected && ap.done);
        CHECK(!memcmp(ap.pmk, d.sae.pmk(), 32) && !memcmp(d.keys.tk, ap.tk, 16));
        run();
        CHECK(last_key[11] == 6 && !memcmp(last_key + 16, ap.igtk, 16)); /* the last one is that for the goodbyes */
    }
    puts("WPA2");
    access_point(false, false, false);
    CHECK(join(false, "correcthorse") == Link::Station::Connected && ap.done && !memcmp(d.keys.tk, ap.tk, 16));
    puts("WPA3, wrong password");
    access_point(true, true, true);
    CHECK(join(true, "correcthorse") == Link::Station::Failed && link.last_disconnect_reason() == 15);
    puts("a stuck firmware");
    w.give_up("  given up\n");
    CHECK(!link.service());
    puts("ok");
}
