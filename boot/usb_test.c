/* Runs usb.h on the computer against a small model of the controller:  gcc -Wall -Wextra usb_test.c -o t && ./t
 * It checks the protocol. That the real registers behave like the model only a real board can show. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static uint64_t model_now;
static uint32_t model_read(uint32_t at);
static void model_write(uint32_t at, uint32_t v, uint32_t bytes);
#define USB_NOW() (++model_now)
#define USB_READ(at) model_read(at)
#define USB_WRITE(at, v) model_write(at, v, 4)
#define USB_WRITE8(at, v) model_write(at, v, 1)
#include "net.h"
static uint8_t rings[NET_BYTES] __attribute__((aligned(16)));
#define USB_NET ((struct net_area *)rings)
#define USB_NET_AT ((uintptr_t)rings)
#define USB_DMA(at) ((uint32_t)((uintptr_t)(at) - (uintptr_t)rings + 0x10000u))
#define USB_BARRIER() ((void)0)
#include "usb.h"

#define HZ 1000000u
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static uint32_t plain[0x1000];
static uint8_t ep0_out[64], ep0_in[64], bulk_out[512], bulk_in[2][600];
static uint32_t ep0_out_at, ep0_out_size, ep0_in_size, bulk_out_at, bulk_out_size, bulk_in_size, bulk_in_packets, stalled, ended;
static uint8_t notice[32];
static uint32_t notice_size;
enum { NET_TX = TXCSR0 + 0x20, NET_RX = RXCSR0 + 0x20, NOTICE_TX = TXCSR0 + 0x30 };

static uint32_t take(const uint8_t *from, uint32_t *at, uint32_t size) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < 4 && *at < size; i++) v |= (uint32_t)from[(*at)++] << 8 * i;
    return v;
}

/* The queues: 0 to the computer, 1 from it */
static const uint32_t queue_csr[2] = {TXQCSR + 0x20, RXQCSR + 0x20};
static uint32_t queue_at[2], new_format = 1;
static void *from_dma(uint32_t at, uint32_t bytes) { CHECK(at >= 0x10000u && at - 0x10000u + bytes <= sizeof(rings)); return rings + (at - 0x10000u); }
static struct gpd *queue_gpd(int rx) { CHECK(!(queue_at[rx] & 15u)); return from_dma(queue_at[rx], 16); }
static void queue_done(int rx) { /* on to the next one, where the controller stops if it does not own it */
    struct gpd *g = queue_gpd(rx);
    g->flags &= ~GPD_OWNED;
    queue_at[rx] = g->next;
    if (!(queue_gpd(rx)->flags & GPD_OWNED)) plain[queue_csr[rx] / 4] = 0;
}

static int late; /* a SETUP comes right after the driver has read EPISR, with the flag that the transfer before it has ended */
static uint32_t model_read(uint32_t at) {
    CHECK(!(at & 3) && at < sizeof(plain));
    if (late && at == EP0CSR) late = 0, plain[EPISR / 4] |= SETUPEND, plain[EP0CSR / 4] |= EP0_SETUPPKTRDY;
    if (at == FIFO0) return take(ep0_out, &ep0_out_at, ep0_out_size);
    if (at == FIFO0 + 0x10) return take(bulk_out, &bulk_out_at, bulk_out_size);
    CHECK(at != FIFO0 + 0x30);
    if (at == RXCOUNT0) return ep0_out_size;
    if (at == RXCSR0 + 0xC) return bulk_out_size << 16;
    return plain[at / 4];
}

static void model_write(uint32_t at, uint32_t v, uint32_t bytes) {
    uint32_t *r = &plain[at / 4];
    if (at == FIFO0) { CHECK(ep0_in_size + bytes <= 64); memcpy(ep0_in + ep0_in_size, &v, bytes); ep0_in_size += bytes; return; }
    if (at == FIFO0 + 0x10) { CHECK(bulk_in_size + bytes <= 512); memcpy(bulk_in[bulk_in_packets & 1] + bulk_in_size, &v, bytes); bulk_in_size += bytes; return; }
    CHECK(at != FIFO0 + 0x30);
    if (at == FIFO0 + 0x40) { CHECK(notice_size + bytes <= 16); memcpy(notice + notice_size, &v, bytes); notice_size += bytes; return; }
    CHECK(bytes == 4);
    for (int rx = 0; rx < 2; rx++)
        if (at == queue_csr[rx]) {
            if (v & Q_STOP) { *r = 0; return; }
            if (v & Q_START) { CHECK(!*r && plain[(rx ? NET_RX : NET_TX) / 4] & DMAREQEN); queue_at[rx] = plain[at / 4 + 1]; }
            else CHECK(v == Q_RESUME && queue_at[rx]);
            *r = queue_gpd(rx)->flags & GPD_OWNED ? Q_ACTIVE : 0;
            return;
        }
    if (at == NET_RX) { *r = ((*r & RX_RXPKTRDY) & ~v) | (v & ~RX_RXPKTRDY); return; }
    if (at == EPISR || at == QISR0 || at == COMMON_INTR || at == LINK_INTR) { *r &= ~v; return; }
    if (at == EP0CSR) {
        const uint32_t clear = EP0_RXPKTRDY | EP0_SETUPPKTRDY | EP0_SENTSTALL;
        if (v & EP0_DATAEND) ended++;
        if (v & EP0_SENDSTALL) stalled++;
        *r = ((*r & clear) & ~(v & clear)) | (*r & EP0_FIFOFULL) | (v & ~clear & ~EP0_DATAEND & ~EP0_SENDSTALL & ~EP0_FIFOFULL);
        /* As on the Astro: TXPKTRDY reads 0 at once, and FIFOFULL is there until the computer has taken the packet */
        if (v & EP0_TXPKTRDY) *r = (*r & ~EP0_TXPKTRDY) | EP0_FIFOFULL;
        if (v & EP0_DATAEND) CHECK(!(*r & EP0_FIFOFULL));
        return;
    }
    if (at == RXCSR0) { *r = ((*r & RX_RXPKTRDY) & ~v) | (v & ~RX_RXPKTRDY); return; }
    *r = v;
}

static uint8_t typed_now(void) { uint32_t tell; return usb_getc(&tell); }
static uint8_t answer[4096];
static uint32_t answer_size;
/* A whole control transfer as the computer does it: 1 if it went well, 0 for a stall */
static int control(uint8_t type, uint8_t request, uint16_t value, uint16_t index, uint16_t length, const void *data) {
    const uint8_t s[8] = {type, request, value & 255, value >> 8, index & 255, index >> 8, length & 255, length >> 8};
    memcpy(ep0_out, s, 8);
    ep0_out_at = 0, ep0_out_size = 8, answer_size = 0;
    const uint32_t stalls = stalled, ends = ended;
    if (!late) plain[EP0CSR / 4] |= EP0_SETUPPKTRDY;
    for (int i = 0; i < 100; i++) {
        usb_poll(model_now += 1000, HZ);
        if (stalled != stalls) { plain[EP0CSR / 4] &= ~EP0_SETUPPKTRDY; plain[EP0CSR / 4] |= EP0_SENTSTALL; usb_poll(model_now, HZ); CHECK(!usb.state); return 0; }
        if (plain[EP0CSR / 4] & EP0_FIFOFULL) {
            CHECK(answer_size + ep0_in_size <= length);
            memcpy(answer + answer_size, ep0_in, ep0_in_size);
            answer_size += ep0_in_size;
            ep0_in_size = 0;
            plain[EP0CSR / 4] &= ~(EP0_TXPKTRDY | EP0_FIFOFULL);
        } else if (data && usb.state == 2 && !(plain[EP0CSR / 4] & EP0_RXPKTRDY)) {
            memcpy(ep0_out, data, length);
            ep0_out_at = 0, ep0_out_size = length;
            plain[EP0CSR / 4] |= EP0_RXPKTRDY;
        }
        if (ended != ends) return 1;
    }
    CHECK(!"the transfer never ended");
    return 0;
}

static void type(const char *s) {
    bulk_out_size = (uint32_t)strlen(s), bulk_out_at = 0;
    memcpy(bulk_out, s, bulk_out_size);
    plain[RXCSR0 / 4] |= RX_RXPKTRDY;
    usb_poll(model_now += 1000, HZ);
}

static uint32_t receive(char *to) {
    usb_poll(model_now += 1000, HZ);
    if (!(plain[TXCSR0 / 4] & TX_TXPKTRDY)) return 0;
    const uint32_t n = bulk_in_size;
    memcpy(to, bulk_in[bulk_in_packets++ & 1], n);
    bulk_in_size = 0;
    plain[TXCSR0 / 4] &= ~TX_TXPKTRDY;
    return n;
}

static void pump(void) {
    usb_poll(model_now += 1000, HZ);
}

static uint8_t pattern(uint32_t i) {
    return (uint8_t)(i * 7u + (i >> 8));
}

/* macOS sends a frame, and the computer takes it */
static void net_put(uint32_t bytes) {
    struct net_area *const net = USB_NET;
    uint8_t *slot = (uint8_t *)NET_SLOT(USB_NET_AT, 1, net->to_host.put);
    CHECK(net->to_host.put - net->to_host.get < NET_SLOTS);
    memcpy(slot, &bytes, 4);
    for (uint32_t i = 0; i < bytes; i++) slot[8 + i] = pattern(i + bytes);
    net->to_host.put++;
}
static void net_arrives(uint32_t bytes, uint32_t size) {
    CHECK(plain[queue_csr[0] / 4] == Q_ACTIVE);
    const struct gpd *g = queue_gpd(0);
    CHECK(g->flags & GPD_OWNED && (g->length & 0xFFFF) == bytes);
    CHECK(!!(new_format ? g->flags & GPD_ZLP : g->length & 1u << 29) == !(bytes % size));
    const uint8_t *data = from_dma(g->buffer, bytes);
    for (uint32_t i = 0; i < bytes; i++) CHECK(data[i] == pattern(i + bytes));
    queue_done(0);
}
static void net_send(uint32_t bytes, uint32_t size) {
    net_put(bytes), pump(), net_arrives(bytes, size), pump();
}

static int net_type_now(uint32_t bytes, uint32_t size) { /* the computer sends a frame; 0: there is no buffer */
    for (uint32_t at = 0, last = 0; !last;) {
        if (plain[queue_csr[1] / 4] != Q_ACTIVE) { CHECK(!at); return 0; }
        struct gpd *g = queue_gpd(1);
        CHECK(g->flags & GPD_OWNED);
        const uint32_t room = new_format ? g->flags >> 12 : g->flags >> 16;
        CHECK(room >= 1514 && room % size == 0);
        const uint32_t n = bytes - at < room ? bytes - at : room;
        uint8_t *to = from_dma(g->buffer, room);
        for (uint32_t i = 0; i < n; i++) to[i] = pattern(at + i);
        g->length = (g->length & (new_format ? 0xFFF00000u : 0xFFFF0000u)) | n;
        at += n, last = n < room;
        queue_done(1);
    }
    return 1;
}
static void net_type(uint32_t bytes, uint32_t size) {
    CHECK(net_type_now(bytes, size));
    pump();
}

static void net_take(uint32_t bytes) {
    struct net_area *const net = USB_NET;
    CHECK(net->from_host.put != net->from_host.get);
    const uint8_t *slot = (uint8_t *)NET_SLOT(USB_NET_AT, 0, net->from_host.get++);
    CHECK(!memcmp(slot, &bytes, 4));
    for (uint32_t i = 0; i < bytes; i++) CHECK(slot[8 + i] == pattern(i));
}

static void ethernet(uint32_t size) {
    static const uint32_t sizes[] = {14, 60, 63, 64, 65, 128, 511, 512, 513, 1024, 1025, 1513, 1514};
    struct net_area *const net = USB_NET;
    CHECK(control(0x81, 10, 0, 3, 1, 0) && answer[0] == 0);
    CHECK(control(1, 11, 1, 3, 0, 0) && net->link && usb.net_on && !control(1, 11, 2, 3, 0, 0) && !control(1, 11, 1, 1, 0, 0));
    CHECK(control(0x81, 10, 0, 3, 1, 0) && answer[0] == 1 && control(0x21, 0x43, 0xE, 2, 0, 0));
    CHECK((plain[NET_TX / 4] & 0x7FF) == size && (plain[NET_RX / 4] & 0x7FF) == size);
    CHECK(notice_size == 8 && notice[1] == 0 && notice[2] == 1); /* connected, */
    notice_size = 0, plain[NOTICE_TX / 4] &= ~TX_TXPKTRDY;
    pump();
    CHECK(notice_size == 16 && notice[1] == 0x2A); /* and how fast */
    notice_size = 0, plain[NOTICE_TX / 4] &= ~TX_TXPKTRDY;
    for (uint32_t round = 0; round < 5; round++)
        for (uint32_t i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) net_send(sizes[i], size), net_type(sizes[i], size), net_take(sizes[i]);
    pump();
    CHECK(notice_size == 0 && net->from_host.put == net->from_host.get && net->to_host.put == net->to_host.get);
    /* Too long or too short: gone, and the next one is good */
    const uint32_t dropped = net->from_host.dropped;
    static const uint32_t bad[] = {1515, 1536, 4000, 9};
    for (uint32_t i = 0; i < 4; i++) {
        net_type(bad[i], size);
        CHECK(net->from_host.put != net->from_host.get);
        for (; net->from_host.get != net->from_host.put; net->from_host.get++) CHECK(!*(uint32_t *)NET_SLOT(USB_NET_AT, 0, net->from_host.get));
        pump();
    }
    net_type(300, size), net_take(300);
    CHECK(net->from_host.dropped == dropped + 4 && net->from_host.put == net->from_host.get);
    pump();
    /* A full ring stops the computer, and nothing is lost */
    for (uint32_t i = 0; i < NET_SLOTS; i++) net_type(100 + i, size);
    CHECK(!net_type_now(40, size));
    pump();
    CHECK(!net_type_now(40, size));
    for (uint32_t i = 0; i < NET_SLOTS; i++) net_take(100 + i);
    pump();
    net_type(40, size), net_take(40), pump();
    for (uint32_t i = 0; i < NET_SLOTS; i++) net_put(100 + i);
    pump(), pump();
    CHECK(net->to_host.put - net->to_host.get == NET_SLOTS);
    for (uint32_t i = 0; i < NET_SLOTS; i++) net_arrives(100 + i, size);
    CHECK(!plain[queue_csr[0] / 4]);
    pump();
    CHECK(net->to_host.put == net->to_host.get);
    net_send(77, size);
    /* Both at once with the console */
    usb_putc('x');
    char text[600];
    net_type(200, size);
    CHECK(receive(text) == 1 && text[0] == 'x');
    net_take(200);
    CHECK(control(2, 3, 0, 0x83, 0, 0) && control(0x82, 0, 0, 0x83, 2, 0) && answer[0] == 1 && control(2, 1, 0, 0x83, 0, 0));
    CHECK(control(1, 11, 0, 3, 0, 0) && !plain[queue_csr[0] / 4] && !plain[queue_csr[1] / 4] && !net->link && !control(0x82, 0, 0, 0x83, 2, 0));
    net->to_host.put++, pump();
    CHECK(net->to_host.get == net->to_host.put); /* off: frames are lost and not kept */
    CHECK(control(1, 11, 1, 3, 0, 0) && net->link);
    notice_size = 0, plain[NOTICE_TX / 4] &= ~TX_TXPKTRDY, pump(), notice_size = 0, plain[NOTICE_TX / 4] &= ~TX_TXPKTRDY;
}

/* The port changes hands. What is not part of the state is spoiled each time */
static void change(uint32_t who) {
    usb_send = 0, memset(usb_reply, 0xEE, sizeof(usb_reply));
    CHECK(usb_take(who) && usb.owner == who && plain[LV1IECR / 4] == ~0u);
}
static void hands(uint32_t size) {
    struct net_area *const net = USB_NET;
    char text[600];
    /* Nothing under way */
    change(USB_DRIVER);
    net_send(300, size), net_type(300, size), net_take(300), pump();
    change(USB_STUB);
    /* Frames to the computer: one gone and not taken back, one with the controller, one that only waits in the ring */
    net_put(100), net_put(200), pump(), net_arrives(100, size), net_put(300);
    change(USB_DRIVER);
    pump(), net_arrives(200, size), net_arrives(300, size), pump();
    CHECK(net->to_host.put == net->to_host.get);
    /* And from it: one handed on but not taken, one arrived but not handed on */
    net_type(400, size);
    CHECK(net_type_now(500, size));
    change(USB_STUB);
    pump(), net_take(400), net_take(500), pump();
    for (uint32_t i = 0; i < 3 * NET_SLOTS; i++) {
        if (!(i % 7)) change(i & 1 ? USB_DRIVER : USB_STUB);
        net_send(14 + i, size), net_type(14 + i, size), net_take(14 + i);
    }
    change(USB_STUB);
    /* The console: a packet that the computer has not fetched, and more behind it */
    for (uint32_t i = 0; i < 700; i++) usb_putc((char)(i % 251));
    pump();
    change(USB_DRIVER);
    uint32_t got = 0, n;
    while ((n = receive(text))) for (uint32_t i = 0; i < n; i++, got++) CHECK((uint8_t)text[i] == got % 251);
    CHECK(got == 700);
    CHECK(usb_putc('a') && !usb_putc('b') && receive(text) == 2 && usb_putc('c') && receive(text) == 1); /* only the first one wakes */
    type("ls");
    change(USB_STUB);
    CHECK(typed_now() == 'l' && typed_now() == 's' && !usb_has_input());
    /* Nobody reads what is typed: it waits in the controller, nothing is lost, and who makes room says so */
    memset(text, 'q', 64), text[64] = 0;
    uint32_t packets = 0, tell, told = 0, bytes = 0;
    for (; packets < 64 && !(plain[RXCSR0 / 4] & RX_RXPKTRDY); packets++) type(text);
    CHECK(packets > 1 && packets < 64);
    for (; usb_has_input(); bytes++) { CHECK(usb_getc(&tell) == 'q'); told += tell; }
    CHECK(told);
    for (pump(); usb_has_input(); bytes++) CHECK(typed_now() == 'q');
    CHECK(bytes == packets * 64);
    /* A control transfer under way, or one that nobody has seen yet: the port stays where it is */
    const uint8_t s[8] = {0x80, 6, 0, 2, 0, 0, 154, 0}, c[8] = {0x21, 0x20, 0, 0, 0, 0, 7, 0};
    memcpy(ep0_out, s, 8), ep0_out_at = 0, ep0_out_size = 8;
    plain[EP0CSR / 4] |= EP0_SETUPPKTRDY;
    CHECK(!usb_take(USB_DRIVER) && usb.owner == USB_STUB);
    pump();
    CHECK(usb.state == 1 && !usb_take(USB_DRIVER));
    /* The owner dies there: the other one takes it, and the computer asks again */
    usb.owner = USB_DRIVER, usb_seize(USB_STUB, HZ), usb_send = 0;
    plain[EP0CSR / 4] &= ~(EP0_TXPKTRDY | EP0_FIFOFULL), ep0_in_size = 0, plain[EPISR / 4] = SETUPEND;
    CHECK(control(0x80, 6, 0x200, 0, 255, 0) && answer_size == 154);
    /* The same while it waits for data from the computer */
    memcpy(ep0_out, c, 8), ep0_out_at = 0, ep0_out_size = 8;
    plain[EP0CSR / 4] |= EP0_SETUPPKTRDY;
    pump();
    CHECK(usb.state == 2 && !usb_take(USB_DRIVER));
    usb.owner = USB_DRIVER, usb_seize(USB_STUB, HZ);
    CHECK(control(0x80, 6, 0x100, 0, 18, 0) && answer_size == 18);
    /* The driver is inside and does not come out: the stub waits, but not for ever. After that the driver does not get in */
    usb.owner = USB_DRIVER;
    CHECK(usb_enter(0));
    uint64_t before = model_now;
    usb_seize(USB_STUB, HZ);
    CHECK(usb.owner == USB_STUB && model_now - before >= HZ / 200 && model_now - before < HZ / 100);
    usb_leave(0);
    CHECK(!usb_enter(0) && !usb_enter(1) && !usb.inside[0] && !usb.inside[1]);
    /* Nobody inside: at once */
    usb.owner = USB_DRIVER, before = model_now, usb_seize(USB_STUB, HZ);
    CHECK(model_now - before < 10);
    net_send(400, size), net_type(400, size), net_take(400), pump();
    CHECK(usb.configured && usb.net_on && usb.open);
}

static void bus_reset(uint32_t speed) {
    plain[COMMON_INTR / 4] = BUS_RESET;
    usb_poll(model_now += 1000, HZ);
    plain[DEVICE_CONF / 4] |= speed;
}

int main(int argc, char **argv) { /* with an argument: the descriptors from before version 0x1003 */
    char text[2048];
    (void)argv;
    new_format = argc < 2;
    plain[TRUNK_VERS / 4] = new_format ? 0x10030000u : 0x10020000u;
    plain[POWER / 4] = 0x64E1;
    usb_start(model_now, HZ);
    CHECK(!(plain[POWER / 4] & SOFT_CONN));
    usb_poll(model_now += 1000, HZ);
    CHECK(!(plain[POWER / 4] & SOFT_CONN));
    usb_poll(model_now += HZ, HZ);
    CHECK(plain[POWER / 4] & SOFT_CONN);
    for (int speed = 1; speed <= 3; speed += 2) {
        const uint32_t size = speed == 3 ? 512 : 64;
        bus_reset((uint32_t)speed);
        CHECK(control(0x80, 6, 0x100, 0, 64, 0) && answer_size == 18 && answer[7] == 64);
        CHECK(control(0, 5, 9, 0, 0, 0) && plain[DEVICE_CONF / 4] == (9u << 24 | (uint32_t)speed));
        CHECK(control(0x80, 6, 0x200, 0, 9, 0) && answer_size == 9 && answer[2] == 154);
        CHECK(control(0x80, 6, 0x200, 0, 255, 0) && answer_size == 154);
        uint32_t at = 0, endpoints = 0, interfaces = 0;
        for (; at < 154; at += answer[at]) {
            CHECK(answer[at] >= 2);
            interfaces += answer[at + 1] == 4;
            if (answer[at + 1] == 5) { endpoints++; if (answer[at + 3] == 2) CHECK((answer[at + 4] | answer[at + 5] << 8) == (int)size); }
        }
        CHECK(at == 154 && endpoints == 6 && interfaces == 5);
        for (uint16_t i = 0; i < 5; i++) CHECK(control(0x80, 6, 0x300 | i, 0x409, 255, 0) && answer_size == answer[0] && answer[1] == 3);
        CHECK(control(0x80, 6, 0x302, 0x409, 255, 0) && answer_size == 50);
        CHECK(!control(0x80, 6, 0x305, 0x409, 255, 0));
        CHECK(!control(0x80, 6, 0xF00, 0, 255, 0));
        CHECK(control(0x80, 6, 0x600, 0, 10, 0) && answer_size == 10);
        CHECK(control(0, 9, 1, 0, 0, 0) && usb.configured && (plain[TXCSR0 / 4] & 0x7FF) == size && (plain[RXCSR0 / 4] & 0x7FF) == size);
        CHECK(control(0x80, 8, 0, 0, 1, 0) && answer[0] == 1);
        const uint8_t coding[7] = {0, 0x10, 0x0E, 0, 0, 0, 8};
        CHECK(control(0x21, 0x20, 0, 0, 7, coding) && control(0xA1, 0x21, 0, 0, 7, 0) && !memcmp(answer, coding, 7));
        CHECK(!control(0x21, 0x02, 0, 0, 4, coding) && !control(0x40, 0x33, 0, 0, 0, 0));
        CHECK(control(0x21, 0x23, 0, 0, 0, 0) && !usb.broken && control(0x21, 0x23, 0xFFFF, 0, 0, 0) && usb.broken);
        usb.broken = 0;
        /* Nobody has the port open: nothing goes out. In the first half second typing is dropped. */
        usb.out_from = usb.out_to = 0;
        for (const char *s = "hello"; *s; s++) usb_putc(*s);
        CHECK(!receive(text));
        CHECK(control(0x21, 0x22, 3, 0, 0, 0) && !receive(text));
        type("echo");
        CHECK(!usb_has_input());
        model_now += HZ;
        CHECK(receive(text) == 5 && !memcmp(text, "hello", 5) && !receive(text));
        type("ls\r");
        CHECK(typed_now() == 'l' && typed_now() == 's' && typed_now() == '\r' && !usb_has_input());
        /* A lot of output, more than the ring holds: the newest bytes arrive, in order, and never a full packet */
        for (uint32_t i = 0; i < 3 * OUT_ROOM; i++) usb_putc((char)(i % 251));
        uint32_t got = 0, n;
        while ((n = receive(text))) {
            CHECK(n < size);
            for (uint32_t i = 0; i < n; i++, got++) CHECK((uint8_t)text[i] == (3 * OUT_ROOM - (OUT_ROOM - 1) + got) % 251);
        }
        CHECK(got == OUT_ROOM - 1);
        CHECK(control(2, 3, 0, 0x81, 0, 0) && control(0x82, 0, 0, 0x81, 2, 0) && answer[0] == 1);
        CHECK(control(2, 1, 0, 0x81, 0, 0) && control(0x82, 0, 0, 0x81, 2, 0) && answer[0] == 0);
        ethernet(size);
        hands(size);
        late = 1;
        CHECK(control(0x80, 6, 0x200, 0, 255, 0) && answer_size == 154);
        late = 1;
        CHECK(control(0x80, 6, 0x302, 0x409, 255, 0) && answer_size == 50);
        /* The computer gives up in the middle and starts again */
        const uint8_t s[8] = {0x80, 6, 0, 2, 0, 0, 154, 0};
        memcpy(ep0_out, s, 8), ep0_out_at = 0, ep0_out_size = 8;
        plain[EP0CSR / 4] |= EP0_SETUPPKTRDY;
        usb_poll(model_now += 1000, HZ);
        CHECK(usb.state == 1);
        plain[EP0CSR / 4] &= ~(EP0_TXPKTRDY | EP0_FIFOFULL), ep0_in_size = 0, plain[EPISR / 4] = SETUPEND;
        CHECK(control(0x80, 6, 0x100, 0, 18, 0) && answer_size == 18);
    }
    puts("ok: usb.h does what a computer expects, at full and at high speed");
}
