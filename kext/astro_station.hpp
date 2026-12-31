// SPDX-License-Identifier: MIT
/* Joining a network with the chip: the firmware leaves the talk with the access point (authentication, association) and the keys to us.
 * One thread uses all of this. poll() has to be called whenever something may have come, and by the time that due() says. */
#pragma once
#include "astro_connac.hpp"

namespace astro::connac {

/* The first element of that kind, with its two bytes in front */
Bytes element(Bytes all, uint8_t id) noexcept;

class Station {
  public:
    enum class State : uint8_t { Idle, Channel, Authenticate, Exchange, Associate, Up, Failed };
    struct Target {
        uint8_t bssid[6], channel, name_length;
        const uint8_t *name;
        uint16_t capabilities, beacon_interval;
        Bytes elements; /* of its beacon */
        Bytes rsn;      /* the element for our request, nothing: an open network */
        bool sae;       /* WPA3: Login does the authentication, and management frames are protected */
    };
    /* A frame for macOS, with Ethernet's head */
    using Receive = void (*)(void *context, const uint8_t *frame, uint32_t length);
    using Beacon = void (*)(void *context, const Event &e);
    /* WPA3's authentication is made elsewhere: 1, now it can begin; 2, what the access point says, from the algorithm's number on. May only take notes */
    using Login = void (*)(void *context, unsigned what, Bytes body);

    Station(Wifi &wifi, uint64_t (*now)(), Receive receive, Beacon beacon, void *context, Login login = nullptr)
        : w(wifi), now_us(now), receive_(receive), beacon_(beacon), context_(context), login_(login) {}
    static void *operator new(size_t, void *room) noexcept { return room; }

    bool join(const Target &target) noexcept;
    void leave(uint16_t reason = 3u) noexcept;
    void set_mac(const uint8_t *mac) noexcept;
    /* Takes what has come, waits for something for that long at most. True: there may be more */
    bool poll(uint32_t wait_us) noexcept;
    /* WPA3, while exchanging(): our part of the talk, from the algorithm's number on; and the association, once both sides know the password */
    bool say(Bytes body) noexcept;
    bool accepted() noexcept;
    bool exchanging() const noexcept { return state_ == State::Exchange; }
    /* What the request for association has about the way from the password to the key, nothing: only the old one */
    Bytes extension() const noexcept;
    /* CCMP. pairwise: for what is between the access point and us, otherwise from it to all. 4 and 5: for the management frames to all, BIP */
    bool key(bool pairwise, uint32_t index, const uint8_t *key, uint64_t number) noexcept;
    Wifi::Sent send(const uint8_t *frame, uint32_t length) noexcept;

    /* When poll() has something to do although nothing comes. 0: never */
    uint64_t due() const noexcept;
    State state() const noexcept { return state_; }
    uint16_t reason() const noexcept { return reason_; }
    bool deauthenticated() const noexcept { return deauthenticated_; }
    int8_t dbm() const noexcept { return dbm_; }
    /* What the firmware sends with. ask() gets a new number, which comes with a later poll(). 0: not known yet */
    uint32_t mbps() const noexcept { return state_ == State::Up ? mbps_ : 0u; }
    void ask() noexcept;
    uint32_t received() const noexcept { return received_; }
    uint32_t unnumbered() const noexcept { return unnumbered_; }
    bool scanning() const noexcept { return scanning_; }
    /* Whether nothing at all has come from the chip for that long */
    bool silent(uint64_t us) const noexcept { return now_us() - heard_ > us; }
    bool scan(const Search *wish) noexcept;
    void stop_scan() noexcept { (void)w.stop_scan(); }

  private:
    static constexpr uint8_t kPeer = 4u, kGroup = 5u, kNone = 0xFFu; /* the chip's table of stations: the access point, and its keys for all */
    Wifi &w;
    uint64_t (*const now_us)();
    const Receive receive_;
    const Beacon beacon_;
    void *const context_;
    const Login login_;
    State state_ = State::Idle;
    bool five_ = false, qos_ = false, secure_ = false, scanning_ = false, deauthenticated_ = false, have_channel_ = false, secret_ = false;
    bool sae_ = false, hash_ = false;    /* WPA3, and its newer way from the password to the key */
    uint64_t goodbye_seen_ = 0, query_until_ = 0, query_next_ = 0; /* a goodbye that anybody could have sent: does the access point still know us? */
    uint64_t managed_seen_ = 0;
    uint8_t goodbye_index_ = 0;
    uint16_t query_ = 0, query_reason_ = 0;
    uint8_t bssid_[6]{}, channel_ = 0, token_ = 0, tries_ = 0, name_length_ = 0, name_[32]{}, group_entry_[4]{}, group_used_ = 0;
    uint16_t capabilities_ = 0, interval_ = 0, reason_ = 0, id_ = 0, rates_ = 0, basic_ = 0;
    int8_t dbm_ = -128;
    uint32_t mbps_ = 0;
    uint32_t received_ = 0;
    bool away_ = false;
    uint32_t copies_ = 0, arrived_ = 0, late_ = 0, missing_ = 0, block_count_ = 0; /* of this connection. late_: behind the order in blocks, missing_: numbers given up there */
    uint16_t ways_[10]{};
    uint8_t way_count_ = 0, step_most_ = 0;
    void heard(const Frame &f) noexcept;
    void counts() const noexcept;
    uint8_t data_status_ = 0xFFu, data_logged_ = 0, others_logged_ = 0; /* what became of the last frame that we asked about, one in a second */
    uint64_t data_next_ = 0;
    uint8_t away_logged_ = 0;
    uint64_t full_ = 0; /* since when no frame goes out, nor comes any buffer back */
    uint32_t returned_ = 0;
    uint64_t due_ = 0, asked_ = 0, heard_ = 0; /* since when ask() has no answer; when the chip has said something */
    static constexpr uint8_t kNoClass = 16u; /* frames without a class: their own row */
    bool open_[17]{}, group_open_ = false; /* parts of the last frame may still come: they have its number */
    uint64_t seen_[17]{}, group_seen_[4]{}; /* the number of the last packet: an older one is a copy that somebody sends again */
    uint8_t rate_list_[16]{}, rate_count_ = 0;
    uint8_t rsn_[258]{};
    uint16_t rsn_length_ = 0;
    uint8_t room_[1600];
    /* 802.11n: what the access point can, from its element 45. Without: length 0 */
    uint8_t n_[26]{};
    uint8_t operation_[22]{}; /* and how the network runs, element 61 */
    uint8_t ac_[12]{}, ac_operation_[5]{}; /* the same for 802.11ac, elements 191 and 192 */
    bool has_n_ = false, has_ac_ = false;
    uint8_t second_ = 0; /* 40 MHz and more: where the second 20 are, 1 above, 3 below. 0: only 20 */
    uint8_t kinds() const noexcept;
    /* Frames of a block come in any order: those behind a gap wait here until it is filled, or for kGapUs */
    static constexpr uint32_t kWindow = 64u, kStored = 192u, kKinds = 8u;
    static constexpr uint64_t kGapUs = 50000u;
    struct Kept {
        uint64_t number;
        uint16_t length;
        bool used, checked;
        uint8_t part, next; /* 1 + which one of kept_ was in the same frame, behind this */
        uint8_t data[1516];
    };
    struct Order {
        bool on;
        bool inside; /* the frame that is next has come in part */
        uint16_t next, count, last; /* last: the number of the frame that has come last. Only of that one more parts can come */
        uint64_t since; /* the gap */
        uint8_t slot[kWindow]; /* 1 + which one of kept_, 0: missing */
    };
    Order order_[kKinds]{};
    Kept kept_[kStored]{};
    uint32_t free_kept_ = 0;
    void sort(const Frame &f, const uint8_t *frame, uint32_t length, bool checked) noexcept;
    void advance(uint8_t tid, uint32_t to) noexcept;
    void ready(uint8_t tid) noexcept;
    void close(uint8_t tid) noexcept;
    void pass(uint8_t tid) noexcept;
    void settle() noexcept;
    void describe(const Frame &f) noexcept;
    /* The steps of a join, for the log: which got no answer, and whether the access point has acknowledged our side of it */
    enum Step : uint8_t { kNoStep, kAuthentication, kAssociation, kLogin, kData };
    uint8_t steps_[128]{};            /* what packet that was */
    uint8_t step_status_ = 0xFFu;     /* of the last request, 0xFF: the firmware has not told */
    uint32_t beacons_ = 0, others_ = 0; /* from the access point since the join began */
    bool known_ = false;              /* the firmware has a record of the access point */
    void asked(Step step) noexcept { steps_[w.last_packet() & 0x7Fu] = step, step_status_ = 0xFFu; }
    void told(const Event &e) noexcept;
    void unanswered() noexcept;
    uint16_t kinds_seen_[12]{};
    uint32_t kinds_count_ = 0, unnumbered_ = 0; /* decrypted, but the chip gave no number: nobody can tell whether it is a copy */
    bool taking_ = false;
    void stop(uint8_t tid) noexcept;
    void unsorted() noexcept;

    bool activate(bool on) noexcept;
    bool peer(uint8_t state) noexcept;
    bool network(bool connected) noexcept;
    bool channel(bool want) noexcept;
    bool power(bool connected) noexcept;
    void rates(Bytes elements) noexcept;
    bool authenticate() noexcept;
    bool associate() noexcept;
    void head(uint8_t *frame, uint8_t type) const noexcept;
    void management(const Frame &f) noexcept;
    bool genuine(const Frame &f) noexcept;
    bool query(uint8_t kind, uint16_t number) noexcept;
    uint32_t slow() const noexcept { return five_ ? Wifi::kRate6M : Wifi::kRate1M; }
    void data(const Frame &f) noexcept;
    void ethernet(const Frame &f, const uint8_t *frame, uint32_t length) noexcept;
    void deliver(const uint8_t *frame, uint32_t length, uint64_t &last, uint64_t number, bool checked, uint8_t part, bool &open) noexcept;
    void refused() noexcept;
    void take(const Event &e) noexcept;
    void fail(uint16_t reason, bool deauthenticated) noexcept;
};

} // namespace astro::connac
