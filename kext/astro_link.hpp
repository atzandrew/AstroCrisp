// SPDX-License-Identifier: MIT
/* The Astro's Wi-Fi chip for the part of Malum's Wi-Fi driver that talks to macOS (IO80211, Skywalk, the WPA2 handshake). There a class
 * ControlLink stands for the chip; build.py puts this file in the place of the Raspberry Pi's. Everything runs on that driver's one thread,
 * except RadioWake::kick(). */
#pragma once
#include "astro_station.hpp"
#include "cyw43455_scan.hpp"
#include "cyw43455_station.hpp"
#include "wifi_fast.hpp"
#include "wifi_link_report.hpp"
#include "wifi_native_channels.hpp"
#include "vma2_kpi.hpp"

namespace malum::wifi_native {

struct LinkCounters {
    uint64_t frames, gloms, glom_frames;
    uint64_t tx_blocked, tx_dropped, rx_no_buffer, rx_refused;
    uint64_t scans, scans_stopped, longest_scan_ms;
    uint64_t stale_replies, longest_query_us;
    uint64_t restarts, links_lost;
    uint64_t join_tries, short_tries, long_tries;
};

struct JoinScan {
    const uint16_t *channels;
    unsigned count;
    bool active;
};

/* What the chip and the kernel's side of its interrupt offer. astro_wlan.cpp has it */
struct Radio {
    astro::connac::Wifi *wifi;
    uint32_t (*ticket)();
    void (*signal)();
    bool (*restart)(); /* the chip's power off and on, everything into it again. On the driver's thread */
    uint64_t test_stop_us; /* only for a test: then the firmware is stopped behind the driver's back. 0: never */
};
extern Radio g_radio;

class ControlLink {
  public:
    enum class Station : uint8_t { Idle, Joining, Associated, Connected, Roaming, Failed };
    enum class Tx : uint8_t { Sent, Blocked, Failed };
    using ReceiveData = void (*)(void *, ByteView);
    using ExternalAuth = void (*)(void *, unsigned, ByteView);
    using RoamStarted = void (*)(void *);
    using DuringScan = bool (*)(void *);
    using ScanReport = void (*)(void *, const ScanBss &);
    using CandidateRank = uint32_t (*)(void *, const ScanBss &) noexcept;
    struct ScanCompletion {
        bool received;
        uint32_t firmware_status;
    };

    ControlLink() noexcept;
    ControlLink(const ControlLink &) = delete;
    ControlLink &operator=(const ControlLink &) = delete;

    bool prepare_station(ReceiveData receive, ExternalAuth login, RoamStarted, void *context) noexcept;
    void read_channels(native::FirmwareScanChannels &channels) const noexcept;
    bool join_native(ByteView ssid, ByteView rsn, const uint8_t *wanted_bssid, StationBss &bss, bool sae, bool open, const uint8_t *pmk, unsigned pmk_len,
                     bool pmk_passphrase, CandidateRank rank = nullptr, void *rank_context = nullptr, ScanReport on_selected = nullptr,
                     void *selected_context = nullptr, const JoinScan *scans = nullptr, unsigned scan_count = 0) noexcept;
    bool scan(void *, ScanReport report, void *context, ScanCompletion *completion, const EscanTarget *target) noexcept;
    bool disconnect() noexcept;
    bool service() noexcept;
    Tx send_data(ByteView packet) noexcept;
    Tx send_data_in_place(uint8_t *frame, size_t payload_bytes) noexcept { return send_data({frame + kStationFrameHead, payload_bytes}); }

    bool set_cur_etheraddr(const uint8_t mac[6]) noexcept;
    bool set_ccmp_key(bool pairwise, unsigned index, const uint8_t *key, const uint8_t *rsc) noexcept;
    bool clear_keys() noexcept { return true; } /* they go with the access point, in disconnect() */
    bool authorize() noexcept;
    bool set_country(const char country[3]) noexcept;
    bool set_radio_power(bool on) noexcept;
    unsigned association_rsn(uint8_t *out, uint8_t *rsnxe, unsigned &rsnxe_bytes) noexcept;
    void abandon(uint16_t reason) noexcept;

    /* WPA3: Malum's SaeJoin makes the exchange, we carry it and associate after it. Its key goes by no name (PMKID) in our request */
    bool send_sae(ByteView body, const StationBss &) noexcept { return st_.say({body.bytes, uint32_t(body.count)}); }
    bool finish_sae(const uint8_t *) noexcept { return st_.accepted(); }
    bool sae() const noexcept { return sae_; }
    bool firmware_sae_pwe() const noexcept { return true; } /* the newer way to the key, where the access point has it */
    /* The firmware does not change the access point by itself */
    bool confirm_wpa2_roam(StationBss &, uint8_t *, unsigned &, ScanReport = nullptr, void * = nullptr) noexcept { return false; }

    bool read_rssi(int16_t &dbm) noexcept;
    bool read_rate(uint32_t &mbps) noexcept;
    uint64_t due() const noexcept { return st_.due(); }
    /* Not asked of the firmware yet: no value then */
    bool read_noise(int16_t &) noexcept { return false; }
    bool read_rate_word(uint32_t &) noexcept { return false; }
    bool read_tx_power(uint8_t &) noexcept { return false; }
    bool read_totals(FirmwareTotals &) noexcept { return false; }

    Station station() const noexcept { return station_; }
    const uint8_t *bssid() const noexcept { return bssid_; }
    const uint8_t *eapol_peer() const noexcept { return bssid_; }
    bool fw_supplicant() const noexcept { return host_keys_; } /* there: whether the driver itself does the handshake with the key that macOS gave */
    ByteView last_assoc_rsn() const noexcept { return {rsn_, rsn_bytes_}; }
    ByteView ssid() const noexcept { return {ssid_, ssid_bytes_}; }
    uint16_t last_disconnect_reason() const noexcept { return reason_; }
    bool last_disconnect_deauth() const noexcept { return deauth_; }
    bool has_rx_pending() const noexcept { return more_; }
    unsigned frames_received() const noexcept { return st_.received(); }
    void set_fast(uint32_t) noexcept {}
    void set_diagnostics(uint32_t) noexcept {}
    void set_counters(LinkCounters &counters) noexcept { counters_ = &counters; }
    void set_during_scan(DuringScan during, void *context) noexcept { during_ = during, during_context_ = context; }

  private:
    static void receive(void *context, const uint8_t *frame, uint32_t length);
    static void beacon(void *context, const astro::connac::Event &e);
    static void login(void *context, unsigned what, astro::connac::Bytes body);
    astro::connac::Station st_;
    ReceiveData input_ = nullptr;
    void *input_context_ = nullptr;
    ExternalAuth login_ = nullptr;
    DuringScan during_ = nullptr;
    void *during_context_ = nullptr;
    LinkCounters none_{};
    LinkCounters *counters_ = &none_;
    ScanReport report_ = nullptr;
    void *report_context_ = nullptr;
    Station station_ = Station::Idle;
    bool host_keys_ = false, open_ = false, sae_ = false, pairwise_ = false, group_ = false, integrity_ = false, more_ = false, deauth_ = true, stopped_ = false;
    uint16_t reason_ = 0;
    uint8_t bssid_[6]{}, ssid_[32]{}, rsn_[kRsnIeMax]{};
    char country_[4]{};
    unsigned ssid_bytes_ = 0, rsn_bytes_ = 0;
};

/* Lets the driver's thread sleep until the chip has something, or somebody has something for it */
class RadioWake {
  public:
    explicit RadioWake(ControlLink &link) noexcept : link_(link) {}
    bool start() noexcept { return g_radio.wifi != nullptr; }
    bool rearm_after_drain(unsigned = 0) noexcept { return true; }
    bool wait(uint64_t deadline_abs) noexcept;
    void kick() noexcept;

  private:
    ControlLink &link_;
    bool kicked_ = false;
};

} // namespace malum::wifi_native
