// SPDX-License-Identifier: MIT
/* See astro_station.hpp. The layouts of the messages are what the firmware expects; all numbers in them are little endian */
#include "astro_station.hpp"

namespace astro::connac {
namespace {

enum : uint8_t { kSetKey = 0x07, kActivate = 0x11, kNetwork = 0x12, kPeerRecord = 0x13, kForgetPeer = 0x14, kConnected = 0x16, kAborted = 0x17, kChannel = 0x1C };
enum : uint8_t { kChannelIsOurs = 0x10, kNoBeacons = 0x13, kBlocks = 0x0A, kNoBlocks = 0x0B, kQuality = 0x02, kAway = 0x11 };
constexpr uint32_t kChannelMs = 4000u, kChannelSaeMs = 8000u;
constexpr uint64_t kAnswerUs = 300000u, kChannelUs = 6000000u, kExchangeUs = 6000000u, kQueryUs = 1000000u, kQueryStepUs = 200000u, kSilentUs = 5000000u, kFullUs = 10000000u;
constexpr uint8_t kTries = 4u;
constexpr uint8_t kAnyRadio = 4u; /* the firmware picks the one for the band. 3 would be both at once */

void put16(uint8_t *to, uint32_t v) noexcept { to[0] = uint8_t(v), to[1] = uint8_t(v >> 8); }
void put32(uint8_t *to, uint32_t v) noexcept { put16(to, v), put16(to + 2, v >> 16); }
uint16_t get16(const uint8_t *p) noexcept { return uint16_t(p[0] | p[1] << 8); }
void copy(uint8_t *to, const uint8_t *from, uint32_t n) noexcept {
    for (uint32_t i = 0; i < n; ++i) to[i] = from[i];
}
bool same(const uint8_t *a, const uint8_t *b, uint32_t n) noexcept {
    for (uint32_t i = 0; i < n; ++i)
        if (a[i] != b[i]) return false;
    return true;
}

/* In units of 500 kbit/s, and the bit that the firmware has for it */
constexpr uint8_t kRates[][2] = {{2, 0}, {4, 1}, {11, 2}, {22, 3}, {12, 6}, {18, 7}, {24, 8}, {36, 9}, {48, 10}, {72, 11}, {96, 12}, {108, 13}};
/* Of 802.11n: LDPC, the short guard interval, all antennas awake; at 5 GHz 40 MHz, too, with the short interval there */
constexpr uint32_t kCan = 0x002Du, kCanWide = 0x0042u;
/* Of 802.11ac: LDPC, the short guard interval at 80 MHz, blocks of up to 128 KiB. Frames of up to 3895 bytes, which is the least */
constexpr uint32_t kCanAc = 0x30u | 4u << 23;
constexpr uint16_t kTwoStreams = 0xFFFAu; /* of ac, up to 256-QAM */
constexpr uint8_t kSnap[6] = {0xAA, 0xAA, 3, 0, 0, 0};

} // namespace

Bytes element(Bytes all, uint8_t id) noexcept {
    while (all.length >= 2u && all.length >= 2u + all.data[1]) {
        const uint32_t n = 2u + all.data[1];
        if (all.data[0] == id) return {all.data, n};
        all.data += n;
        all.length -= n;
    }
    return {nullptr, 0u};
}

/* ---- What the firmware has to know ---- */

bool Station::activate(bool on) noexcept {
    const uint8_t *a = w.mac();
    const uint8_t m[12] = {0u, on, 0u, Wifi::kOwnSlot, a[0], a[1], a[2], a[3], a[4], a[5], kGroup, 0u};
    return w.command(kActivate, 1u, m, sizeof(m)) != 0u;
}

/* 802.11b, g, a, n */
uint8_t Station::kinds() const noexcept { return uint8_t((five_ ? 1u << 3 : 1u << 0 | 1u << 1) | (has_n_ ? 1u << 4 : 0u) | (has_ac_ ? 1u << 5 : 0u)); }

/* The access point. state: 0 known, 2 associated */
bool Station::peer(uint8_t state) noexcept {
    uint8_t m[200]{};
    m[1] = 0x41u; /* an access point of an ordinary network */
    copy(m + 2, bssid_, 6u);
    put16(m + 8, state ? id_ : 0u);
    put16(m + 10, 1u);
    m[13] = kinds();
    put16(m + 14, rates_);
    put16(m + 16, basic_);
    m[18] = qos_;
    m[20] = state;
    m[50] = uint8_t(dbm_ > -110 && dbm_ < 0 ? 2 * (dbm_ + 110) : 100);
    m[51] = state == 2u; /* answer */
    m[54] = kPeer;
    m[55] = kNone;
    if (has_n_) {
        const uint32_t can = get16(n_) & (kCan | (second_ ? kCanWide : 0u));
        m[21] = n_[3];
        copy(m + 24, n_ + 3, 10u); /* its rates */
        put16(m + 34, get16(n_ + 13));
        copy(m + 36, n_ + 15, 4u);
        put16(m + 40, can);
        m[48] = n_[2];
        m[72] = (can & 0x20u) != 0u; /* the short guard interval */
        m[76] = m[77] = 1u;          /* blocks, both ways: the firmware agrees on them with the access point */
        m[92] = m[93] = kWindow;
        m[129] = 1u; /* several frames in one, in blocks, from the access point: the chip takes them apart */
        if (has_ac_) {
            put32(m + 56, (get16(ac_) | uint32_t(get16(ac_ + 2)) << 16) & (0x33u | 7u << 23));
            copy(m + 60, ac_ + 4, 8u); /* rates */
        }
    }
    m[68] = 3u; /* RTS for old stations */
    put16(m + 74, five_ ? Wifi::kRate6M : Wifi::kRate1M);
    return w.command(kPeerRecord, 1u, m, sizeof(m)) != 0u;
}

bool Station::network(bool connected) noexcept {
    uint8_t m[116]{};
    m[1] = !connected;
    m[3] = name_length_;
    copy(m + 4, name_, name_length_);
    copy(m + 36, bssid_, 6u);
    m[42] = qos_;
    put16(m + 44, rates_);
    put16(m + 46, basic_);
    m[48] = connected ? 0u : 0xFEu;
    put16(m + 50, five_ ? Wifi::kRate6M : Wifi::kRate1M);
    m[52] = five_ ? 3u : 1u;    /* for the slot time */
    m[53] = sae_ ? 11u : secure_ ? 7u : 0u; /* WPA3, WPA2 with a password */
    m[54] = secure_ ? 6u : 1u;  /* CCMP, or nothing */
    m[55] = kinds();
    m[58] = kGroup;
    uint8_t *radio = m + 68;
    radio[1] = five_ ? 2u : 1u;
    radio[2] = channel_;
    radio[13] = !five_ && (capabilities_ & 0x20u);
    radio[14] = five_ || (capabilities_ & 0x400u);
    if (has_n_) {
        radio[5] = operation_[2] & 3u; /* who else is on the channel */
        radio[6] = operation_[2] & 4u ? 1u : 0u;
        put16(radio + 8, get16(operation_ + 4));
        put16(radio + 10, get16(operation_ + 2));
        radio[3] = second_;
        radio[12] = second_ ? operation_[1] : uint8_t(operation_[1] & ~7u);
        if (has_ac_ && second_ && ac_operation_[0]) radio[15] = 1u, radio[16] = ac_operation_[1]; /* 80 MHz, its middle. Of 160 only the half with our channel */
        put16(radio + 18, basic_);
    }
    radio[20] = radio[21] = 2u; /* antennas */
    m[90] = kAnyRadio;
    m[93] = 2u;
    return w.command(kNetwork, 1u, m, sizeof(m)) != 0u;
}

/* The channel is ours alone until we give it back, or the time is over */
bool Station::channel(bool want) noexcept {
    uint8_t m[24]{};
    if (want) ++token_;
    m[1] = token_;
    m[2] = !want;
    m[10] = kAnyRadio;
    if (want) {
        m[3] = channel_;
        m[5] = five_ ? 2u : 1u;
        put32(m + 12, sae_ ? kChannelSaeMs : kChannelMs);
    }
    have_channel_ = want;
    return w.command(kChannel, 1u, m, sizeof(m)) != 0u;
}

bool Station::power(bool connected) noexcept {
    if (!connected) {
        const uint8_t m[4] = {};
        return w.command(kAborted, 1u, m, sizeof(m)) != 0u;
    }
    uint8_t m[12]{};
    m[1] = 1u;
    put16(m + 2, id_);
    put16(m + 4, interval_);
    return w.command(kConnected, 1u, m, sizeof(m)) != 0u;
}

bool Station::key(bool pairwise, uint32_t index, const uint8_t *key, uint64_t number) noexcept {
    const bool integrity = index > 3u; /* BIP: nothing secret, but nobody else can have sent it */
    if (index > (sae_ && !pairwise ? 5u : 3u) || state_ != State::Up) return false;
    uint8_t m[64]{};
    m[0] = key != nullptr;
    m[1] = m[2] = pairwise;
    copy(m + 4, bssid_, 6u);
    m[11] = integrity ? 6u : 4u; /* BIP, CCMP */
    m[12] = integrity ? 3u : uint8_t(index); /* the number that the chip keeps for it */
    if (pairwise) {
        m[14] = kPeer;
    } else if (integrity) { /* entry 0 is for our network's */
        goodbye_seen_ = number;
        goodbye_index_ = key ? uint8_t(index) : 0u;
    } else {
        if (!group_entry_[index]) group_entry_[index] = uint8_t(kGroup + group_used_++);
        m[14] = group_entry_[index];
        group_seen_[index] = number;
    }
    if (key) {
        m[13] = 16u;
        copy(m + 16, key, 16u);
        for (uint32_t i = 0; i < 6u && !integrity; ++i) m[48 + i] = uint8_t(number >> 8 * i);
    }
    const bool sent = w.command(kSetKey, 1u, m, sizeof(m)) != 0u;
    if (pairwise) {
        if (secret_) settle();
        for (uint64_t &n : seen_) n = 0u;
        for (bool &o : open_) o = false;
        managed_seen_ = 0u;
        secret_ = key && sent;
    }
    volatile uint8_t *clear = m;
    for (uint32_t i = 0; i < sizeof(m); ++i) clear[i] = 0u;
    return sent && state_ == State::Up;
}

bool Station::scan(const Search *wish) noexcept { return scanning_ = (state_ != State::Idle || activate(true)) && w.scan(wish); }

void Station::set_mac(const uint8_t *mac) noexcept {
    leave();
    (void)activate(false); /* a scan may have left it on, with the old one */
    w.set_mac(mac);
}

void Station::ask() noexcept {
    if (state_ != State::Up) return;
    if (!asked_) asked_ = now_us();
    (void)w.command(0x81u, 0u, nullptr, 0u);
}

/* ---- Joining ---- */

void Station::rates(Bytes elements) noexcept {
    rates_ = basic_ = 0u;
    rate_count_ = 0u;
    for (uint32_t more = 0; more < 2u; ++more) {
        const Bytes e = element(elements, more ? 50u : 1u);
        for (uint32_t i = 2u; i < e.length; ++i)
            for (const auto &r : kRates)
                if (r[0] == (e.data[i] & 0x7Fu) && !(rates_ & 1u << r[1]) && (!five_ || r[1] >= 6u)) {
                    rates_ = uint16_t(rates_ | 1u << r[1]);
                    if (e.data[i] & 0x80u) basic_ = uint16_t(basic_ | 1u << r[1]);
                    if (rate_count_ < sizeof(rate_list_)) rate_list_[rate_count_++] = e.data[i];
                }
    }
    if (!basic_) basic_ = five_ ? 1u << 6 : 1u << 0;
}

bool Station::join(const Target &t) noexcept {
    if (state_ != State::Idle) leave();
    if (!t.name_length || t.name_length > 32u || t.rsn.length > sizeof(rsn_)) return false;
    copy(bssid_, t.bssid, 6u);
    copy(name_, t.name, name_length_ = t.name_length);
    copy(rsn_, t.rsn.data, rsn_length_ = uint16_t(t.rsn.length));
    channel_ = t.channel;
    five_ = channel_ > 14u;
    capabilities_ = t.capabilities;
    interval_ = t.beacon_interval;
    secure_ = rsn_length_ != 0u;
    sae_ = t.sae && secure_ && login_;
    if (t.sae && !sae_) return false;
    hash_ = false;
    managed_seen_ = goodbye_seen_ = query_until_ = asked_ = 0u;
    goodbye_index_ = 0u;
    rates(t.elements);
    qos_ = false;
    for (Bytes at = t.elements, e = element(at, 221u); e.length; e = element(at, 221u)) {
        static constexpr uint8_t kWmm[] = {0x00, 0x50, 0xF2, 0x02};
        if (e.length >= 6u && same(e.data + 2, kWmm, sizeof(kWmm))) qos_ = true;
        at = {e.data + e.length, uint32_t(at.data + at.length - e.data - e.length)};
    }
    if (!rates_) return false;
    /* n needs what WMM brings, and is not allowed with less than CCMP; we have no less */
    const Bytes able = element(t.elements, 45u), now = element(t.elements, 61u);
    mbps_ = 0u;
    second_ = 0u;
    has_n_ = qos_ && able.length == 28u && now.length == 24u && able.data[5];
    if (has_n_) copy(n_, able.data + 2, sizeof(n_)), copy(operation_, now.data + 2, sizeof(operation_));
    if (has_n_ && five_ && n_[0] & 2u && operation_[1] & 4u) second_ = operation_[1] & 3u;
    const Bytes able_ac = element(t.elements, 191u), now_ac = element(t.elements, 192u);
    has_ac_ = has_n_ && five_ && able_ac.length == 14u && now_ac.length == 7u;
    if (has_ac_) copy(ac_, able_ac.data + 2, sizeof(ac_)), copy(ac_operation_, now_ac.data + 2, sizeof(ac_operation_));
    unsorted();
    for (uint8_t &g : group_entry_) g = 0u;
    group_used_ = tries_ = 0u;
    secret_ = false;
    reason_ = id_ = 0u;
    beacons_ = others_ = 0u;
    away_ = false;
    copies_ = arrived_ = late_ = missing_ = block_count_ = 0u;
    way_count_ = step_most_ = 0u;
    away_logged_ = data_logged_ = others_logged_ = 0u;
    data_status_ = 0xFFu;
    known_ = false;
    if (!activate(true) || !channel(true)) return false;
    state_ = State::Channel;
    due_ = now_us() + kChannelUs;
    return true;
}

void Station::head(uint8_t *f, uint8_t type) const noexcept {
    f[0] = type;
    f[1] = f[2] = f[3] = 0u;
    copy(f + 4, bssid_, 6u);
    copy(f + 10, w.mac(), 6u);
    copy(f + 16, bssid_, 6u);
    f[22] = f[23] = 0u;
}

bool Station::authenticate() noexcept {
    uint8_t f[30]{};
    head(f, 0xB0u);
    f[26] = 1u; /* open system, first message */
    state_ = State::Authenticate;
    due_ = now_us() + kAnswerUs;
    ++tries_;
    const bool sent = w.manage(f, sizeof(f), kPeer, slow());
    asked(kAuthentication);
    return sent;
}

/* The body is the exchange's: we only carry it */
bool Station::say(Bytes body) noexcept {
    if (state_ != State::Exchange || body.length < 6u || body.length > sizeof(room_) - 24u) return false;
    if (get16(body.data + 2) == 1u) hash_ = get16(body.data + 4) == 126u; /* the first message tells by its status which way it takes */
    head(room_, 0xB0u);
    copy(room_ + 24, body.data, body.length);
    due_ = now_us() + kExchangeUs;
    const bool sent = w.manage(room_, 24u + body.length, kPeer, slow());
    asked(kAuthentication);
    return sent;
}

bool Station::accepted() noexcept {
    if (state_ != State::Exchange) return false;
    tries_ = 0u;
    return associate();
}

Bytes Station::extension() const noexcept {
    static constexpr uint8_t kHash[] = {244, 1, 0x20};
    return hash_ ? Bytes{kHash, sizeof(kHash)} : Bytes{nullptr, 0u};
}

/* Whether the access point still knows us. kind: 0 the question, 1 the answer to its own */
bool Station::query(uint8_t kind, uint16_t number) noexcept {
    uint8_t f[28];
    head(f, 0xD0u);
    f[1] = 0x40u;
    f[24] = 8u;
    f[25] = kind;
    put16(f + 26, number);
    return w.manage(f, sizeof(f), kPeer, slow(), true);
}

bool Station::associate() noexcept {
    uint8_t *f = room_;
    head(f, 0x00u);
    uint32_t n = 24u;
    put16(f + n, 1u | (secure_ ? 0x10u : 0u) | (five_ ? 0u : 0x420u)); /* short slots and preambles, below 5 GHz */
    put16(f + n + 2u, 1u); /* wakes for every beacon */
    n += 4u;
    f[n++] = 0u;
    f[n++] = name_length_;
    copy(f + n, name_, name_length_);
    n += name_length_;
    const uint32_t first = rate_count_ < 8u ? rate_count_ : 8u;
    f[n++] = 1u;
    f[n++] = uint8_t(first);
    copy(f + n, rate_list_, first);
    n += first;
    if (rate_count_ > first) {
        f[n++] = 50u;
        f[n++] = uint8_t(rate_count_ - first);
        copy(f + n, rate_list_ + first, rate_count_ - first);
        n += rate_count_ - first;
    }
    copy(f + n, rsn_, rsn_length_);
    n += rsn_length_;
    if (has_n_) {
        f[n++] = 45u;
        f[n++] = 26u;
        for (uint32_t i = 0; i < 26u; ++i) f[n + i] = 0u;
        put16(f + n, kCan | (five_ ? kCanWide : 0u));
        f[n + 2u] = 3u;                     /* blocks of up to 64 KiB */
        f[n + 3u] = f[n + 4u] = 0xFFu;      /* two streams */
        f[n + 15u] = 1u;                    /* the same for sending */
        n += 26u;
    }
    if (has_ac_) {
        f[n++] = 191u;
        f[n++] = 12u;
        for (uint32_t i = 0; i < 12u; ++i) f[n + i] = 0u;
        put32(f + n, kCanAc);
        put16(f + n + 4u, kTwoStreams);
        put16(f + n + 8u, kTwoStreams);
        n += 12u;
    }
    if (qos_) {
        static constexpr uint8_t kWmm[] = {221, 7, 0x00, 0x50, 0xF2, 0x02, 0, 1, 0};
        copy(f + n, kWmm, sizeof(kWmm));
        n += sizeof(kWmm);
    }
    const Bytes more = extension();
    copy(f + n, more.data, more.length);
    n += more.length;
    state_ = State::Associate;
    due_ = now_us() + kAnswerUs;
    ++tries_;
    const bool sent = w.manage(f, n, kPeer, slow());
    asked(kAssociation);
    return sent;
}

void Station::fail(uint16_t reason, bool deauthenticated) noexcept {
    if (state_ == State::Idle || state_ == State::Failed) return;
    if (have_channel_) (void)channel(false);
    reason_ = reason ? reason : 1u;
    deauthenticated_ = deauthenticated;
    state_ = State::Failed;
}

void Station::leave(uint16_t reason) noexcept {
    if (state_ == State::Idle) return;
    if (unnumbered_) w.note("[ASTRO-WLAN] %u frames were decrypted, but had no number\n", unnumbered_);
    unnumbered_ = 0u;
    if (arrived_) counts();
    if (state_ == State::Up) {
        uint8_t f[26];
        head(f, 0xC0u);
        put16(f + 24, reason);
        const bool secret = sae_ && secret_;
        if (secret) f[1] = 0x40u;
        (void)w.manage(f, sizeof(f), kPeer, slow(), secret);
    }
    if (have_channel_) (void)channel(false);
    (void)power(false);
    (void)network(false);
    const uint8_t forget[4] = {}; /* this one, number 0 */
    if (known_) (void)w.command(kForgetPeer, 1u, forget, sizeof(forget));
    known_ = false;
    (void)activate(false);
    secret_ = false;
    query_until_ = 0u;
    unsorted();
    state_ = State::Idle;
}

/* ---- What comes ---- */

/* With WPA3, from the keys on: whether a frame that changes something is the access point's, and no copy. Others get no effect */
bool Station::genuine(const Frame &f) noexcept {
    const uint8_t *b = f.data + 24;
    const bool closed = f.data[1] & 0x40u, goodbye = f.data[0] == 0xC0u || f.data[0] == 0xA0u;
    if (closed && !f.decrypted) return false;
    if (!sae_ || !secret_) return true;
    if (f.data[4] & 1u) { /* a goodbye to all: behind it 76, 16, the key's number, that of the frame, 8 bytes that the chip has checked */
        const Bytes proof = element({b + 2, f.length - 26u}, 76u);
        if (f.cipher != 6u || !f.decrypted || !goodbye_index_ || proof.length != 18u || get16(proof.data + 2) != goodbye_index_) return false;
        uint64_t number = 0;
        for (uint32_t i = 6u; i--;) number = number << 8 | proof.data[4u + i];
        if (number <= goodbye_seen_) return false;
        goodbye_seen_ = number;
        return true;
    }
    if (f.data[0] == 0xD0u) { /* some kinds of action are never protected */
        static constexpr uint8_t kOpen[] = {4, 7, 11, 15, 20, 21, 127};
        for (const uint8_t kind : kOpen)
            if (b[0] == kind) return true;
    } else if (!goodbye) {
        return true;
    }
    if (closed) {
        if (f.cipher != 4u || f.number <= managed_seen_) return false;
        managed_seen_ = f.number;
        return true;
    }
    /* "I do not know you": true if it was started again, or somebody's lie. It cannot answer us in the first case */
    if (goodbye && (get16(b) == 6u || get16(b) == 7u) && !query_until_) {
        query_reason_ = get16(b);
        query_next_ = now_us();
        query_until_ = query_next_ + kQueryUs;
    }
    return false;
}

void Station::management(const Frame &f) noexcept {
    if (f.length < 26u || !same(f.data + 16, bssid_, 6u) || !same(f.data + 4, w.mac(), 6u)) {
        /* To all, from our access point: only the goodbyes count */
        if (f.length < 26u || !(f.data[4] & 1u) || !same(f.data + 10, bssid_, 6u) || (f.data[0] != 0xC0u && f.data[0] != 0xA0u)) return;
    }
    if (!genuine(f)) return;
    const uint8_t *b = f.data + 24;
    switch (f.data[0]) {
    case 0xB0u: /* authentication: algorithm, number of the message, status */
        if (state_ == State::Exchange && f.length >= 30u && get16(b) == 3u) return login_(context_, 2u, {b, f.length - 24u});
        if (state_ != State::Authenticate || f.length < 30u || get16(b) != 0u || get16(b + 2) != 2u) return;
        if (get16(b + 4)) return w.note("[ASTRO-WLAN] the authentication is refused, status %u\n", get16(b + 4)), fail(get16(b + 4), true);
        tries_ = 0u;
        if (!associate()) fail(1u, false);
        return;
    case 0x10u: { /* association: capabilities, status, our number */
        if (state_ != State::Associate || f.length < 30u) return;
        if (get16(b + 2)) return w.note("[ASTRO-WLAN] the association is refused, status %u\n", get16(b + 2)), fail(get16(b + 2), false);
        id_ = get16(b + 4) & 0x3FFFu;
        capabilities_ = get16(b);
        if (!network(true) || !peer(2u) || !channel(false) || !power(true)) return fail(1u, false);
        state_ = State::Up;
        return;
    }
    case 0xC0u: return fail(get16(b), true);
    case 0xA0u: return fail(get16(b), false);
    case 0xD0u:
        if (sae_ && secret_ && state_ == State::Up && f.length >= 28u && b[0] == 8u) { /* do we still know each other? */
            if (b[1] == 0u) (void)query(1u, get16(b + 2));
            if (b[1] == 1u && query_until_ && get16(b + 2) == query_) query_until_ = 0u;
            return;
        }
        /* wants to send in blocks: refused, frames would come in another order. Then they come one by one */
        if (state_ == State::Up && f.length >= 33u && b[0] == 3u && b[1] == 0u) {
            uint8_t answer[33];
            const bool secret = sae_ && secret_;
            head(answer, 0xD0u);
            if (secret) answer[1] = 0x40u;
            copy(answer + 24, b, 9u);
            answer[25] = 1u;
            put16(answer + 27, 37u);
            (void)w.manage(answer, sizeof(answer), kPeer, slow(), secret);
        }
        return;
    default: return;
    }
}

/* The parts of one frame have its number, and are good only behind its first part. That one has to be for us: a frame that somebody has changed from
 * "one" to "several in one" begins with something else */
void Station::deliver(const uint8_t *frame, uint32_t length, uint64_t &last, uint64_t number, bool checked, uint8_t part, bool &open) noexcept {
    const bool first = !part || part == 3u;
    if (!first && !open) return;
    if (checked) {
        if (first ? number <= last : number != last) return refused();
        last = number;
    }
    open = part > 1u;
    if (part == 3u && !same(frame, w.mac(), 6u)) return void(open = false);
    if (same(frame + 6, w.mac(), 6u)) return; /* our own, to all, come back */
    ++received_;
    receive_(context_, frame, length);
}

void Station::ethernet(const Frame &f, const uint8_t *frame, uint32_t length) noexcept {
    if (length < 14u || length > 1514u) return;
    const bool login = frame[12] == 0x88u && frame[13] == 0x8Eu;
    if (secure_ && !f.decrypted && !(login && !secret_)) return;
    const bool checked = secure_ && f.decrypted && f.number;
    if (secure_ && f.decrypted && !f.number) ++unnumbered_;
    if (f.group) return f.part ? void() : deliver(frame, length, group_seen_[f.key], f.number, checked, 0u, group_open_);
    if (f.tid < kKinds && order_[f.tid].on && f.numbered()) return sort(f, frame, length, checked);
    const uint8_t row = f.control < 0 || f.numbered() ? f.tid : kNoClass;
    deliver(frame, length, seen_[row], f.number, checked, f.part, open_[row]);
}

void Station::data(const Frame &f) noexcept {
    if (state_ != State::Up) return;
    describe(f);
    if (f.heard && !f.group) heard(f);
    ++arrived_;
    if (arrived_ == 1000u || arrived_ == 10000u || arrived_ == 100000u) counts();
    if (f.piece) return; /* we do not put them together */
    if (f.ethernet) return ethernet(f, f.data, f.length);
    /* 802.11's head and LLC's away, Ethernet's in front */
    const uint8_t *from = f.data;
    if (f.length < 32u || (from[1] & 3u) != 2u || !same(from + 4, w.mac(), 6u) != ((from[4] & 1u) != 0u) || !same(from + 10, bssid_, 6u)) return;
    if (from[0] & 0x40u) return; /* says something, brings nothing */
    uint32_t skip = from[0] & 0x80u ? 26u : 24u;
    const uint8_t *to = from + 4, *by = from + 16;
    if (from[0] & 0x80u && (from[24] & 0x80u)) { /* several in one, each with receiver, sender, length in front. Whole: more than our buffers take */
        if (!f.part || f.length < skip + 14u) return;
        to = from + skip, by = to + 6;
        skip += 14u;
    }
    if (f.length < skip + 8u || !same(from + skip, kSnap, sizeof(kSnap)) || f.length - skip + 6u > sizeof(room_)) return;
    copy(room_, to, 6u);
    copy(room_ + 6, by, 6u);
    copy(room_ + 12, from + skip + 6u, f.length - skip - 6u);
    ethernet(f, room_, f.length - skip + 6u);
}

/* A line for every new way in which the access point sends to us */
void Station::heard(const Frame &f) noexcept {
    const uint16_t way = uint16_t(f.mode << 8 | f.width << 4 | f.streams);
    if (f.step > step_most_) step_most_ = f.step;
    for (uint32_t i = 0; i < way_count_; ++i)
        if (ways_[i] == way) return;
    if (way_count_ == sizeof(ways_) / sizeof(ways_[0])) return;
    ways_[way_count_++] = way;
    w.note("[ASTRO-WLAN] the access point sends with mode %u (0 b, 1 a/g, 2 n, 4 ac), %u MHz, streams field %u, step %u\n", f.mode, 20u << f.width, f.streams, f.step);
}

void Station::counts() const noexcept {
    w.note("[ASTRO-WLAN] %u data frames came; blocks agreed %u times, %u frames behind their order, %u numbers missing; %u copies\n", arrived_, block_count_, late_, missing_, copies_);
}

/* One line for every new kind of frame, the first few: what the real chip tells of them. No addresses */
void Station::describe(const Frame &f) noexcept {
    const uint32_t how = (f.ethernet ? 1u : 0u) | (f.group ? 2u : 0u) | (f.decrypted ? 4u : 0u) | (f.piece ? 8u : 0u) | (f.control >= 0 ? 16u : 0u), qos = f.numbered();
    const uint16_t kind = uint16_t(how | qos << 5 | uint32_t(f.tid & 15u) << 6 | (f.number ? 1u : 0u) << 10 | uint32_t(f.part) << 11);
    for (uint32_t i = 0; i < kinds_count_; ++i)
        if (kinds_seen_[i] == kind) return;
    if (kinds_count_ == sizeof(kinds_seen_) / sizeof(kinds_seen_[0])) return;
    kinds_seen_[kinds_count_++] = kind;
    w.note("[ASTRO-WLAN] a new kind of frame: %x (1 Ethernet, 2 to all, 4 decrypted, 8 a piece, 10 with 802.11's head), QoS %u, class %u, number %u, part %u\n", how, qos, f.tid,
           f.number != 0u, f.part);
}

/* ---- The order in blocks ---- */

/* The rest of the next frame does not come any more */
void Station::close(uint8_t tid) noexcept {
    Order &o = order_[tid];
    if (!o.inside) return;
    o.inside = open_[tid] = false;
    o.next = uint16_t((o.next + 1u) & 0xFFFu);
}

/* Does not wait for what is missing in front of the first frame that is here */
void Station::pass(uint8_t tid) noexcept {
    Order &o = order_[tid];
    close(tid);
    while (o.count && !o.slot[o.next % kWindow]) ++missing_, o.next = uint16_t((o.next + 1u) & 0xFFFu);
    ready(tid);
}

/* Before a new key: what has come under the old one goes on, by the old numbers. They would be too high for the new one's */
void Station::settle() noexcept {
    Event e;
    for (uint32_t n = 0; n < 512u && !taking_ && w.event(e, 0u); ++n) take(e);
    for (uint8_t tid = 0; tid < kKinds; ++tid)
        while (order_[tid].count || order_[tid].inside) pass(tid);
}

/* Hands on what is there without a gap */
void Station::ready(uint8_t tid) noexcept {
    Order &o = order_[tid];
    while (uint8_t &slot = o.slot[o.next % kWindow]) {
        uint8_t which = slot, part = 0u;
        slot = 0u;
        --o.count;
        while (which) {
            Kept &k = kept_[which - 1u];
            which = k.next;
            part = k.part;
            k.used = false;
            deliver(k.data, k.length, seen_[tid], k.number, k.checked, part, open_[tid]);
        }
        o.inside = part > 1u && o.last == o.next;
        if (o.inside) break; /* the rest of this one is still to come */
        open_[tid] = false;
        o.next = uint16_t((o.next + 1u) & 0xFFFu);
    }
    o.since = o.count || o.inside ? now_us() : 0u;
}

/* Everything before that number: out, gaps or not */
void Station::advance(uint8_t tid, uint32_t to) noexcept {
    Order &o = order_[tid];
    for (uint32_t steps = (to - o.next) & 0xFFFu; steps && (o.count || o.inside); steps = (to - o.next) & 0xFFFu) {
        if (o.slot[o.next % kWindow]) {
            ready(tid);
            if (((to - o.next) & 0xFFFu) > 0x7FFu) return; /* came further than that */
        } else {
            if (o.inside) close(tid);
            else ++missing_, o.next = uint16_t((o.next + 1u) & 0xFFFu);
        }
    }
    if (const uint32_t jump = (to - o.next) & 0xFFFu; jump <= 0x7FFu) missing_ += jump, o.next = uint16_t(to);
    ready(tid);
}

void Station::sort(const Frame &f, const uint8_t *frame, uint32_t length, bool checked) noexcept {
    const uint8_t tid = f.tid;
    const uint32_t sequence = uint32_t(f.sequence);
    Order &o = order_[tid];
    o.last = uint16_t(sequence);
    if (o.inside && sequence != o.next) close(tid), ready(tid); /* the parts of a frame come one after the other */
    uint32_t ahead = (sequence - o.next) & 0xFFFu;
    if (ahead > 0x7FFu) return void(++late_); /* had it, or gave it up */
    if (ahead >= kWindow) {
        advance(tid, (sequence - kWindow + 1u) & 0xFFFu);
        ahead = (sequence - o.next) & 0xFFFu;
    }
    uint8_t *slot = &o.slot[sequence % kWindow];
    if (!ahead && !*slot) {
        deliver(frame, length, seen_[tid], f.number, checked, f.part, open_[tid]);
        o.inside = f.part > 1u;
        if (!o.inside) o.next = uint16_t((o.next + 1u) & 0xFFFu);
        if (o.count || o.inside) o.inside ? void(o.since = now_us()) : ready(tid);
        else o.since = 0u;
        return;
    }
    const bool fresh = !*slot;
    if (!fresh) { /* behind the parts that are here, or a copy */
        const Kept *k = &kept_[*slot - 1u];
        while (k->next) k = &kept_[k->next - 1u];
        if (f.part != 1u && f.part != 2u) return;
        if (k->part < 2u || k->number != f.number) return;
    }
    uint32_t tries = 0;
    while (tries < kStored && kept_[free_kept_].used) free_kept_ = (free_kept_ + 1u) % kStored, ++tries;
    if (tries == kStored) { /* no room: better a gap than nothing */
        advance(tid, sequence);
        return sort(f, frame, length, checked);
    }
    Kept &k = kept_[free_kept_];
    copy(k.data, frame, length);
    k.length = uint16_t(length);
    k.number = f.number;
    k.checked = checked;
    k.part = f.part;
    k.next = 0u;
    k.used = true;
    while (*slot) slot = &kept_[*slot - 1u].next;
    *slot = uint8_t(free_kept_ + 1u);
    if (fresh && !o.count++ && !o.inside) o.since = now_us();
}

/* The end of an agreement: what waits goes on, gaps or not */
void Station::stop(uint8_t tid) noexcept {
    Order &o = order_[tid];
    if (o.on && (o.count || o.inside)) advance(tid, (o.next + kWindow) & 0xFFFu);
    o = Order{};
}

void Station::unsorted() noexcept {
    for (Order &o : order_) o = Order{};
    for (Kept &k : kept_) k.used = false;
}

uint64_t Station::due() const noexcept {
    uint64_t first = state_ >= State::Channel && state_ <= State::Associate ? due_ : 0u;
    if (query_until_ && (!first || query_next_ < first)) first = query_next_;
    for (const Order &o : order_)
        if ((o.count || o.inside) && (!first || o.since + kGapUs < first)) first = o.since + kGapUs;
    return first;
}

void Station::take(const Event &e) noexcept {
    if (e.frame) {
        Frame f;
        if (!Wifi::open(e, f)) return;
        if (f.ethernet) return data(f);
        if (f.length < 24u) return;
        const uint8_t type = f.data[0] >> 2 & 3u;
        if (state_ != State::Idle && f.dbm > -128 && same(f.data + 10, bssid_, 6u)) dbm_ = f.dbm;
        if (state_ != State::Idle && same(f.data + 10, bssid_, 6u)) ++(f.data[0] == 0x80u ? beacons_ : others_);
        if (type == 2u) return data(f);
        if (type) return;
        if (f.data[0] == 0x80u || f.data[0] == 0x50u) {
            if (beacon_) beacon_(context_, e);
            return;
        }
        return management(f);
    }
    if (e.id == Wifi::kScanDone && e.length && e.data[0] == w.last_scan()) scanning_ = false;
    if (e.id == kChannelIsOurs && e.length >= 4u && state_ == State::Channel && e.data[1] == token_) {
        if (e.data[2] || !peer(0u)) return fail(1u, false);
        known_ = true;
        if (sae_) {
            state_ = State::Exchange;
            due_ = now_us() + kExchangeUs;
            return login_(context_, 1u, {nullptr, 0u});
        }
        if (!authenticate()) fail(1u, false);
    }
    /* The firmware has agreed on blocks with the access point: 1 token; 2 kind, in bits 2 to 5; 2 time; 2 the first number, from bit 4 */
    if (e.id == kBlocks && e.length >= 8u && state_ == State::Up) {
        const uint8_t tid = uint8_t(get16(e.data + 2) >> 2 & 15u);
        if (tid < kKinds) {
            stop(tid);
            order_[tid].on = true;
            if (!block_count_++) w.note("[ASTRO-WLAN] the first blocks: class %u, from number %u\n", tid, get16(e.data + 6) >> 4);
            order_[tid].next = get16(e.data + 6) >> 4;
        }
    }
    if (e.id == Wifi::kSent && e.length >= 6u) told(e);
    if (e.id == kQuality) asked_ = 0u;
    if (e.id == kQuality && e.length >= 4u) mbps_ = get16(e.data + 2) / 2u; /* of network 0: level, quality, 2 for the rate in 500 kbit/s */
    if (e.id == kNoBlocks && e.length >= 2u && e.data[1] < kKinds) stop(e.data[1]);
    if (e.id == kNoBeacons && state_ == State::Up) return fail(4u, false);
    const bool known = e.id == Wifi::kScanDone || e.id == Wifi::kSent || (e.id >= 0x0Au && e.id <= 0x11u) || e.id == kQuality;
    if (!known && state_ == State::Up && others_logged_ < 12u) ++others_logged_, w.note("[ASTRO-WLAN] the firmware says %x, %u bytes: %08x\n", e.id, e.length, e.length >= 4u ? get16(e.data) | uint32_t(get16(e.data + 2)) << 16 : 0u);
    if (e.id == kAway && e.length >= 4u && state_ == State::Up && away_ != (e.data[1] != 0u)) {
        away_ = e.data[1] != 0u;
        if (away_logged_ < 8u) ++away_logged_, w.note(away_ ? "[ASTRO-WLAN] the chip is away from our channel\n" : "[ASTRO-WLAN] the chip is back on our channel\n", 0u);
    }
}

/* A few copies are normal. Many mean that we read their numbers wrongly */
void Station::refused() noexcept {
    if (++copies_ == 16u || copies_ == 256u) w.note("[ASTRO-WLAN] %u frames of this connection were refused as copies of older ones\n", copies_);
}

/* What became of a request of ours: 1 its packet, 1 status (0: acknowledged, 1 too late, 3 no acknowledgement, 33 the firmware did not send it), 5: 1 the tries */
void Station::told(const Event &e) noexcept {
    const uint8_t step = steps_[e.data[0] & 0x7Fu];
    if (!step) return;
    steps_[e.data[0] & 0x7Fu] = kNoStep;
    if (step == kData) {
        if (data_status_ != e.data[1] && data_logged_ < 8u) ++data_logged_, w.note("[ASTRO-WLAN] data to the access point: status %u (0: acknowledged), %u tries\n", e.data[1], e.data[5]);
        data_status_ = e.data[1];
        return;
    }
    if (step != kLogin) step_status_ = e.data[1];
    w.note("[ASTRO-WLAN] step %u (1 authentication, 2 association, 3 login) went out: status %u (0: acknowledged), %u tries\n", step, e.data[1], e.data[5]);
}

void Station::unanswered() noexcept {
    if (state_ == State::Channel) return w.note("[ASTRO-WLAN] the firmware does not give us the channel\n", 0u);
    w.note("[ASTRO-WLAN] no answer to step %u (1 authentication, 2 association); the last request's status %u (0: acknowledged, 255: not told); heard from the access point: %u beacons, %u others\n",
           state_ == State::Associate ? 2u : 1u, step_status_, beacons_, others_);
}

bool Station::poll(uint32_t wait_us) noexcept {
    Event e;
    uint32_t n = 0;
    while (n < 64u && w.event(e, n ? 0u : wait_us)) {
        const State before = state_;
        heard_ = now_us();
        taking_ = true;
        take(e);
        taking_ = false;
        n = state_ == State::Up && before != state_ ? 64u : n + 1u; /* the caller prepares itself for the frames that follow */
    }
    for (uint8_t tid = 0; tid < kKinds; ++tid) {
        Order &o = order_[tid];
        if (!(o.count || o.inside) || now_us() < o.since + kGapUs) continue;
        pass(tid);
    }
    if (state_ >= State::Channel && state_ <= State::Associate && now_us() >= due_) {
        if (state_ == State::Channel || state_ == State::Exchange || tries_ >= kTries) unanswered(), fail(state_ == State::Channel ? 1u : 2u, false);
        else if (!(state_ == State::Authenticate ? authenticate() : associate())) fail(1u, false);
    }
    if (asked_ && state_ == State::Up && now_us() - asked_ > kSilentUs) w.give_up("[CONNAC] the firmware is stuck: no answer\n");
    if (full_ && (!w.sending() || w.returned() != returned_)) full_ = 0u;
    if (full_ && now_us() - full_ > kFullUs) full_ = 0u, w.give_up("[CONNAC] the firmware is stuck: it gives no buffer back\n");
    if (query_until_ && state_ == State::Up && now_us() >= query_next_) {
        if (now_us() >= query_until_) {
            query_until_ = 0u;
            fail(query_reason_, true);
        } else {
            (void)query(0u, ++query_);
            query_next_ = now_us() + kQueryStepUs;
        }
    }
    return n == 64u;
}

Wifi::Sent Station::send(const uint8_t *frame, uint32_t length) noexcept {
    if (state_ != State::Up || length < 14u) return Wifi::Sent::No;
    const bool login = frame[12] == 0x88u && frame[13] == 0x8Eu;
    if (secure_ && !secret_ && !login) return Wifi::Sent::No;
    const bool sample = !login && !(frame[0] & 1u) && now_us() >= data_next_;
    const Wifi::Sent sent = w.data(frame, length, kPeer, secret_, has_n_ && !login, login || sample);
    if (sample && sent == Wifi::Sent::Yes) data_next_ = now_us() + 1000000u, steps_[w.last_packet() & 0x7Fu] = kData;
    if (sent == Wifi::Sent::Full && !full_) full_ = now_us(), returned_ = w.returned();
    if (login && sent == Wifi::Sent::Yes) steps_[w.last_packet() & 0x7Fu] = kLogin;
    return sent;
}

} // namespace astro::connac
