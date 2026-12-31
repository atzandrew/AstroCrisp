// SPDX-License-Identifier: MIT AND ISC
/* The Wi-Fi part of the Astro's MT6873 (MediaTek "connac", as the MT7663): the host's side of its DMA rings, its commands and events, and
 * the loading of its firmware. The chip (CONSYS) must have power and its ROM patch already.
 *
 * Registers, messages and the order of things follow Linux's mt76 (drivers/net/wireless/mediatek/mt76/mt7615 and mt76_connac_mcu.*),
 *   Copyright (C) 2019-2020 MediaTek Inc.
 *   Permission to use, copy, modify, and/or distribute this software for any purpose with or without fee is hereby granted, provided that
 *   the above copyright notice and this permission notice appear in all copies.
 *   THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES
 *   OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR
 *   ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS
 *   ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 *
 * It only needs what Host has. */
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace astro::connac {

constexpr uint64_t kChipPa = 0x18000000ull, kChipBytes = 0x100000ull;
constexpr uint64_t kEmiPa = 0x60000000ull, kEmiBytes = 0x400000ull; /* RAM that the chip runs some of its code from */
constexpr uint64_t kDmaPa = 0xBE400000ull, kDmaBytes = 0x200000ull; /* rings and buffers: reserved for this in the device tree, too */

struct Host {
    uintptr_t chip, emi, dma; /* all three mapped as Device memory: aligned accesses only */
    void (*wait_us)(uint32_t us);
    /* For the interrupt: a number that every one changes, and a sleep until it is another one than that, or the time is over */
    uint32_t (*ticket)();
    void (*sleep)(uint32_t ticket, uint32_t us);
    void (*print)(const char *format, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e);
    void log(const char *format, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0, uint32_t d = 0, uint32_t e = 0) const { print(format, a, b, c, d, e); }
};

struct Event {
    uint8_t id, ext, seq;
    bool frame;          /* not an event but a frame from the air, with what the chip says about it: beacons, mostly */
    uint32_t length;     /* of data */
    const uint8_t *data; /* until the next call */
};

/* What such a frame is, without what the chip has put in front */
struct Frame {
    const uint8_t *data;
    uint32_t length;
    uint8_t cipher; /* with which the chip has checked it: 4 CCMP, 6 BIP. 0: none */
    bool ethernet;  /* its head is Ethernet's already. Otherwise it is 802.11's */
    bool decrypted; /* by the chip, with a key of ours, and the check was right */
    bool group;     /* for more than one station */
    uint8_t channel, tid, key;
    uint8_t part;     /* the chip has taken a frame with several in it apart: 3 the first, 2 one between, 1 the last. 0: was alone */
    int8_t dbm;
    uint64_t number; /* of the packet, under that key. 0: the chip has not told */
    int32_t sequence; /* 802.11's number of the frame, -1: not known */
    int32_t control;  /* the first two bytes of 802.11's head, -1: not known */
    bool heard;       /* what follows is known: one frame of a block has it for all */
    uint8_t mode, width, streams, step; /* mode: 0 b, 1 a and g, 2 and 3 n, 4 ac; width: 20 MHz, doubled that often; streams counts from 0; step: the rate's number in that mode */
    bool piece;       /* only a part of a frame, which 802.11 has cut */
    bool numbered() const noexcept { return (control & 0x8C) == 0x88; } /* data with a class (QoS). Those without have their numbers from another counter */
};

struct Bytes {
    const uint8_t *data;
    uint32_t length;
};

/* Which channels, and whether to ask for networks there or only to listen. Up to 4 names, none: networks of any name */
struct Search {
    const uint8_t *channels;
    uint32_t count;
    bool ask;
    const Bytes *names;
    uint32_t name_count;
};

struct Network {
    uint8_t bssid[6], channel, name_length;
    int8_t dbm;
    bool secured;
    uint8_t name[33];
    uint16_t capabilities;
};
constexpr uint32_t kOwnMac = 4u; /* where the unit's address is in it */
constexpr uint32_t kOwnDataBytes = 2048u; /* what the factory has measured for this unit: the first 2048 bytes of its NVRAM file */

class Wifi {
  public:
    explicit Wifi(const Host &host) : h(host) {}
    static void *operator new(size_t, void *room) noexcept { return room; }

    /* From a chip with power and ROM patch to a firmware that runs; one that runs already is told to stop first. image: MediaTek's WIFI_RAM_CODE */
    bool start(const uint8_t *image, size_t length) noexcept;
    /* After start(): this unit's own data, and which channels there are */
    bool configure(const uint8_t *own_data) noexcept;
    /* Starts a scan for network 0 of ours, which has to be on; without a wish of all channels. The frames then come as events, and event kScanDone at the end */
    static constexpr uint8_t kScanDone = 0x0Du;
    bool scan(const Search *wish = nullptr) noexcept;
    bool stop_scan() noexcept;
    /* The number of the last one, which the event of its end has first: a stopped one may still end when the next runs */
    uint8_t last_scan() const noexcept { return scans; }
    void note(const char *format, uint32_t a, uint32_t b = 0, uint32_t c = 0, uint32_t d = 0, uint32_t e = 0) const noexcept { h.log(format, a, b, c, d, e); }
    /* Another address of ours. For what is joined or scanned after that */
    void set_mac(const uint8_t *mac) noexcept {
        for (uint32_t i = 0; i < 6u; ++i) address[i] = mac[i];
    }
    /* Something may have come: true. Otherwise sleeps until the interrupt, or somebody counts the ticket on. from: a ticket from before the last look */
    bool idle(uint32_t from, uint32_t us) noexcept;
    /* Whether that frame is a beacon or the answer to a probe, and what it says */
    static bool network(const Event &e, Network &n) noexcept;
    const uint8_t *mac() const noexcept { return address; }
    /* set: 0 a question (and anything while the firmware is loaded), 1 an order. The number that its answer has, 0: not sent */
    uint8_t command(uint8_t id, uint8_t set, const void *data, uint32_t length, uint8_t ext = 0) noexcept;
    /* The next event, if one comes within that time */
    bool event(Event &e, uint32_t wait_us) noexcept;
    static bool open(const Event &e, Frame &f) noexcept;
    /* A management frame, 802.11's head in front, at that rate (kRate1M, kRate6M). peer: the chip's number for who gets it. secret: with the peer's key */
    static constexpr uint32_t kOwnSlot = 1u; /* where the chip keeps our address. Whoever switches the network on puts it there, and every frame names it */
    static constexpr uint32_t kRate1M = 0u, kRate6M = 0x4Bu;
    /* What became of a frame is told by the event kSent: its last_packet(), then 0 for acknowledged. Asked for with management frames and logins (EAPOL) */
    static constexpr uint8_t kSent = 0x0Fu;
    uint8_t last_packet() const noexcept { return packet; }
    bool manage(const uint8_t *frame, uint32_t length, uint8_t peer, uint32_t rate, bool secret = false) noexcept;
    /* An Ethernet frame. secret: with the peer's key. blocks: may go out with others in one block. tell: kSent is wanted. Full: later again */
    enum class Sent : uint8_t { Yes, Full, No };
    Sent data(const uint8_t *frame, uint32_t length, uint8_t peer, bool secret, bool blocks, bool tell) noexcept;
    /* How many buffers the chip has given back so far, and whether it has any */
    uint32_t returned() const noexcept { return returned_; }
    bool sending() const noexcept { return free_count < kTokens; }
    /* The firmware does not take or answer what it has to: only a new start helps */
    bool broken() const noexcept { return broken_; }
    void give_up(const char *why) noexcept;
    /* The answer to command() */
    bool answer(uint8_t seq, Event &e, uint32_t wait_us) noexcept;
    uint32_t read(uint32_t at) const noexcept { return *reinterpret_cast<volatile uint32_t *>(h.chip + at); }
    void write(uint32_t at, uint32_t value) const noexcept {
        __asm__ volatile("dsb sy" ::: "memory");
        *reinterpret_cast<volatile uint32_t *>(h.chip + at) = value;
    }
    void status() const noexcept;
    /* In the interrupt's handler: the chip is quiet until event() waits again */
    void quiet() const noexcept;

  private:
    struct Ring {
        uint32_t reg, descriptors, buffers, count, room, cpu;
        uint8_t bit;
    };
    enum { kData, kData1, kLoad, kCommand, kRings };
    const Host h;
    Ring tx[kRings]{}, rx[2]{};
    uint8_t seq = 0, scans = 0, address[6]{};
    bool loading = false, broken_ = false;
    uint8_t copy[2][2048 + 8];
    /* Frames on their way: each has a number (token) and a buffer until the chip gives the number back */
    static constexpr uint32_t kTokens = 128u, kTokenBytes = 2048u;
    uint32_t bodies = 0;
    uint16_t number = 0, free_count = 0;
    uint8_t packet = 0; /* the last one's number for kSent, 1 to 127 */
    uint8_t free_tokens[kTokens];
    bool used[kTokens];
    bool many_ = false;
    uint32_t notices_ = 0, returned_ = 0, fewest_ = kTokens; /* fewest_: that were free at one time */
    void released(const uint8_t *notice, uint32_t length) noexcept;

    bool own() noexcept;
    bool rings() noexcept;
    bool stop() noexcept;
    bool poll(uint32_t at, uint32_t mask, uint32_t value, uint32_t us) const noexcept;
    volatile uint32_t *dma(uint32_t at) const noexcept { return reinterpret_cast<volatile uint32_t *>(h.dma + at); }
    void put(uintptr_t to, const uint8_t *from, uint32_t length) const noexcept;
    bool send(Ring &r, const uint32_t *head, uint32_t head_bytes, const uint8_t *data, uint32_t length) noexcept;
    const uint8_t *take(Ring &r, uint8_t *to, uint32_t &length) noexcept;
    void fill(void *head, uint8_t id, uint8_t set, uint32_t length, uint8_t ext) noexcept;
    bool region(uint32_t address, uint32_t mode, const uint8_t *data, uint32_t length) noexcept;
};

} // namespace astro::connac
