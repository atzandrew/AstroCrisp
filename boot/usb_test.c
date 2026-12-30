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
#include "usb.h"

#define HZ 1000000u
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static uint32_t plain[0x1000];
static uint8_t ep0_out[64], ep0_in[64], bulk_out[512], bulk_in[2][600];
static uint32_t ep0_out_at, ep0_out_size, ep0_in_size, bulk_out_at, bulk_out_size, bulk_in_size, bulk_in_packets, stalled, ended;

static uint32_t take(const uint8_t *from, uint32_t *at, uint32_t size) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < 4 && *at < size; i++) v |= (uint32_t)from[(*at)++] << 8 * i;
    return v;
}

static uint32_t model_read(uint32_t at) {
    CHECK(!(at & 3) && at < sizeof(plain));
    if (at == FIFO0) return take(ep0_out, &ep0_out_at, ep0_out_size);
    if (at == FIFO0 + 0x10) return take(bulk_out, &bulk_out_at, bulk_out_size);
    if (at == RXCOUNT0) return ep0_out_size;
    if (at == RXCSR0 + 0xC) return bulk_out_size << 16;
    return plain[at / 4];
}

static void model_write(uint32_t at, uint32_t v, uint32_t bytes) {
    uint32_t *r = &plain[at / 4];
    if (at == FIFO0) { CHECK(ep0_in_size + bytes <= 64); memcpy(ep0_in + ep0_in_size, &v, bytes); ep0_in_size += bytes; return; }
    if (at == FIFO0 + 0x10) { CHECK(bulk_in_size + bytes <= 512); memcpy(bulk_in[bulk_in_packets & 1] + bulk_in_size, &v, bytes); bulk_in_size += bytes; return; }
    CHECK(bytes == 4);
    if (at == EPISR || at == COMMON_INTR || at == LINK_INTR) { *r &= ~v; return; }
    if (at == EP0CSR) {
        const uint32_t clear = EP0_RXPKTRDY | EP0_SETUPPKTRDY | EP0_SENTSTALL;
        if (v & EP0_DATAEND) ended++;
        if (v & EP0_SENDSTALL) stalled++;
        *r = ((*r & clear) & ~(v & clear)) | (v & ~clear & ~EP0_DATAEND & ~EP0_SENDSTALL);
        if (v & EP0_TXPKTRDY) *r |= EP0_FIFOFULL;
        return;
    }
    if (at == RXCSR0) { *r = ((*r & RX_RXPKTRDY) & ~v) | (v & ~RX_RXPKTRDY); return; }
    *r = v;
}

static uint8_t answer[4096];
static uint32_t answer_size;
/* A whole control transfer as the computer does it: 1 if it went well, 0 for a stall */
static int control(uint8_t type, uint8_t request, uint16_t value, uint16_t index, uint16_t length, const void *data) {
    const uint8_t s[8] = {type, request, value & 255, value >> 8, index & 255, index >> 8, length & 255, length >> 8};
    memcpy(ep0_out, s, 8);
    ep0_out_at = 0, ep0_out_size = 8, answer_size = 0;
    const uint32_t stalls = stalled, ends = ended;
    plain[EP0CSR / 4] |= EP0_SETUPPKTRDY;
    for (int i = 0; i < 100; i++) {
        usb_poll(model_now += 1000, HZ);
        if (stalled != stalls) { plain[EP0CSR / 4] &= ~EP0_SETUPPKTRDY; plain[EP0CSR / 4] |= EP0_SENTSTALL; usb_poll(model_now, HZ); CHECK(!usb.state); return 0; }
        if (plain[EP0CSR / 4] & EP0_TXPKTRDY) {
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

static void bus_reset(uint32_t speed) {
    plain[COMMON_INTR / 4] = BUS_RESET;
    usb_poll(model_now += 1000, HZ);
    plain[DEVICE_CONF / 4] |= speed;
}

int main(void) {
    char text[2048];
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
        CHECK(control(0x80, 6, 0x200, 0, 9, 0) && answer_size == 9 && answer[2] == 67);
        CHECK(control(0x80, 6, 0x200, 0, 255, 0) && answer_size == 67);
        uint32_t at = 0, endpoints = 0, interfaces = 0;
        for (; at < 67; at += answer[at]) {
            CHECK(answer[at] >= 2);
            interfaces += answer[at + 1] == 4;
            if (answer[at + 1] == 5) { endpoints++; if (answer[at + 3] == 2) CHECK((answer[at + 4] | answer[at + 5] << 8) == (int)size); }
        }
        CHECK(at == 67 && endpoints == 3 && interfaces == 2);
        for (uint16_t i = 0; i < 4; i++) CHECK(control(0x80, 6, 0x300 | i, 0x409, 255, 0) && answer_size == answer[0] && answer[1] == 3);
        CHECK(control(0x80, 6, 0x302, 0x409, 255, 0) && answer_size == 66); /* more than one packet */
        CHECK(!control(0x80, 6, 0x304, 0x409, 255, 0));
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
        CHECK(usb_getc() == 'l' && usb_getc() == 's' && usb_getc() == '\r' && !usb_has_input());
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
        /* The computer gives up in the middle and starts again */
        const uint8_t s[8] = {0x80, 6, 0, 2, 0, 0, 67, 0};
        memcpy(ep0_out, s, 8), ep0_out_at = 0, ep0_out_size = 8;
        plain[EP0CSR / 4] |= EP0_SETUPPKTRDY;
        usb_poll(model_now += 1000, HZ);
        CHECK(usb.state == 1);
        plain[EP0CSR / 4] &= ~(EP0_TXPKTRDY | EP0_FIFOFULL), ep0_in_size = 0, plain[EPISR / 4] = SETUPEND;
        CHECK(control(0x80, 6, 0x100, 0, 18, 0) && answer_size == 18);
    }
    puts("ok: usb.h does what a computer expects, at full and at high speed");
}
