// SPDX-License-Identifier: MIT AND ISC
/* See astro_connac.hpp, also for the notice of what this follows */
#include "astro_connac.hpp"

namespace astro::connac {
namespace {

constexpr uint32_t bit(uint32_t n) {
    return 1u << n;
}
/* Places in the chip's window */
constexpr uint32_t kHif = 0x4000u, kAckLock = kHif + 0x160u, kIntSource = kHif + 0x200u, kIntMask = kHif + 0x204u,
                   kGlobal = kHif + 0x208u, kResetIndex = kHif + 0x20Cu, kDelayInt = kHif + 0x210u, kPauseTx = kHif + 0x224u,
                   kPauseRx10 = kHif + 0x260u, kPauseRx32 = kHif + 0x264u, kTxRing = kHif + 0x300u, kRxRing = kHif + 0x400u,
                   kRxRingHigh = kHif + 0x580u;
constexpr uint32_t kOwn = 0x7000u;
constexpr uint32_t kScheduler = 0x6000u;
constexpr uint32_t kReady = 0xC1140u, kRuns = 6u, kPatched = 2u;
constexpr uint32_t kTxOn = bit(0), kTxBusy = bit(1), kRxOn = bit(2), kRxBusy = bit(3), kBurst = 3u << 4, kWriteBack = bit(6), kLoadDirect = bit(9),
                   kMulti = 2u << 10, kMultiMask = 3u << 10, kLittle = bit(12), kHighBits = bit(26), kClockOn = bit(30);
constexpr uint32_t kLast = bit(30), kDone = bit(31), kRxDone = bit(0) | bit(1); /* the ring of the frames, and that of the events and beacons */

/* A message to the firmware: 8 words that the DMA engine reads, then who it is for */
struct Head {
    uint32_t dma[8];
    uint16_t length, queue;
    uint8_t id, type, set, seq;
    uint8_t revision, ext, way, ext_ack;
    uint32_t reserved[5];
};
static_assert(sizeof(Head) == 64);
constexpr uint8_t kMessage = 0xA0, kAddressLength = 0x01, kStart = 0x02, kScatter = 0xEE;

uint32_t word(const uint8_t *p) {
    return p[0] | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

} // namespace

bool Wifi::poll(uint32_t at, uint32_t mask, uint32_t value, uint32_t us) const noexcept {
    for (uint32_t t = 0;; t += 50u) {
        if ((read(at) & mask) == value) return true;
        if (t >= us) return false;
        h.wait_us(50u);
    }
}

void Wifi::put(uintptr_t to, const uint8_t *from, uint32_t length) const noexcept {
    for (uint32_t at = 0; at < length; at += 4u) {
        uint32_t v = 0;
        for (uint32_t i = 0; i < 4u && at + i < length; ++i)
            v |= uint32_t(from[at + i]) << 8 * i;
        *reinterpret_cast<volatile uint32_t *>(to + at) = v;
    }
}

void Wifi::status() const noexcept {
    h.log("[CONNAC] own %x, dma %x, int %x/%x, ready %x\n", read(kOwn), read(kGlobal), read(kIntSource), read(kIntMask), read(kReady));
    for (const Ring &r : tx)
        if (r.count) h.log("[CONNAC] tx %x: base %x count %u cpu %u dma %u\n", r.reg, read(r.reg), read(r.reg + 4u), read(r.reg + 8u), read(r.reg + 12u));
    for (const Ring &r : rx)
        if (r.count) h.log("[CONNAC] rx %x: base %x count %u cpu %u dma %u\n", r.reg, read(r.reg), read(r.reg + 4u), read(r.reg + 8u), read(r.reg + 12u));
}

/* The chip's firmware may sleep and own the registers: ask for them */
bool Wifi::own() noexcept {
    if (broken_) return false;
    if (!(read(kOwn) & 1u)) return true;
    for (uint32_t n = 0; n < 50u; ++n) {
        write(kOwn, bit(1));
        if (poll(kOwn, 1u, 0u, 10000u)) return true;
    }
    give_up("[CONNAC] the firmware is stuck: it keeps the chip\n");
    return false;
}

void Wifi::give_up(const char *why) noexcept {
    if (!broken_) h.log(why);
    broken_ = true;
}

bool Wifi::rings() noexcept {
    write(kIntMask, 0u);
    write(kGlobal, read(kGlobal) & ~(kTxOn | kRxOn));
    if (!poll(kGlobal, kTxBusy | kRxBusy, 0u, 100000u)) return h.log("[CONNAC] the DMA does not stop: %x\n", read(kGlobal)), false;
    write(kPauseTx, 0u);
    write(kAckLock, read(kAckLock) | bit(4));
    write(kResetIndex, ~0u);

    uint32_t at = 0u;
    const auto lay = [&](Ring &r, uint32_t reg, uint32_t count, uint32_t room) {
        r = Ring{reg, at, at + count * 16u, count, room, 0u, 0u};
        at += (count * (16u + room) + 0xFFFu) & ~0xFFFu;
    };
    lay(tx[kData], kTxRing + 0x00u, 32u, 2048u);
    lay(tx[kData1], kTxRing + 0x10u, 32u, 2048u);
    lay(tx[kLoad], kTxRing + 0x30u, 32u, 4224u);
    lay(tx[kCommand], kTxRing + 0xF0u, 32u, 4096u);
    lay(rx[0], kRxRing + 0x00u, 256u, 2048u);
    lay(rx[1], kRxRing + 0x10u, 64u, 2048u);
    bodies = at;
    if (at + kTokens * kTokenBytes > kDmaBytes) return false;
    for (free_count = 0; free_count < kTokens; ++free_count) free_tokens[free_count] = uint8_t(free_count), used[free_count] = false;
    fewest_ = kTokens;
    for (Ring &r : tx) {
        for (uint32_t i = 0; i < r.count; ++i) {
            volatile uint32_t *d = dma(r.descriptors + 16u * i);
            d[0] = 0u;
            d[2] = 0u;
            d[3] = 0u;
            d[1] = kDone;
        }
        write(r.reg, uint32_t(kDmaPa) + r.descriptors);
        write(r.reg + 8u, 0u);
        write(r.reg + 4u, r.count);
    }
    for (uint32_t n = 0; n < 2u; ++n) {
        Ring &r = rx[n];
        for (uint32_t i = 0; i < r.count; ++i) {
            volatile uint32_t *d = dma(r.descriptors + 16u * i);
            d[0] = uint32_t(kDmaPa) + r.buffers + r.room * i;
            d[1] = r.room << 16;
            d[2] = 0u;
            d[3] = 0u;
        }
        write(r.reg, uint32_t(kDmaPa) + r.descriptors);
        write(r.reg + 8u, r.count - 1u);
        write(r.reg + 4u, r.count);
        write(kRxRingHigh + 4u * n, 0u);
    }
    write(kDelayInt, 0u);
    write(kGlobal, (read(kGlobal) & ~kMultiMask) | kTxOn | kRxOn | kBurst | kWriteBack | kMulti | kLittle | kHighBits | kClockOn);
    write(kPauseRx10, 2u | 2u << 16);
    write(kPauseRx32, 2u | 2u << 16);

    /* What the engine may send into the chip's packet memory: group 0 for the first data ring, group 1 for the second. In pages: a packet
     * takes up to 1 and 0x18, a group has 3 for sure and may take all */
    write(kScheduler + 0x1Cu, (read(kScheduler + 0x1Cu) & ~0x0FFF0FFFu) | 1u | 0x18u << 16);
    write(kScheduler + 0x10u, 0xFFFC0000u);
    for (uint32_t group = 0; group < 15u; ++group)
        write(kScheduler + 0x20u + 4u * group, group < 2u ? 0x0FFF0003u : 0u);
    write(kScheduler + 0xD0u, 0x11110000u);
    return true;
}

/* A firmware of somebody before us */
bool Wifi::stop() noexcept {
    const uint8_t off[4] = {1u};
    if (!command(0x04u, 1u, off, sizeof(off))) return false;
    if (!poll(kReady, kRuns, kPatched, 2000000u)) return h.log("[CONNAC] the old firmware does not stop: %x\n", read(kReady)), status(), false;
    h.log("[CONNAC] the old firmware has stopped\n");
    return true;
}

bool Wifi::send(Ring &r, const uint32_t *head, uint32_t head_bytes, const uint8_t *data, uint32_t length) noexcept {
    if (head_bytes + length > r.room) return false;
    volatile uint32_t *d = dma(r.descriptors + 16u * r.cpu);
    for (uint32_t t = 0; !(d[1] & kDone); t += 50u) {
        if (t >= 200000u) return h.log("[CONNAC] ring %x is full\n", r.reg), give_up("[CONNAC] the firmware is stuck: it takes nothing\n"), false;
        h.wait_us(50u);
    }
    const uint32_t buffer = r.buffers + r.room * r.cpu;
    put(h.dma + buffer, reinterpret_cast<const uint8_t *>(head), head_bytes);
    put(h.dma + buffer + head_bytes, data, length);
    d[0] = uint32_t(kDmaPa) + buffer;
    d[2] = 0u;
    d[3] = 0u;
    __asm__ volatile("dsb sy" ::: "memory");
    d[1] = (head_bytes + length) << 16 | kLast;
    r.cpu = (r.cpu + 1u) % r.count;
    write(r.reg + 8u, r.cpu);
    return true;
}

void Wifi::fill(void *head, uint8_t id, uint8_t set, uint32_t length, uint8_t ext) noexcept {
    Head &m = *static_cast<Head *>(head);
    const uint32_t total = sizeof(m) + length;
    const bool code = id == kScatter && loading;
    seq = seq % 0x7Fu + 1u;
    m = Head{};
    m.dma[0] = total | bit(31) | (code ? 0x1Eu << 26 : 0u);      /* for the chip's processor: its queue 0, or that for its code */
    m.dma[1] = (code ? 3u : 2u) << 24 | bit(15) | 1u << 13;      /* code or a command, with the long head */
    m.length = uint16_t(total - sizeof(m.dma));
    m.id = code ? 0u : id;
    m.type = kMessage;
    m.set = set;
    m.seq = seq;
    m.ext = ext;
    m.way = loading ? 0u : 3u; /* what the vendor's driver has there; the meaning is not known */
    m.ext_ack = ext != 0u;
}

uint8_t Wifi::command(uint8_t id, uint8_t set, const void *data, uint32_t length, uint8_t ext) noexcept {
    Head m;
    if (!own()) return h.log("[CONNAC] the firmware keeps the chip\n"), uint8_t(0);
    fill(&m, id, set, length, ext);
    return send(tx[loading ? kLoad : kCommand], m.dma, sizeof(m), static_cast<const uint8_t *>(data), length) ? seq : uint8_t(0);
}

const uint8_t *Wifi::take(Ring &r, uint8_t *to, uint32_t &length) noexcept {
    volatile uint32_t *d = dma(r.descriptors + 16u * r.cpu);
    const uint32_t control = d[1];
    if (!(control & kDone)) return nullptr;
    __asm__ volatile("dsb sy" ::: "memory");
    length = control >> 16 & 0x3FFFu;
    if (length > r.room) length = r.room;
    const uintptr_t from = h.dma + r.buffers + r.room * r.cpu;
    for (uint32_t at = 0; at < length; at += 4u)
        *reinterpret_cast<uint32_t *>(to + at) = *reinterpret_cast<volatile uint32_t *>(from + at);
    d[1] = r.room << 16;
    write(r.reg + 8u, r.cpu); /* up to this one they are the chip's again */
    r.cpu = (r.cpu + 1u) % r.count;
    return to;
}

/* Which frames the chip is done with, sent or given up */
void Wifi::released(const uint8_t *notice, uint32_t length) noexcept {
    if (length < 8u) return;
    const uint32_t count = notice[2] & 0x7Fu, version = notice[6] & 7u, step = version ? 4u : 2u; /* later ones say more about each */
    if (++notices_ <= 3u || (count > 2u && !many_)) many_ |= count > 2u, h.log("[CONNAC] a notice of frames sent: %u bytes, for %u, version %u, %08x %08x\n", length, count, version, word(notice), word(notice + 4));
    for (uint32_t i = 0; i < count && 8u + step * (i + 1u) <= length; ++i) {
        const uint8_t *p = notice + 8u + step * i;
        const uint32_t token = (p[0] | uint32_t(p[1]) << 8) & 0x7FFFu;
        if (token >= kTokens || !used[token]) continue;
        used[token] = false;
        free_tokens[free_count++] = uint8_t(token);
        ++returned_;
    }
}

bool Wifi::manage(const uint8_t *frame, uint32_t length, uint8_t peer, uint32_t rate, bool secret) noexcept {
    if (length < 24u || length > 1500u || !own()) return false;
    number = (number + 1u) & 0xFFFu;
    packet = uint8_t(packet % 0x7Fu + 1u);
    const uint32_t type = frame[0] >> 2 & 3u, subtype = frame[0] >> 4;
    const uint32_t d[8] = {
        (32u + length) | 1u << 26 | bit(31),                                    /* to the chip's processor, its queue 1 */
        peer | (24u / 2u) << 8 | 2u << 13 | bit(15) | 2u << 24 | kOwnSlot << 26, /* a head of 802.11, a "command" */
        subtype | type << 4 | (frame[4] & 1u ? bit(10) : 0u) | 62u << 16 | bit(29) | bit(31), /* for 2 s, no block acks, a fixed rate */
        (secret ? bit(1) : 0u) | bit(4) | 30u << 11 | uint32_t(number) << 16 | bit(31), /* also to one that we are not connected with; 30 tries, our number */
        0u, packet | bit(9), rate << 16, 0u};                                    /* the firmware tells what became of it */
    return send(tx[kCommand], d, sizeof(d), frame, length);
}

Wifi::Sent Wifi::data(const uint8_t *frame, uint32_t length, uint8_t peer, bool secret, bool blocks, bool tell) noexcept {
    if (length < 14u || length > 1514u || !own()) return Sent::No;
    Ring &r = tx[kData];
    if (!free_count || !(dma(r.descriptors + 16u * r.cpu)[1] & kDone)) return Sent::Full;
    const uint32_t token = free_tokens[--free_count], body = bodies + kTokenBytes * token;
    used[token] = true;
    if (free_count < fewest_ && (fewest_ = free_count) == kTokens / 8u)
        h.log("[CONNAC] only %u of %u buffers for sending are left, %u came back so far with %u notices\n", free_count, kTokens, returned_, notices_), status();
    put(h.dma + body, frame, length);
    const bool group = frame[0] & 1u;
    if (tell) packet = uint8_t(packet % 0x7Fu + 1u);
    /* The descriptor, then where the frame is: up to 4 numbers, then address and length, the last with bit 15 */
    const uint32_t d[16] = {
        (32u + length) | 1u << 26,                         /* best effort */
        peer | 0x10u << 8 | bit(15) | kOwnSlot << 26,      /* a head of Ethernet II; "cut through" */
        (group ? bit(10) : 0u) | (blocks ? 0u : bit(29)),
        30u << 11 | (secret ? bit(1) : 0u) | (group ? 1u : 0u), 0u, tell ? packet | bit(9) : 0u, 0u, 0u,
        token | bit(15), 0u, uint32_t(kDmaPa) + body, length | bit(15)};
    if (send(r, d, sizeof(d), nullptr, 0u)) return Sent::Yes;
    used[token] = false;
    free_tokens[free_count++] = uint8_t(token);
    return Sent::No;
}

void Wifi::quiet() const noexcept {
    write(kIntMask, 0u);
    (void)read(kIntMask);
}

bool Wifi::event(Event &e, uint32_t wait_us) noexcept {
    constexpr uint32_t kNap = 100000u; /* an interrupt that is lost costs no more than that */
    for (uint32_t left = wait_us;;) {
        const uint32_t ticket = h.ticket();
        write(kIntSource, kRxDone); /* before the look at the ring: what comes after it, interrupts again */
        uint32_t length = 0;
        const uint8_t *p = nullptr;
        for (uint32_t n = 2u; n-- && !p;) p = take(rx[n], reinterpret_cast<uint8_t *>((reinterpret_cast<uintptr_t>(copy[n]) + 7u) & ~uintptr_t(7)), length);
        const uint32_t type = p && length >= 4u ? word(p) >> 29 : 7u;
        if (p && !loading && length >= 20u && (type == 2u || (type == 7u && (word(p) >> 16 & 15u) == 1u))) {
            e = Event{0u, 0u, 0u, true, length, p};
            return true;
        }
        if (type != 7u && !loading) { /* 6: frames that are sent, 12 bytes are enough for one; others: reports that nobody has asked for */
            if (type == 6u) released(p, length);
            continue;
        }
        /* 5 words of the DMA engine, then: length, type; id, number. Once the firmware runs a word with the second id follows */
        const uint32_t head = loading ? 28u : 32u;
        if (p && length >= head) {
            e = Event{p[24], loading ? uint8_t(0) : p[28], p[25], false, length - head, p + head};
            return true;
        }
        if (p) {
            h.log("[CONNAC] an event of %u bytes\n", length);
            continue;
        }
        if (!left) return false;
        const uint32_t nap = left < kNap ? left : kNap;
        write(kIntMask, kRxDone);
        h.sleep(ticket, nap);
        left -= nap;
    }
}

bool Wifi::answer(uint8_t number, Event &e, uint32_t wait_us) noexcept {
    if (!number) return false;
    for (uint32_t others = 0; others < 200u && event(e, wait_us); ++others) { /* beacons and events of its own may come first */
        if (!e.frame && e.seq == number) return true;
        if (!e.frame) h.log("[CONNAC] event %x/%x of %u bytes meanwhile\n", e.id, e.ext, e.length);
    }
    return false;
}

bool Wifi::region(uint32_t address, uint32_t mode, const uint8_t *data, uint32_t length) noexcept {
    const uint32_t request[3] = {address, length, mode};
    Event e{};
    if (!answer(command(kAddressLength, 0u, request, sizeof(request)), e, 1000000u))
        return h.log("[CONNAC] no answer for the region at %x\n", address), status(), false;
    if (e.length && e.data[0]) return h.log("[CONNAC] region %x refused: %u\n", address, e.data[0]), false;
    for (uint32_t at = 0; at < length;) {
        const uint32_t n = length - at < 2048u ? length - at : 2048u;
        Head m;
        fill(&m, kScatter, 0u, n, 0u);
        if (!send(tx[kLoad], m.dma, sizeof(m), data + at, n)) return false;
        at += n;
    }
    return true;
}

bool Wifi::start(const uint8_t *image, size_t length) noexcept {
    broken_ = loading = false;
    if (length < 36u) return false;
    const uint8_t *tail = image + length - 36u;
    const uint32_t regions = tail[2];
    if (length < 36u + 40u * regions) return false;
    if (!own()) return h.log("[CONNAC] the chip does not wake: %x\n", read(kOwn)), false;
    h.log("[CONNAC] ready bits before: %x\n", read(kReady));
    if (!rings()) return false;
    if ((read(kReady) & kRuns) == kRuns && (!stop() || !own() || !rings())) return false;
    loading = true;
    write(kGlobal, read(kGlobal) | kLoadDirect);

    uint32_t entry = 0u;
    size_t at = 0;
    for (uint32_t i = 0; i < regions; ++i) {
        const uint8_t *r = tail - 40u * (regions - i);
        const uint32_t address = word(r + 16), bytes = word(r + 20);
        const uint8_t features = r[24];
        if (bytes > length || at + bytes > length) return h.log("[CONNAC] region %u is not in the file\n", i), false;
        if (features & 0x80u) { /* not over the rings: into the RAM that the chip shares */
            const uint32_t offset = address & 0xFFFFFFu;
            if (offset + bytes > kEmiBytes) return h.log("[CONNAC] region %u is outside the chip's RAM\n", i), false;
            put(h.emi + offset, image + at, bytes);
        } else {
            uint32_t mode = bit(31); /* answer */
            if (features & 1u) mode |= bit(0) | bit(3) | (features & 6u);
            if (!region(address, mode, image + at, bytes)) return false;
        }
        if (features & 0x20u) entry = address;
        at += bytes;
    }
    const uint32_t go[2] = {entry ? 1u : 0u, entry};
    Event e{};
    if (!answer(command(kStart, 0u, go, sizeof(go)), e, 2000000u)) return h.log("[CONNAC] no answer to the start\n"), status(), false;
    if (e.length && e.data[0]) return h.log("[CONNAC] the start is refused: %u\n", e.data[0]), false;
    write(kGlobal, read(kGlobal) & ~kLoadDirect);
    loading = false;
    if (!poll(kReady, kRuns, kRuns, 3000000u)) return h.log("[CONNAC] the firmware does not get ready: %x\n", read(kReady)), status(), false;
    h.log("[CONNAC] the firmware runs\n");
    return true;
}

bool Wifi::configure(const uint8_t *own_data) noexcept {
    enum : uint8_t { kProfile = 0x05, kFilter = 0x0A, kChannels = 0x0F, kOwnData = 0x48 };
    /* class, band (1: 2.4 GHz, 2: 5 GHz), step, first, how many, DFS. Which country: not told, so what is allowed everywhere is the
     * second list, and in the first is where the chip may only listen */
    static constexpr uint8_t listen[6][8] = {{81, 1, 1, 1, 0}, {82, 1, 1, 14, 0}, {115, 2, 4, 36, 0}, {118, 2, 4, 52, 4}, {121, 2, 4, 100, 12}, {125, 2, 4, 149, 0}};
    static constexpr uint8_t use[6][8] = {{81, 1, 1, 1, 13}, {115, 2, 4, 36, 4}, {118, 2, 4, 52, 4}, {121, 2, 4, 100, 12}, {125, 2, 4, 149, 8}, {}};
    for (uint32_t i = 0; i < 6u; ++i)
        address[i] = own_data[kOwnMac + i];
    for (uint32_t round = 0; round < 2u; ++round) {
        const bool only_listen = round == 0u;
        uint8_t m[56]{};
        m[2] = only_listen;
        for (uint32_t i = 0; i < 48u; ++i)
            m[4u + i] = (only_listen ? listen : use)[i / 8u][i % 8u];
        m[52] = 1u; /* 2.4 GHz: 20 MHz only */
        if (!command(kChannels, 1u, m, sizeof(m))) return false;
    }
    if (!command(kOwnData, 1u, own_data, kOwnDataBytes)) return false;
    const uint8_t profile[4] = {}; /* no power saving */
    if (!command(kProfile, 1u, profile, sizeof(profile))) return false;
    uint8_t filter[68] = {0x0C};
    return command(kFilter, 1u, filter, sizeof(filter)) != 0u;
}

bool Wifi::idle(uint32_t from, uint32_t us) noexcept {
    write(kIntSource, kRxDone);
    for (const Ring &r : rx)
        if (dma(r.descriptors + 16u * r.cpu)[1] & kDone) return true;
    write(kIntMask, kRxDone);
    h.sleep(from, us);
    return false;
}

bool Wifi::stop_scan() noexcept {
    const uint8_t m[4] = {scans, 0u}; /* its number; not one for somebody else */
    return command(0x1Bu, 1u, m, sizeof(m)) != 0u;
}

bool Wifi::scan(const Search *wish) noexcept {
    enum : uint8_t { kScan = 0x03 };
    /* mt76's struct mt76_connac_hw_scan_req */
    uint8_t m[1188]{};
    static_assert(sizeof(m) <= 4096u - 64u);
    constexpr uint32_t kFirst = 32u, kChannels = 158u, kMore = 826u;
    m[0] = scans = uint8_t(scans % 0x7Fu + 1u);
    m[2] = !wish || wish->ask; /* asks, where it may */
    m[3] = 1u; /* for networks of any name */
    if (wish && wish->name_count) {
        m[3] = 4u; /* for these */
        m[4] = uint8_t(wish->name_count < 4u ? wish->name_count : 4u);
        for (uint32_t i = 0; i < m[4]; ++i) {
            const Bytes &name = wish->names[i];
            const uint32_t length = name.length < 32u ? name.length : 32u;
            m[8u + 36u * i] = uint8_t(length);
            for (uint32_t k = 0; k < length; ++k) m[12u + 36u * i + k] = name.data[k];
        }
    }
    m[7] = 1u; /* there are fields behind the elements */
    uint32_t n = 0;
    const auto add = [&](uint8_t band, uint32_t from, uint32_t to, uint32_t step) {
        for (uint32_t c = from; c <= to; c += step, ++n) {
            uint8_t *p = n < kFirst ? m + kChannels + 2u + 2u * n : m + kMore + 4u + 2u * (n - kFirst);
            p[0] = band;
            p[1] = uint8_t(c);
        }
    };
    if (wish && wish->count) {
        for (uint32_t i = 0; i < wish->count && n < 64u; ++i) add(wish->channels[i] > 14u ? 2u : 1u, wish->channels[i], wish->channels[i], 1u);
    } else {
        add(1u, 1u, 13u, 1u);
        add(2u, 36u, 64u, 4u);
        add(2u, 100u, 144u, 4u);
        add(2u, 149u, 165u, 4u);
    }
    m[kChannels] = 4u; /* these channels */
    m[kChannels + 1u] = uint8_t(n < kFirst ? n : kFirst);
    m[kMore] = uint8_t(n < kFirst ? 0u : n - kFirst);
    return command(kScan, 1u, m, sizeof(m)) != 0u;
}

bool Wifi::open(const Event &e, Frame &f) noexcept {
    if (!e.frame || e.length < 20u) return false;
    const uint32_t d0 = word(e.data), d1 = word(e.data + 4), d2 = word(e.data + 8);
    if (d2 & (bit(17) | bit(20) | bit(21) | bit(23) | bit(24) | bit(25))) return false; /* damaged, or not to be read with our key */
    const uint32_t mode = d2 >> 12 & 15u;
    f = Frame{};
    f.ethernet = d1 & bit(23);
    f.decrypted = mode && !(d2 & (bit(18) | bit(19)));
    f.cipher = uint8_t(mode);
    f.group = (d1 >> 1 & 3u) != 1u;
    f.channel = uint8_t(d1 >> 8);
    f.part = uint8_t(d1 >> 24 & 3u);
    f.tid = uint8_t(d2 >> 8 & 15u);
    f.key = uint8_t(d1 >> 6 & 3u);
    f.dbm = -128;
    /* The head has 5 words here, one more than with mt76's chips. Then groups of words that may be there */
    uint32_t at = 20u, first = 0u, signal = 0u, wireless = 0u;
    if (d0 & bit(28)) wireless = at, at += 16u;
    if (d0 & bit(25)) first = at, at += 16u;
    if (d0 & bit(26)) at += 8u;
    if (d0 & bit(27)) signal = at, at += 24u;
    if (d1 & bit(22)) at += 2u; /* padding, so that the data behind the head are aligned */
    const uint32_t all = d0 & 0xFFFFu, end = all < e.length ? all : e.length;
    if (at >= end) return false;
    if (first && f.decrypted)
        for (uint32_t i = 6u; i--;) f.number = f.number << 8 | e.data[first + i]; /* the lowest byte is first */
    if (signal) {
        const uint32_t v0 = word(e.data + signal), v1 = word(e.data + signal + 4u);
        f.heard = true;
        f.mode = uint8_t(v0 >> 12 & 7u);
        f.width = uint8_t(v0 >> 15 & 3u);
        f.streams = uint8_t(v1 >> 27 & 7u);
        f.step = uint8_t(v0 & (f.mode == 4u ? 15u : 127u));
    }
    if (signal) f.dbm = int8_t((int32_t(e.data[signal + 12u]) - 220) / 2); /* of the first antenna */
    f.data = e.data + at;
    f.length = end - at;
    /* From 802.11's head, or the group with what was in it before the chip made Ethernet's of it */
    f.sequence = f.control = -1;
    const bool whole = !f.ethernet && f.length >= 24u;
    const uint8_t *number = whole ? f.data + 22 : wireless ? e.data + wireless + 8 : nullptr, *control = whole ? f.data : e.data + wireless;
    if (number) {
        f.sequence = (number[0] | number[1] << 8) >> 4;
        f.control = control[0] | control[1] << 8;
        f.piece = f.control & 0x400 || number[0] & 15u;
    }
    return true;
}

bool Wifi::network(const Event &e, Network &n) noexcept {
    Frame of;
    if (!open(e, of) || of.ethernet || of.length < 36u) return false;
    const uint8_t *f = of.data;
    if (f[0] != 0x80u && f[0] != 0x50u) return false;
    n = Network{};
    for (uint32_t i = 0; i < 6u; ++i)
        n.bssid[i] = f[16u + i];
    n.channel = of.channel;
    n.dbm = of.dbm;
    n.capabilities = uint16_t(f[34] | f[35] << 8);
    n.secured = n.capabilities & 0x10u;
    for (uint32_t i = 36u; i + 2u <= of.length && i + 2u + f[i + 1u] <= of.length; i += 2u + f[i + 1u])
        if (f[i] == 0u && f[i + 1u] <= 32u) {
            n.name_length = f[i + 1u];
            for (uint32_t k = 0; k < n.name_length; ++k)
                n.name[k] = f[i + 2u + k];
            break;
        }
    return true;
}

} // namespace astro::connac
