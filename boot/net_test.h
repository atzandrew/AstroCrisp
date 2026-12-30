/* For QEMU, which has no such USB controller: the computer at the other end, 10.73.0.1. It answers ARP and pings, refuses TCP connections, and
 * pings macOS itself once per second. That shows both directions without any program in macOS. */
#ifndef ASTRO_NET_TEST_H
#define ASTRO_NET_TEST_H
#include "net.h"

static struct {
    uint32_t asked, known, sent, answered, pinged, refused;
    uint64_t next;
} far;
static uint8_t far_frame[NET_FRAME_MAX + 2u] __attribute__((aligned(8)));
static const uint8_t far_mac[6] = {2, 0x41, 0x43, 0, 0, 1}, far_ip[4] = {10, 73, 0, 1}, far_peer[4] = {10, 73, 0, 2};

static void far_copy(uint8_t *to, const uint8_t *from, uint32_t n) {
    while (n--) *to++ = *from++;
}

static uint32_t far_same(const uint8_t *a, const uint8_t *b, uint32_t n) {
    while (n--) if (*a++ != *b++) return 0;
    return 1;
}

static void far_send(uint32_t bytes) {
    struct net_ring *const ring = &NET_AREA->from_host;
    if (ring->put - ring->get >= NET_SLOTS) return;
    const uintptr_t to = NET_SLOT(NET_PA, 0, ring->put);
    for (uint32_t i = 0; i < bytes; i++) *(volatile uint8_t *)(to + 8u + i) = far_frame[i];
    *(volatile uint32_t *)to = bytes;
    __asm__ volatile("dsb sy");
    ring->put++;
}

static void far_checksum(uint8_t *at, uint32_t bytes, uint8_t *place) {
    uint32_t sum = 0;
    place[0] = place[1] = 0;
    for (uint32_t i = 0; i < bytes; i++) sum += i & 1u ? at[i] : (uint32_t)at[i] << 8;
    while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
    place[0] = (uint8_t)(~sum >> 8);
    place[1] = (uint8_t)~sum;
}

static void far_ask(void) { /* ARP: who has macOS's address */
    static const uint8_t arp[10] = {8, 6, 0, 1, 8, 0, 6, 4, 0, 1};
    uint8_t *f = far_frame;
    for (uint32_t i = 0; i < 60u; i++) f[i] = i < 6u ? 0xFF : 0;
    far_copy(f + 6, far_mac, 6), far_copy(f + 12, arp, 10), far_copy(f + 22, far_mac, 6), far_copy(f + 28, far_ip, 4);
    far_copy(f + 38, far_peer, 4);
    far.asked++;
    far_send(60);
}

static void far_ping(void) { /* a full frame, so that all of it is tried */
    static uint8_t peer[6] = {2, 0x41, 0x43, 0, 0, 2};
    static const uint8_t ip[10] = {0x45, 0, 5, 0xDC, 0, 1, 0, 0, 64, 1};
    uint8_t *f = far_frame;
    far_copy(f, peer, 6), far_copy(f + 6, far_mac, 6), f[12] = 8, f[13] = 0;
    far_copy(f + 14, ip, 10), far_copy(f + 26, far_ip, 4), far_copy(f + 30, far_peer, 4);
    far_checksum(f + 14, 20, f + 24);
    f[34] = 8, f[35] = 0, f[38] = 0x41, f[39] = 0x43, f[40] = 0, f[41] = (uint8_t)far.sent;
    for (uint32_t i = 42; i < NET_FRAME_MAX; i++) f[i] = (uint8_t)(i * 7u);
    far_checksum(f + 34, NET_FRAME_MAX - 34u, f + 36);
    far.sent++;
    far_send(NET_FRAME_MAX);
}

static void far_poll(uint64_t now, uint64_t hz) {
    struct net_ring *const ring = &NET_AREA->to_host;
    uint8_t *f = far_frame;
    for (; ring->get != ring->put; ring->get++) {
        const uintptr_t from = NET_SLOT(NET_PA, 1, ring->get);
        const uint32_t bytes = *(volatile uint32_t *)from;
        if (bytes < 14u || bytes > NET_FRAME_MAX) continue;
        for (uint32_t i = 0; i < bytes; i++) f[i] = *(volatile uint8_t *)(from + 8u + i);
        if (f[12] == 8 && f[13] == 6 && bytes >= 42u && far_same(f + 38, far_ip, 4)) {
            if (f[21] == 2) {
                far.known = 1;
            } else {
                far_copy(f, f + 6, 6), far_copy(f + 32, f + 22, 10); /* the one who asked is now the target */
                far_copy(f + 6, far_mac, 6), far_copy(f + 22, far_mac, 6), far_copy(f + 28, far_ip, 4), f[21] = 2;
                far_send(bytes);
            }
        } else if (f[12] == 8 && f[13] == 0 && bytes >= 42u && f[14] == 0x45 && f[23] == 1 && far_same(f + 30, far_ip, 4)) {
            const uint32_t size = (uint32_t)f[16] << 8 | f[17];
            if (f[34] == 0) {
                uint32_t good = bytes == NET_FRAME_MAX;
                for (uint32_t i = 42; i < bytes; i++) good &= f[i] == (uint8_t)(i * 7u);
                far.answered += good;
            } else if (f[34] == 8 && size + 14u <= bytes) {
                far_copy(f, f + 6, 6), far_copy(f + 6, far_mac, 6), far_copy(f + 30, f + 26, 4), far_copy(f + 26, far_ip, 4);
                f[34] = 0;
                far_checksum(f + 34, size - 20u, f + 36);
                far.pinged++;
                far_send(bytes);
            }
        } else if (f[12] == 8 && f[13] == 0 && bytes >= 54u && f[14] == 0x45 && f[23] == 6 && f[47] == 2 && far_same(f + 30, far_ip, 4)) {
            /* SYN: an RST with the ACK, 20 bytes without options. The pseudo header is where the ports' IP addresses are. */
            uint8_t port[2];
            far_copy(f, f + 6, 6), far_copy(f + 6, far_mac, 6), far_copy(f + 30, f + 26, 4), far_copy(f + 26, far_ip, 4);
            far_copy(port, f + 34, 2), far_copy(f + 34, f + 36, 2), far_copy(f + 36, port, 2);
            far_copy(f + 42, f + 38, 4);
            for (uint32_t i = 45; !++f[i] && i > 42u; i--) {}
            for (uint32_t i = 38; i < 42u; i++) f[i] = 0;
            f[46] = 0x50, f[47] = 0x14, f[48] = f[49] = f[52] = f[53] = 0;
            f[16] = 0, f[17] = 40;
            f[22] = 0, f[23] = 6, f[24] = 0, f[25] = 20; /* for the checksum, as in the pseudo header */
            far_checksum(f + 22, 32, f + 50);
            f[22] = 64;
            far_checksum(f + 14, 20, f + 24);
            far.refused++;
            far_send(54);
        }
    }
    if (now < far.next) return;
    far.next = now + hz / 5u;
    if (far.known) far_ping();
    else far_ask();
}
#endif
