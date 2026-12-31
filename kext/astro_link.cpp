// SPDX-License-Identifier: MIT
/* See astro_link.hpp */
#include "cyw43455_link.hpp" /* astro_link.hpp, under the name that Malum's files know */

namespace malum::wifi_native {

using astro::connac::Bytes;
Radio g_radio{};

namespace {

uint8_t primary_of(uint16_t spec) noexcept { return uint8_t(spec & 0xFFu); }
uint16_t spec_of(unsigned channel) noexcept { return uint16_t((channel > 14u ? 0xD000u : 0x1000u) | channel); }

/* On the others the chip only listens until a network is heard: the rules differ between countries, and we do not know where we are */
constexpr uint8_t kAsk[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 36, 40, 44, 48};
constexpr uint8_t kListen[] = {12, 13, 52, 56, 60, 64, 100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140, 144, 149, 153, 157, 161, 165};

/* The access point to join, among those that a scan hears */
struct Choice {
    static void *operator new(size_t, void *room) noexcept { return room; }
    ByteView ssid;
    const uint8_t *bssid;
    StationBss &selected;
    bool open, sae;
    ControlLink::CandidateRank rank;
    void *rank_context;
    ControlLink::ScanReport on_selected;
    void *selected_context;
    uint16_t capabilities = 0, interval = 0;
    uint32_t selected_rank = UINT32_MAX, bytes = 0;
    bool found = false;
    uint8_t elements[1024]{};
};

void choose(void *context, const ScanBss &bss) {
    auto &c = *static_cast<Choice *>(context);
    ScanBss named = bss;
    if (c.rank && hidden_ssid(bss.ssid)) named.ssid = c.ssid;
    if (!matches_personal_network(named, c.ssid, c.bssid)) return;
    const uint32_t rank = c.rank ? c.rank(c.rank_context, bss) : 0u;
    if (rank == UINT32_MAX || (c.found && (rank > c.selected_rank || (rank == c.selected_rank && bss.rssi <= c.selected.rssi)))) return;
    const auto rsn = find_ie(bss.information_elements, 48);
    if (!c.open && !rsn_personal(rsn, c.sae)) return;
    if (bss.information_elements.count > sizeof(c.elements) || rsn.count > sizeof(c.selected.rsn)) return;
    c.selected = StationBss{};
    mem_copy(c.selected.bssid, bss.bssid, 6);
    c.selected.chanspec = bss.chanspec;
    c.selected.channel = bss.control_channel;
    c.selected.rssi = bss.rssi;
    if (!c.open && rsn.count) {
        c.selected.rsn_bytes = uint16_t(rsn.count);
        mem_copy(c.selected.rsn, rsn.bytes, rsn.count);
    }
    const auto extension = find_ie(bss.information_elements, 244);
    if (c.sae && extension.count <= sizeof(c.selected.rsnxe)) {
        c.selected.rsnxe_bytes = uint8_t(extension.count);
        mem_copy(c.selected.rsnxe, extension.bytes, extension.count);
        c.selected.sae_h2e = extension.count >= 3u && (extension.bytes[2] & 0x20u);
    }
    c.bytes = uint32_t(bss.information_elements.count);
    mem_copy(c.elements, bss.information_elements.bytes, c.bytes);
    c.capabilities = bss.capability;
    c.interval = bss.beacon_interval;
    c.selected_rank = rank;
    c.found = true;
    if (c.on_selected) c.on_selected(c.selected_context, named);
}

} // namespace

ControlLink::ControlLink() noexcept : st_(*g_radio.wifi, now_usec, receive, beacon, this, login) {}

void ControlLink::receive(void *context, const uint8_t *frame, uint32_t length) {
    auto &link = *static_cast<ControlLink *>(context);
    const ByteView view{frame, length};
    if (link.input_ && (link.station_ == Station::Connected || eapol_frame(view))) link.input_(link.input_context_, view);
}

void ControlLink::login(void *context, unsigned what, Bytes body) {
    auto &link = *static_cast<ControlLink *>(context);
    if (link.login_) link.login_(link.input_context_, what, {body.data, body.length});
}

/* A beacon, or the answer to a question for networks: head, 8 bytes of time, interval, capabilities, elements */
void ControlLink::beacon(void *context, const astro::connac::Event &e) {
    auto &link = *static_cast<ControlLink *>(context);
    astro::connac::Frame f;
    if (!link.report_ || !astro::connac::Wifi::open(e, f) || f.ethernet || f.length < 36u) return;
    ScanBss bss{};
    mem_copy(bss.bssid, f.data + 16, 6);
    bss.beacon_interval = load_le16(f.data + 32);
    bss.capability = load_le16(f.data + 34);
    bss.rssi = f.dbm;
    size_t whole = 36u;
    while (whole + 2u <= f.length && whole + 2u + f.data[whole + 1u] <= f.length) whole += 2u + f.data[whole + 1u];
    bss.information_elements = {f.data + 36, whole - 36u};
    const auto name = find_ie(bss.information_elements, 0), own = find_ie(bss.information_elements, 3), ht = find_ie(bss.information_elements, 61);
    if (name.count > 34u) return;
    if (name.count) bss.ssid = {name.bytes + 2, name.count - 2u};
    /* Neighbouring channels are heard, too: what it says itself counts */
    bss.control_channel = own.count == 3u ? own.bytes[2] : ht.count >= 3u ? ht.bytes[2] : f.channel;
    bss.chanspec = spec_of(bss.control_channel);
    link.report_(link.report_context_, bss);
}

bool ControlLink::prepare_station(ReceiveData receive_data, ExternalAuth login, RoamStarted, void *context) noexcept {
    input_ = receive_data;
    input_context_ = context;
    login_ = login;
    return true;
}

void ControlLink::read_channels(native::FirmwareScanChannels &channels) const noexcept {
    channels.count = 0;
    const auto add = [&](unsigned number, bool ask) {
        uint16_t flags = uint16_t((number > 14u ? native::kChannel5Ghz : native::kChannel2Ghz) | native::kChannel20Mhz);
        if (ask) flags = uint16_t(flags | native::kChannelActive);
        if (number >= 52u && number <= 144u) flags = uint16_t(flags | native::kChannelDfs);
        channels.entries[channels.count++] = {spec_of(number), flags};
    };
    for (const uint8_t n : kAsk) add(n, true);
    for (const uint8_t n : kListen) add(n, false);
    mem_copy(channels.country, country_, sizeof(channels.country));
}

/* The list above holds in every country, so there is nothing to change in it */
bool ControlLink::set_country(const char country[3]) noexcept {
    country_[0] = country[0], country_[1] = country[1], country_[2] = country_[3] = 0;
    return true;
}

bool ControlLink::set_radio_power(bool on) noexcept {
    if (!on) (void)disconnect();
    return true;
}

bool ControlLink::set_cur_etheraddr(const uint8_t mac[6]) noexcept {
    (void)disconnect();
    st_.set_mac(mac);
    return true;
}

bool ControlLink::read_rssi(int16_t &dbm) noexcept {
    dbm = st_.dbm();
    return station_ != Station::Idle && dbm > -128;
}

bool ControlLink::read_rate(uint32_t &mbps) noexcept {
    mbps = st_.mbps();
    st_.ask(); /* for the next time */
    return mbps != 0u;
}

bool ControlLink::scan(void *, ScanReport report, void *context, ScanCompletion *completion, const EscanTarget *target) noexcept {
    constexpr uint64_t kLimitUs = 10000000u;
    if (completion) *completion = {};
    uint8_t channels[64];
    Bytes names[4];
    astro::connac::Search wish{channels, 0u, target && target->active, names, 0u};
    if (target) {
        for (unsigned i = 0; i < target->channel_count && wish.count < sizeof(channels); ++i) channels[wish.count++] = primary_of(target->channels[i]);
        if (target->active)
            for (unsigned i = 0; i < target->ssid_count && wish.name_count < 4u; ++i)
                if (target->ssids[i].count) names[wish.name_count++] = {target->ssids[i].bytes, uint32_t(target->ssids[i].count)};
    }
    const uint64_t begin = now_usec();
    report_ = report;
    report_context_ = context;
    stopped_ = false;
    bool ok = st_.scan(&wish);
    ++counters_->scans;
    while (ok && st_.scanning()) {
        if (!service()) {
            ok = false;
            break;
        }
        if (!st_.scanning()) break;
        if (during_ && !during_(during_context_)) {
            stopped_ = true;
            ++counters_->scans_stopped;
        } else if (!during_) {
            kpi_IOSleep(5u);
        }
        if (stopped_ || now_usec() - begin > kLimitUs) {
            if (!stopped_ && st_.silent(5000000u)) g_radio.wifi->give_up("[CONNAC] the firmware is stuck: a scan without an end\n");
            st_.stop_scan();
            ok = false;
        }
    }
    report_ = nullptr;
    report_context_ = nullptr;
    const uint64_t ms = (now_usec() - begin) / 1000u;
    if (ms > counters_->longest_scan_ms) counters_->longest_scan_ms = ms;
    if (completion && (ok || stopped_)) *completion = {true, stopped_ ? kEventAborted : kEventSuccess};
    klog("[ASTRO-WLAN] scan: %u channels, %u ms, %s\n", wish.count, uint32_t(ms), ok ? "complete" : stopped_ ? "stopped" : "failed");
    return ok;
}

bool ControlLink::join_native(ByteView ssid, ByteView rsn, const uint8_t *wanted_bssid, StationBss &bss, bool sae, bool open, const uint8_t *pmk, unsigned pmk_len,
                              bool pmk_passphrase, CandidateRank rank, void *rank_context, ScanReport on_selected, void *selected_context, const JoinScan *scans,
                              unsigned scan_count) noexcept {
    static constexpr uint8_t kWpa2[]{48, 20, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0, 0x00, 0x0F, 0xAC, 2, 0, 0};
    static constexpr uint8_t kWpa3[]{48, 20, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0, 0x00, 0x0F, 0xAC, 8, 0xC0, 0}; /* protected management frames, too */
    if (!ssid.count || ssid.count > 32u || !ssid.bytes) return false;
    if (open) sae = false;
    if (open) rsn = {};
    else if (!rsn.count) rsn = {sae ? kWpa3 : kWpa2, sizeof(kWpa2)};
    if (!open && (!rsn_personal(rsn, sae) || rsn.count > sizeof(rsn_))) return klog("[ASTRO-WLAN] a kind of security that this driver cannot do\n"), false;
    if (!open && !sae && pmk && pmk_len && (pmk_passphrase || pmk_len != 32u)) return klog("[ASTRO-WLAN] no usable key for this network\n"), false;
    if (station_ != Station::Idle) (void)disconnect();
    void *room = kpi_IOMallocData(sizeof(Choice));
    if (!room) return false;
    rsn_bytes_ = unsigned(rsn.count);
    if (rsn_bytes_) mem_copy(rsn_, rsn.bytes, rsn_bytes_);
    /* We protect management frames with WPA3 only, so with WPA2 we do not say that we could. With no key for the handshake here, macOS does it, and what it says counts */
    unsigned at = 8u;
    for (unsigned list = 0; list < 2u && at + 2u <= rsn_bytes_; ++list) at += 2u + 4u * load_le16(rsn_ + at);
    if (!sae && pmk && pmk_len && at + 2u <= rsn_bytes_) rsn_[at] &= 0x7Fu;
    auto *choice = new (room) Choice{ssid, wanted_bssid, bss, open, sae, rank, rank_context, on_selected, selected_context};
    static constexpr JoinScan kEverywhere{nullptr, 0, false};
    if (!scans || !scan_count) scans = &kEverywhere, scan_count = 1;
    stopped_ = false;
    for (unsigned step = 0; step < scan_count && !choice->found && !stopped_; ++step) {
        const EscanTarget target{scans[step].active, scans[step].channels, scans[step].count, &ssid, scans[step].active ? 1u : 0u};
        (void)scan(nullptr, choose, choice, nullptr, &target);
    }
    bool ok = choice->found && !stopped_;
    if (!ok) klog("[ASTRO-WLAN] the network to join was not heard\n");
    if (ok) {
        astro::connac::Station::Target target{};
        mem_copy(target.bssid, bss.bssid, 6);
        target.channel = bss.channel;
        target.name = ssid.bytes;
        target.name_length = uint8_t(ssid.count);
        target.capabilities = choice->capabilities;
        target.beacon_interval = choice->interval;
        target.elements = {choice->elements, choice->bytes};
        target.rsn = {rsn_, rsn_bytes_};
        target.sae = sae;
        ok = st_.join(target);
    }
    kpi_IOFreeData(choice, sizeof(Choice));
    if (!ok) return false;
    open_ = open;
    sae_ = sae;
    host_keys_ = !open && pmk && pmk_len;
    pairwise_ = group_ = integrity_ = false;
    reason_ = 0;
    deauth_ = true;
    mem_copy(ssid_, ssid.bytes, ssid_bytes_ = unsigned(ssid.count));
    mem_copy(bssid_, bss.bssid, 6);
    station_ = Station::Joining;
    ++counters_->join_tries;
    klog("[ASTRO-WLAN] joining on channel %u, %d dBm, WPA3 %u\n", bss.channel, int(bss.rssi), sae);
    return true;
}

bool ControlLink::service() noexcept {
    using State = astro::connac::Station::State;
    if (g_radio.wifi->broken()) return false; /* the driver starts it again */
    if (g_radio.test_stop_us && now_usec() > g_radio.test_stop_us) {
        g_radio.test_stop_us = 0u;
        const uint8_t off[4] = {1u};
        klog("[ASTRO-WLAN] TEST: stops the firmware\n");
        (void)g_radio.wifi->command(0x04u, 1u, off, sizeof(off));
    }
    more_ = st_.poll(0u);
    if (st_.state() == State::Failed && station_ != Station::Idle && station_ != Station::Failed) {
        reason_ = st_.reason();
        deauth_ = st_.deauthenticated();
        klog("[ASTRO-WLAN] %s, reason %u\n", station_ == Station::Joining ? "the access point refuses or does not answer" : "the network is gone", reason_);
        station_ = Station::Failed;
    } else if (st_.state() == State::Up && station_ == Station::Joining) {
        klog("[ASTRO-WLAN] associated\n");
        station_ = open_ ? Station::Connected : Station::Associated;
    }
    return true;
}

bool ControlLink::disconnect() noexcept {
    st_.leave();
    station_ = Station::Idle;
    pairwise_ = group_ = integrity_ = host_keys_ = sae_ = false;
    return true;
}

void ControlLink::abandon(uint16_t reason) noexcept {
    if (station_ == Station::Idle) return;
    reason_ = reason;
    station_ = Station::Failed;
}

unsigned ControlLink::association_rsn(uint8_t *out, uint8_t *rsnxe, unsigned &rsnxe_bytes) noexcept {
    const Bytes more = st_.extension();
    rsnxe_bytes = more.length;
    mem_copy(rsnxe, more.data, more.length);
    mem_copy(out, rsn_, rsn_bytes_); /* we have made that request ourselves */
    return rsn_bytes_;
}

bool ControlLink::set_ccmp_key(bool pairwise, unsigned index, const uint8_t *key, const uint8_t *rsc) noexcept {
    uint64_t number = 0;
    for (unsigned i = 6; rsc && i--;) number = number << 8 | rsc[i];
    if (!st_.key(pairwise, index, key, number)) return false;
    (pairwise ? pairwise_ : index > 3u ? integrity_ : group_) = key != nullptr;
    return true;
}

bool ControlLink::authorize() noexcept {
    if ((station_ != Station::Associated && station_ != Station::Connected) || !pairwise_ || !group_ || (sae_ && !integrity_)) return false;
    if (station_ != Station::Connected) klog("[ASTRO-WLAN] connected\n");
    station_ = Station::Connected;
    return true;
}

ControlLink::Tx ControlLink::send_data(ByteView packet) noexcept {
    switch (st_.send(packet.bytes, uint32_t(packet.count))) {
    case astro::connac::Wifi::Sent::Yes: return Tx::Sent;
    case astro::connac::Wifi::Sent::Full: return ++counters_->tx_blocked, Tx::Blocked;
    default: return Tx::Failed;
    }
}

void RadioWake::kick() noexcept {
    __atomic_store_n(&kicked_, true, __ATOMIC_RELEASE);
    g_radio.signal();
}

bool RadioWake::wait(uint64_t deadline_abs) noexcept {
    const uint32_t from = g_radio.ticket();
    if (__atomic_exchange_n(&kicked_, false, __ATOMIC_ACQ_REL)) return true;
    uint64_t now = 0, ns = 0;
    kpi_clock_get_uptime(&now);
    if (deadline_abs <= now) return false;
    kpi_absolutetime_to_nanoseconds(deadline_abs - now, &ns);
    uint64_t us = ns / 1000u + 1u;
    if (const uint64_t due = link_.due()) {
        const uint64_t at = now_usec();
        if (due <= at) return true;
        if (due - at < us) us = due - at;
    }
    return g_radio.wifi->idle(from, uint32_t(us));
}

} // namespace malum::wifi_native
