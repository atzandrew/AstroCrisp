/* A USB serial port (CDC ACM) for the console and a USB Ethernet adapter (CDC ECM) for macOS's en0, on MediaTek's MTU3
 * controller in device mode. The EL2 stub polls it, without
 * interrupts. macOS's driver (kext/astro_usb.hpp) uses this file as well: it takes the port over as it is, in the middle of everything, and
 * the stub takes it back when macOS panics. So all that has to be remembered is in struct usb_state, which both can see. The controller itself moves the Ethernet frames (DMA). Linux has set up the PHY, the clocks and the device role, and kexec leaves them on.
 *
 * What the registers do is from Linux's drivers/usb/mtu3 and MediaTek's older mu3d driver; the code is new.
 *
 * The frames are in the rings of net.h, at USB_NET. The test (usb_test.c) defines USB_READ and USB_WRITE itself. */
#ifndef ASTRO_USB_H
#define ASTRO_USB_H
#include <stdint.h>
#include "net.h"

#ifndef USB_BARRIER
#define USB_BARRIER() __asm__ volatile("dsb sy" ::: "memory")
#endif
#ifndef USB_READ
#define USB_DMA(at) ((uint32_t)(uintptr_t)(at)) /* the rings are below 4 GiB */
#define USB_READ(at) (*(volatile uint32_t *)(uintptr_t)(USB_PA + (at)))
#define USB_WRITE(at, v) (*(volatile uint32_t *)(uintptr_t)(USB_PA + (at)) = (v))
#define USB_WRITE8(at, v) (*(volatile uint8_t *)(uintptr_t)(USB_PA + (at)) = (v))
#endif

/* From USB_PA: the device's registers at 0x1000, the power and clock control (IPPC) at 0x3e00 */
#define DEV 0x1000u
#define IPPC 0x3E00u
enum {
    EPISR = DEV + 0x080, EPIECR = DEV + 0x08C, EPIESR = DEV + 0x088, LV1IESR = DEV + 0x008, LV1IECR = DEV + 0x00C, EP0CSR = DEV + 0x100, RXCOUNT0 = DEV + 0x108,
    TXCSR0 = DEV + 0x110, RXCSR0 = DEV + 0x210, FIFO0 = DEV + 0x300, /* + 0x10 for each endpoint */
    /* The queues for DMA, "QMU"; TXQ and RXQ: + 0x10 for each endpoint after the first */
    QCR1 = DEV + 0x404, QCR3 = DEV + 0x40C, QFCR = DEV + 0x428, TXQHI = DEV + 0x484, RXQHI = DEV + 0x4C4, TXQCSR = DEV + 0x510,
    RXQCSR = DEV + 0x610, QISR0 = DEV + 0x700, QIESR0 = DEV + 0x708, QIECR0 = DEV + 0x70C, RQERR0 = DEV + 0x7C0, RQERR1 = DEV + 0x7D0,
    DEVICE_CONF = DEV + 0x800, EP_RST = DEV + 0x804, LINK_INTR = DEV + 0x854,
    USB3_CONFIG = DEV + 0x141C, POWER = DEV + 0x2404, DEVICE_CONTROL = DEV + 0x240C, COMMON_INTR_ENABLE = DEV + 0x2418, COMMON_INTR = DEV + 0x241C,
    LINK_RESET_INFO = DEV + 0x2424, LPM_PARAMETER = DEV + 0x2444, OPSTATE = DEV + 0x2460,
    PW_CTRL2 = IPPC + 0x08, PW_STS1 = IPPC + 0x10, U2_CTRL = IPPC + 0x50, DEV_RST = IPPC + 0x98, TRUNK_VERS = IPPC + 0xA4,
};
#define EP0_SENDSTALL (1u << 25)
#define EP0_FIFOFULL (1u << 23)
#define EP0_SENTSTALL (1u << 22) /* these three: writing 1 clears */
#define EP0_DPHTX (1u << 20)
#define EP0_DATAEND (1u << 19)
#define EP0_TXPKTRDY (1u << 18)
#define EP0_SETUPPKTRDY (1u << 17)
#define EP0_RXPKTRDY (1u << 16)
#define EP0_KEEP (~(EP0_RXPKTRDY | EP0_SETUPPKTRDY | EP0_SENTSTALL))
#define TX_FIFOFULL (1u << 25)
#define TX_SENTSTALL (1u << 22)
#define TX_SENDSTALL (1u << 21)
#define TX_TXPKTRDY (1u << 16)
#define RX_SENTSTALL (1u << 22)
#define RX_SENDSTALL (1u << 21)
#define RX_RXPKTRDY (1u << 16)
#define DMAREQEN (1u << 29) /* for both directions */
#define TX_FLUSHFIFO (1u << 20)
#define Q_ACTIVE (1u << 15)
#define Q_STOP (1u << 2)
#define Q_RESUME (1u << 1)
#define Q_START (1u << 0)
#define GPD_OWNED (1u << 0) /* by the controller, which clears it when it is done */
#define GPD_TELL (1u << 7)  /* an interrupt when it is done, if macOS has switched that on */
#define GPD_ZLP (1u << 6)   /* an empty packet after the data; bit 29 of the last word before version 0x1003 */
#define SETUPEND (1u << 16)
#define LV1_USED (1u << 4 | 1u << 1 | 1u << 0) /* the bus, the queues, the endpoints */
#define SOFT_CONN (1u << 6)
#define HS_ENABLE (1u << 5)
#define SUSPENDM (1u << 0)
#define BUS_RESET (1u << 2)

/* Endpoints. The FIFO's units are 16 bytes. Both directions have 8 KiB of their own. */
#define DATA_EP 1u       /* the console, in and out */
#define NOTICE_EP 2u     /* in; ACM wants one, and nothing is ever sent on it */
#define NET_EP 3u        /* Ethernet, in and out */
#define NET_NOTICE_EP 4u /* in: that the cable is there */
#define OUT_ROOM 0x4000u /* powers of 2, as the rings are counted without end */
#define IN_ROOM 0x400u

enum { USB_STUB, USB_DRIVER };

struct usb_state {
    uint32_t owner, passes; /* passes: the driver counts, so that the stub sees whether it is alive */
    uint32_t state;        /* the control transfer: 0 waits for a SETUP, 1 sends, 2 receives, 3 has sent the last packet */
    uint32_t left, zero;   /* zero: an empty packet has to follow */
    uint32_t configured, open, broken, stalled; /* stalled: a bit for each endpoint, in ones from 16 on */
    uint64_t open_since, connect_at, connected;
    uint32_t setups, resets, ends, ends_in_transfer, overtaken;
    uint8_t line_coding[8];
    /* What somebody types, and what the console has printed. Only one side writes each number: the stub in_from and out_to, the owner of the
     * port in_to and out_from. If the owner does not keep up, it leaves out the oldest */
    uint32_t in_from, in_to, out_from, out_to;
    uint8_t in[IN_ROOM], out[OUT_ROOM];
    uint32_t net_on, notices;            /* the computer has switched the network on; notices still to send */
    uint32_t given_out, given_in;        /* the slots of net.h that the controller has got, counted like `put` and `get` */
    uint32_t receive_too_long, new_gpd;  /* new_gpd: how the controller wants its descriptors */
    uint32_t frames_out, frames_in;
    uint32_t inside[2]; /* macOS's driver is at the controller or at this state: with the lock of astro_net.cpp, and without */
};
#ifdef __cplusplus
#define USB_ASSERT static_assert
#else
#define USB_ASSERT _Static_assert
#endif
USB_ASSERT(sizeof(struct usb_state) <= NET_BYTES - NET_USB_AT, "the state fits behind the rings");
#define usb (*(volatile struct usb_state *)(USB_NET_AT + NET_USB_AT))
/* Of the answer that is on its way: the port does not change hands then */
static const uint8_t *usb_send;
static uint8_t usb_reply[8];

static const uint8_t usb_device[18] = {18, 1, 0x00, 0x02, 0xEF, 2, 1, 64, 0x09, 0x12, 0x01, 0x00, /* pid.codes' number for tests */
                                       0x01, 0x01, 1, 2, 3, 1};
static const uint8_t usb_qualifier[10] = {10, 6, 0x00, 0x02, 0xEF, 2, 1, 64, 1, 0};
#define USB_CONFIG_BYTES 154
#define USB_CONFIG(name, type, size_low, size_high)                                                                          \
    static const uint8_t name[USB_CONFIG_BYTES] = {                                                                          \
        9, type, USB_CONFIG_BYTES, 0, 4, 1, 0, 0xC0, 0, /* own power */                                                      \
        8, 11, 0, 2, 2, 2, 0, 0, /* two interfaces are the serial port */                                                    \
        9, 4, 0, 0, 1, 2, 2, 0, 0, /* no AT commands */                                                                      \
        5, 0x24, 0, 0x10, 0x01, 5, 0x24, 1, 0, 1, 4, 0x24, 2, 6, 5, 0x24, 6, 0, 1,                                           \
        7, 5, 0x80 | NOTICE_EP, 3, 16, 0, 9,                                                                                 \
        9, 4, 1, 0, 2, 10, 0, 0, 0,                                                                                          \
        7, 5, DATA_EP, 2, size_low, size_high, 0, 7, 5, 0x80 | DATA_EP, 2, size_low, size_high, 0,                           \
        8, 11, 2, 2, 2, 6, 0, 0, /* and two are Ethernet */                                                                  \
        9, 4, 2, 0, 1, 2, 6, 0, 0,                                                                                           \
        5, 0x24, 0, 0x10, 0x01, 5, 0x24, 6, 2, 3,                                                                            \
        13, 0x24, 15, 4, 0, 0, 0, 0, NET_FRAME_MAX & 255, NET_FRAME_MAX >> 8, 0, 0, 0,                                       \
        7, 5, 0x80 | NET_NOTICE_EP, 3, 16, 0, 9,                                                                             \
        9, 4, 3, 0, 0, 10, 0, 0, 0, /* off */                                                                                \
        9, 4, 3, 1, 2, 10, 0, 0, 0, /* on */                                                                                 \
        7, 5, NET_EP, 2, size_low, size_high, 0, 7, 5, 0x80 | NET_EP, 2, size_low, size_high, 0}
USB_CONFIG(usb_config_high, 2, 0, 2);
USB_CONFIG(usb_config_full, 2, 64, 0);
USB_CONFIG(usb_other_high, 7, 0, 2);
USB_CONFIG(usb_other_full, 7, 64, 0);
static const uint8_t usb_languages[4] = {4, 3, 0x09, 0x04};
/* The last one is the computer's MAC address. macOS has 02:41:43:00:00:02. */
static const char *const usb_strings[4] = {"AstroCrisp", "macOS on the Astro Slide", "1", "024143000001"};

/* For the bits that hand a packet over. The controller needs a moment until they read as what they now are. Linux
 * never reads them that early, as it waits for an interrupt. */
static void usb_hand_over(uint32_t at, uint32_t value) {
    USB_WRITE(at, value);
    (void)USB_READ(at);
    for (uint64_t end = USB_NOW() + 26u; USB_NOW() < end;) {} /* 2 us of the Astro's 13 MHz */
}

/* With USB_TRACE: the last events, for the log, when the computer has waited two seconds for an answer */
#ifdef USB_TRACE
static struct { uint32_t ms10, what, a, b; } usb_events[96];
static uint32_t usb_event_count, usb_traces;
static uint64_t usb_event_last;
static void usb_event(uint32_t what, uint32_t a, uint32_t b) {
    usb_event_last = USB_NOW();
    const uint32_t i = usb_event_count++ % 96u;
    usb_events[i].ms10 = (uint32_t)(usb_event_last / 1300u);
    usb_events[i].what = what, usb_events[i].a = a, usb_events[i].b = b;
}
static void usb_trace_check(uint64_t now, uint64_t hz) {
    if (usb.net_on || usb_event_count < 8u || now - usb_event_last < 2u * hz || usb_traces >= 6u) return;
    usb_traces++;
    log_puts("\n[EL2] USB is stuck;");
    log_value("state", usb.state), log_value("csr", USB_READ(EP0CSR)), log_value("episr", USB_READ(EPISR));
    log_value("conf", USB_READ(DEVICE_CONF)), log_value("power", USB_READ(POWER)), log_value("common", USB_READ(COMMON_INTR));
    log_value("ms10", now / 1300u);
    for (uint32_t i = usb_event_count > 48u ? usb_event_count - 48u : 0; i < usb_event_count; i++) {
        log_puts("\n[EL2] ");
        log_value("t", usb_events[i % 96u].ms10), log_putc(' '), log_putc((char)usb_events[i % 96u].what);
        log_value("a", usb_events[i % 96u].a), log_value("b", usb_events[i % 96u].b);
    }
    log_puts("\n");
    usb_event_count = 0;
}
#else
#define usb_event(what, a, b) ((void)0)
#endif

static uint32_t usb_high_speed(void) {
    return (USB_READ(DEVICE_CONF) & 7u) == 3u;
}

static uint32_t usb_is_in(uint32_t endpoint) {
    return endpoint >> 7;
}

static uint32_t usb_csr(uint32_t endpoint) {
    return (usb_is_in(endpoint) ? TXCSR0 : RXCSR0) + 0x10u * ((endpoint & 15u) - 1u);
}

static uint32_t usb_bit(uint32_t endpoint) {
    return (usb_is_in(endpoint) ? 1u << 16 : 1u) << (endpoint & 15u);
}

static void usb_endpoint(uint32_t endpoint, uint32_t on, uint32_t type, uint32_t size, uint32_t fifo, uint32_t packets) {
    const uint32_t csr = usb_csr(endpoint);
    USB_WRITE(EP_RST, usb_bit(endpoint)); /* the data toggle */
    USB_WRITE(EP_RST, 0);
    USB_WRITE(csr, on ? size : 0);
    USB_WRITE(csr + 4u, on ? (packets - 1u) << 8 | type << 4 : 0);
    USB_WRITE(csr + 8u, on ? (type ? 9u << 24 : 0) | 9u << 16 | fifo >> 4 : 0); /* 9: 512 bytes for each packet */
    usb.stalled &= ~usb_bit(endpoint);
}

/* A descriptor of the controller's, one for each slot of net.h and always for the same one, in two rings of NET_SLOTS */
struct gpd {
    volatile uint32_t flags, next, buffer, length;
};
USB_ASSERT(NET_GPD_AT + 2u * NET_SLOTS * sizeof(struct gpd) <= 0x1000u, "the descriptors are before the slots");
#define NET_BUFFER 1536u /* a multiple of a packet, and more than a frame */
USB_ASSERT(NET_BUFFER > NET_FRAME_MAX && NET_BUFFER + 8u <= NET_SLOT_BYTES, "a buffer fits into a slot");

static struct gpd *usb_gpd(uint32_t to_host, uint32_t n) {
    return (struct gpd *)(USB_NET_AT + NET_GPD_AT) + (to_host ? 0 : NET_SLOTS) + n % NET_SLOTS;
}

static void usb_gpd_give(uint32_t to_host, uint32_t n, uint32_t bytes, uint32_t empty_packet) {
    struct gpd *const g = usb_gpd(to_host, n);
    uint32_t flags = GPD_TELL, length = 0;
    if (to_host) {
        length = bytes;
        if (empty_packet) *(usb.new_gpd ? &flags : &length) |= usb.new_gpd ? GPD_ZLP : 1u << 29;
    } else flags |= bytes << (usb.new_gpd ? 12 : 16);
    g->flags = flags;
    g->next = USB_DMA(usb_gpd(to_host, n + 1u));
    g->buffer = USB_DMA(NET_SLOT(USB_NET_AT, to_host, n) + 8u);
    g->length = length;
    __asm__ volatile("dsb sy" ::: "memory");
    g->flags = flags | GPD_OWNED;
}

static void usb_queue_stop(uint32_t csr) {
    if (!(USB_READ(csr) & Q_ACTIVE)) return;
    USB_WRITE(csr, Q_STOP);
    for (uint32_t i = 0; i < 4000u && USB_READ(csr) & Q_ACTIVE; i++) {} /* about 1 ms */
}

/* The controller stops at a descriptor that it does not own */
static void usb_queue_go_on(uint32_t csr) {
    __asm__ volatile("dsb sy" ::: "memory");
    USB_WRITE(csr, Q_RESUME);
    if (!(USB_READ(csr) & Q_ACTIVE)) USB_WRITE(csr, Q_RESUME);
}

static void usb_net_switch(uint32_t on) {
    const uint32_t size = usb_high_speed() ? 512u : 64u, tx = usb_csr(0x80u | NET_EP), rx = usb_csr(NET_EP);
    struct net_area *const net = USB_NET;
    /* First nothing may write to RAM any more */
    usb_queue_stop(TXQCSR + 0x10u * (NET_EP - 1u));
    usb_queue_stop(RXQCSR + 0x10u * (NET_EP - 1u));
    USB_WRITE(tx, (USB_READ(tx) & ~TX_SENTSTALL) | TX_FLUSHFIFO);
    usb_endpoint(0x80u | NET_EP, on, 0, size, 0x800u, 4);
    usb_endpoint(NET_EP, on, 0, size, 0x800u, 4);
    usb.net_on = on;
    usb.notices = on ? 2u : 0;
    usb.receive_too_long = 0;
    net->link = on;
    if (!on) return;
    usb.new_gpd = USB_READ(TRUNK_VERS) >> 16 >= 0x1003u;
    if (usb.new_gpd) USB_WRITE(QFCR, ~0u);
    for (uint32_t i = 0; i < 2u * NET_SLOTS; i++) usb_gpd(1, 0)[i].flags = 0;
    usb.given_out = net->to_host.get = net->to_host.put;
    usb.given_in = net->from_host.put;
    __asm__ volatile("dsb sy" ::: "memory");
    const uint32_t q = 0x10u * (NET_EP - 1u);
    USB_WRITE(TXQCSR + q + 4u, USB_DMA(usb_gpd(1, usb.given_out)));
    USB_WRITE(TXQHI + 4u * (NET_EP - 1u), USB_READ(TXQHI + 4u * (NET_EP - 1u)) & ~15u);
    USB_WRITE(tx, size | DMAREQEN);
    USB_WRITE(QCR1, USB_READ(QCR1) | 1u << NET_EP); /* empty packets where a descriptor says so */
    USB_WRITE(TXQCSR + q, Q_START);
    USB_WRITE(RXQCSR + q + 4u, USB_DMA(usb_gpd(0, usb.given_in)));
    USB_WRITE(RXQHI + 4u * (NET_EP - 1u), USB_READ(RXQHI + 4u * (NET_EP - 1u)) & ~15u);
    USB_WRITE(rx, size | DMAREQEN);
    USB_WRITE(QCR3, (USB_READ(QCR3) & ~(1u << NET_EP)) | 1u << (16u + NET_EP)); /* an empty packet ends a buffer and is no error */
    USB_WRITE(RXQCSR + q, Q_START);
}

static void usb_endpoints(uint32_t on) {
    const uint32_t size = usb_high_speed() ? 512u : 64u;
    usb_endpoint(0x80u | DATA_EP, on, 0, size, 0, 2);
    usb_endpoint(DATA_EP, on, 0, size, 0, 2);
    usb_endpoint(0x80u | NOTICE_EP, on, 1, 16, 0x400u, 1);
    usb_endpoint(0x80u | NET_NOTICE_EP, on, 1, 16, 0x600u, 1);
    usb_net_switch(0);
    usb.configured = on;
}

static void usb_forget(void) { /* after a reset of the bus */
    USB_WRITE(DEVICE_CONF, USB_READ(DEVICE_CONF) & ~(127u << 24)); /* the address only: the speed is being agreed on */
    USB_WRITE(EP0CSR, (USB_READ(EP0CSR) & EP0_KEEP & ~0x3FFu) | 64u);
    usb_endpoints(0);
    usb.state = usb.open = 0;
}

static void usb_fifo_write(uint32_t fifo, const uint8_t *from, uint32_t bytes) {
    for (; bytes >= 4u; bytes -= 4u, from += 4)
        USB_WRITE(fifo, from[0] | (uint32_t)from[1] << 8 | (uint32_t)from[2] << 16 | (uint32_t)from[3] << 24);
    for (; bytes; bytes--) USB_WRITE8(fifo, *from++);
}

static void usb_fifo_read(uint32_t fifo, uint8_t *to, uint32_t bytes, uint32_t room) {
    for (uint32_t i = 0, word = 0; i < bytes; i++, word >>= 8) {
        if (!(i & 3u)) word = USB_READ(fifo);
        if (i < room) to[i] = (uint8_t)word;
    }
}

static void usb_send_control(void) {
    const uint32_t bytes = usb.left < 64u ? usb.left : 64u;
    usb_fifo_write(FIFO0, usb_send, bytes);
    usb_send += bytes;
    usb.left -= bytes;
    uint32_t csr = (USB_READ(EP0CSR) & EP0_KEEP) | EP0_TXPKTRDY;
    if (!usb.left && !(bytes == 64u && usb.zero)) usb.state = 3;
    usb_hand_over(EP0CSR, csr);
    usb_event('T', csr, USB_READ(EP0CSR));
}

/* A string descriptor in UTF-16 */
static const uint8_t *usb_string(uint32_t which, uint32_t *bytes) {
    static uint8_t text[2u + 2u * 40u];
    if (!which) {
        *bytes = sizeof(usb_languages);
        return usb_languages;
    }
    if (which > 4u) return 0;
    uint32_t n = 2;
    for (const char *s = usb_strings[which - 1u]; *s && n < sizeof(text); s++) {
        text[n++] = (uint8_t)*s;
        text[n++] = 0;
    }
    text[0] = (uint8_t)n;
    text[1] = 3;
    *bytes = n;
    return text;
}

static const uint8_t *usb_descriptor(uint32_t type, uint32_t which, uint32_t *bytes) {
    const uint32_t high = usb_high_speed();
    *bytes = USB_CONFIG_BYTES;
    switch (type) {
    case 1: *bytes = sizeof(usb_device); return usb_device;
    case 2: return which ? 0 : high ? usb_config_high : usb_config_full;
    case 3: return usb_string(which, bytes);
    case 6: *bytes = sizeof(usb_qualifier); return usb_qualifier;
    case 7: return which ? 0 : high ? usb_other_full : usb_other_high;
    default: return 0;
    }
}

static void usb_halt(uint32_t endpoint, uint32_t on) {
    const uint32_t csr = usb_csr(endpoint);
    const uint32_t value = USB_READ(csr) & (usb_is_in(endpoint) ? ~TX_SENTSTALL : ~(RX_SENTSTALL | RX_RXPKTRDY));
    if (on) {
        USB_WRITE(csr, value | TX_SENDSTALL); /* the bits are the same for both */
        usb.stalled |= usb_bit(endpoint);
    } else {
        USB_WRITE(csr, (value & ~TX_SENDSTALL) | TX_SENTSTALL);
        USB_WRITE(EP_RST, usb_bit(endpoint));
        USB_WRITE(EP_RST, 0);
        usb.stalled &= ~usb_bit(endpoint);
    }
}

static uint32_t usb_is_endpoint(uint32_t endpoint) {
    const uint32_t number = endpoint & 15u;
    if (!usb.configured || endpoint & ~0x8Fu) return 0;
    if (number == NET_EP) return usb.net_on;
    return number == DATA_EP || (usb_is_in(endpoint) && (number == NOTICE_EP || number == NET_NOTICE_EP));
}

static void usb_setup(uint64_t now) {
    uint8_t s[8];
    usb_fifo_read(FIFO0, s, 8, 8);
    usb_event('S', (uint32_t)s[0] << 24 | (uint32_t)s[1] << 16 | (uint32_t)s[3] << 8 | s[2], (uint32_t)s[7] << 8 | s[6]);
    const uint32_t request = (uint32_t)s[0] << 8 | s[1], value = s[2] | (uint32_t)s[3] << 8, index = s[4] | (uint32_t)s[5] << 8,
                   length = s[6] | (uint32_t)s[7] << 8;
    uint32_t bytes = 0, good = 1;
    const uint8_t *data = 0;
    usb.setups++;
    switch (request) {
    case 0x8000: case 0x8100: /* status */
        usb_reply[0] = request == 0x8000; /* own power */
        usb_reply[1] = 0;
        data = usb_reply;
        bytes = 2;
        break;
    case 0x8200:
        good = !(index & 15u) || usb_is_endpoint(index);
        usb_reply[0] = (index & 15u) && good && (usb.stalled & usb_bit(index));
        usb_reply[1] = 0;
        data = usb_reply;
        bytes = 2;
        break;
    case 0x0201: case 0x0203: /* an endpoint's halt: off, on */
        good = !value && usb_is_endpoint(index);
        if (good) usb_halt(index, request == 0x0203);
        break;
    case 0x0005: /* the hardware uses the new address after this transfer */
        USB_WRITE(DEVICE_CONF, (USB_READ(DEVICE_CONF) & ~(127u << 24)) | (value & 127u) << 24);
        break;
    case 0x8006:
        data = usb_descriptor(value >> 8, value & 255u, &bytes);
        good = data != 0;
        break;
    case 0x8008:
        usb_reply[0] = (uint8_t)usb.configured;
        data = usb_reply;
        bytes = 1;
        break;
    case 0x0009:
        good = value < 2u;
        if (good) usb_endpoints(value);
        break;
    case 0x810A:
        good = usb.configured && index < 4u;
        usb_reply[0] = index == 3u && usb.net_on;
        data = usb_reply;
        bytes = 1;
        break;
    case 0x010B:
        good = usb.configured && index < 4u && value <= (index == 3u);
        if (good && index == 3u) usb_net_switch(value);
        break;
    case 0x2143: /* which frames the computer wants: it gets all */
        good = index == 2u;
        break;
    case 0x2120: /* speed and format of the serial line: kept, without any effect */
        good = length == 7u;
        break;
    case 0xA121:
        for (uint32_t i = 0; i < 7u; i++) usb_reply[i] = usb.line_coding[i];
        data = usb_reply;
        bytes = 7;
        break;
    case 0x2123: /* a break; 0 is its end */
        usb.broken |= value != 0;
        break;
    case 0x2122: /* bit 0, DTR: a program on the computer has the port open */
        if ((value & 1u) && !usb.open) usb.open_since = now;
        usb.open = value & 1u;
        break;
    default:
        good = 0;
    }
    const uint32_t csr = USB_READ(EP0CSR) & EP0_KEEP;
    if (!good || (length && !(s[0] >> 7) && request != 0x2120)) {
        usb_hand_over(EP0CSR, csr | EP0_SENDSTALL | (length ? 0 : EP0_SETUPPKTRDY));
        usb.state = 0;
    } else if (!length) {
        usb_hand_over(EP0CSR, csr | EP0_SETUPPKTRDY | EP0_DATAEND);
    } else if (s[0] >> 7) {
        usb_send = data;
        usb.zero = bytes < length;
        usb.left = bytes < length ? bytes : length;
        usb_hand_over(EP0CSR, csr | EP0_SETUPPKTRDY | EP0_DPHTX);
        usb.state = 1;
        usb_send_control();
    } else {
        usb_hand_over(EP0CSR, (csr | EP0_SETUPPKTRDY) & ~EP0_DPHTX);
        usb.state = 2;
    }
}

static void usb_control(uint64_t now) {
    const uint32_t happened = USB_READ(EPISR);
    USB_WRITE(EPISR, happened);
    /* SETUPEND says that the computer has ended a transfer early, but it can come after the next SETUP. So it is only counted:
     * a new SETUP ends whatever was there before. */
    if (happened & SETUPEND) usb.ends++, usb.ends_in_transfer += usb.state != 0;
    const uint32_t csr = USB_READ(EP0CSR);
    if (happened & (1u | SETUPEND)) usb_event('E', happened, csr);
    if ((csr & EP0_SETUPPKTRDY) && !(csr & EP0_SENTSTALL)) {
        usb.overtaken += usb.state != 0;
        usb.state = 0;
        usb_setup(now);
    } else if (csr & EP0_SENTSTALL) {
        usb_hand_over(EP0CSR, (csr & EP0_KEEP & ~EP0_SENDSTALL) | EP0_SENTSTALL);
        usb.state = 0;
    } else if (usb.state == 1) {
        if (!(csr & (EP0_FIFOFULL | EP0_TXPKTRDY))) usb_send_control();
    } else if (usb.state == 3) { /* the last packet has gone */
        /* TXPKTRDY reads 0 at once. DATAEND with the packet still in the FIFO would lose it. */
        if (csr & (EP0_TXPKTRDY | EP0_FIFOFULL)) return;
        usb_event('D', csr, 0);
        usb_hand_over(EP0CSR, (csr & EP0_KEEP) | EP0_DATAEND);
        usb.state = 0;
    } else if (usb.state == 2) {
        if (!(csr & EP0_RXPKTRDY)) return;
        uint8_t coding[8] = {0};
        usb_fifo_read(FIFO0, coding, USB_READ(RXCOUNT0) & 0x3FFu, 7);
        for (uint32_t i = 0; i < 7u; i++) usb.line_coding[i] = coding[i];
        usb_hand_over(EP0CSR, (csr & EP0_KEEP) | EP0_RXPKTRDY | EP0_DATAEND);
        usb.state = 0;
    }
}

/* A program that has just opened the port may not have switched the echo off yet, and would send our own output back to
 * the shell as commands. So nothing goes out in the first moments, and what comes in is dropped. */
static uint32_t usb_ready(uint64_t now, uint64_t hz) {
    return usb.configured && usb.open && now - usb.open_since > hz / 2u;
}

static void usb_data(uint64_t now, uint64_t hz) {
    const uint32_t size = usb_high_speed() ? 512u : 64u, ready = usb_ready(now, hz);
    static uint8_t packet[512];
    if (!usb.configured) return;
    const uint32_t in = usb.in_to;
    if (IN_ROOM - (in - usb.in_from) >= sizeof(packet)) {
        const uint32_t csr = USB_READ(RXCSR0);
        if (csr & RX_RXPKTRDY) {
            uint32_t bytes = USB_READ(RXCSR0 + 0xCu) >> 16;
            usb_fifo_read(FIFO0 + 0x10u * DATA_EP, packet, bytes, sizeof(packet));
            usb_hand_over(RXCSR0, (csr & ~RX_SENTSTALL) | RX_RXPKTRDY);
            if (!ready) bytes = 0;
            if (bytes > sizeof(packet)) bytes = sizeof(packet);
            for (uint32_t i = 0; i < bytes; i++) usb.in[(in + i) % IN_ROOM] = packet[i];
            USB_BARRIER();
            usb.in_to = in + bytes;
        }
    }
    if (!ready || (usb.stalled & usb_bit(0x80u | DATA_EP))) return;
    const uint32_t to = usb.out_to;
    uint32_t from = usb.out_from;
    if (from == to) return;
    const uint32_t csr = USB_READ(TXCSR0);
    if (csr & (TX_FIFOFULL | TX_TXPKTRDY)) return;
    if (to - from >= OUT_ROOM) from = to - (OUT_ROOM - 1u);
    /* One byte less than a full packet, so that no empty one has to follow */
    uint32_t bytes = 0;
    while (bytes < size - 1u && from != to) packet[bytes++] = usb.out[from++ % OUT_ROOM];
    usb_fifo_write(FIFO0 + 0x10u * DATA_EP, packet, bytes);
    usb_hand_over(TXCSR0, (csr & ~TX_SENTSTALL) | TX_TXPKTRDY);
    usb.out_from = from;
    USB_BARRIER(); /* before out_to is read again, so that either this side sees a new byte or usb_putc() that this one is asleep */
}

static void usb_notice(void) {
    static const uint8_t text[2][16] = {{0xA1, 0x2A, 0, 0, 2, 0, 8, 0, 0, 0x84, 0xD7, 0x17, 0, 0x84, 0xD7, 0x17}, /* 400 Mbit/s */
                                        {0xA1, 0x00, 1, 0, 2, 0, 0, 0}};                                    /* connected */
    const uint32_t csr = USB_READ(usb_csr(0x80u | NET_NOTICE_EP));
    if (csr & (TX_FIFOFULL | TX_TXPKTRDY)) return;
    usb.notices--;
    usb_fifo_write(FIFO0 + 0x10u * NET_NOTICE_EP, text[usb.notices], usb.notices ? 8u : 16u);
    usb_hand_over(usb_csr(0x80u | NET_NOTICE_EP), (csr & ~TX_SENTSTALL) | TX_TXPKTRDY);
}

/* Hands slots to the controller and takes back what it is done with. It never waits. The rings are Device memory, so words only. */
static void usb_net(void) {
    struct net_area *const net = USB_NET;
    const uint32_t q = 0x10u * (NET_EP - 1u);
    if (!usb.net_on) {
        net->to_host.get = net->to_host.put; /* no cable: frames are lost */
        return;
    }
    if (usb.notices) usb_notice();

    uint32_t get = net->to_host.get, given = usb.given_out;
    while (get != given && !(usb_gpd(1, get)->flags & GPD_OWNED)) get++, usb.frames_out++;
    if (get != net->to_host.get) net->to_host.get = get;
    const uint32_t size = usb_high_speed() ? 512u : 64u, put = net->to_host.put;
    for (; given != put && given - get < NET_SLOTS; given++) {
        uint32_t bytes = *(volatile uint32_t *)NET_SLOT(USB_NET_AT, 1, given);
        if (bytes < 14u || bytes > NET_FRAME_MAX) bytes = 14u, net->to_host.dropped++; /* the driver never does this */
        usb_gpd_give(1, given, bytes, !(bytes % size));
    }
    if (given != usb.given_out) usb.given_out = given, usb_queue_go_on(TXQCSR + q);

    uint32_t in = net->from_host.put;
    for (; in != usb.given_in; in++) {
        const struct gpd *const g = usb_gpd(0, in);
        if (g->flags & GPD_OWNED) break;
        uint32_t bytes = g->length & (usb.new_gpd ? 0xFFFFFu : 0xFFFFu);
        /* A full buffer is a piece of something too long, and so is what comes next */
        const uint32_t full = bytes >= NET_BUFFER;
        if (full || usb.receive_too_long || bytes < 14u || bytes > NET_FRAME_MAX) {
            if (!full) net->from_host.dropped++;
            bytes = 0; /* the driver leaves it out */
        } else usb.frames_in++;
        usb.receive_too_long = full;
        *(volatile uint32_t *)NET_SLOT(USB_NET_AT, 0, in) = bytes;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    if (in != net->from_host.put) net->from_host.put = in;
    const uint32_t from = usb.given_in, end = net->from_host.get + NET_SLOTS;
    for (; usb.given_in != end; usb.given_in++) usb_gpd_give(0, usb.given_in, NET_BUFFER, 0);
    if (usb.given_in != from) usb_queue_go_on(RXQCSR + q);
}

/* Off the bus, with the controller's device part as after a reset. usb_poll() connects it again, after a time in which
 * the computer notices. */
static void usb_start(uint64_t now, uint64_t hz) {
    USB_WRITE(POWER, USB_READ(POWER) & ~(SOFT_CONN | SUSPENDM));
    USB_WRITE(LV1IECR, ~0u);
    USB_WRITE(EPIECR, ~0u);
    usb.connect_at = now + hz / 2u;
    usb.connected = 0;
    usb.line_coding[1] = 0xC2; /* 115200, 8 bits */
    usb.line_coding[2] = 1;
    usb.line_coding[6] = 8;
}

static void usb_connect(uint64_t now, uint64_t hz) {
    usb.connected = 1;
    USB_WRITE(DEV_RST, USB_READ(DEV_RST) | 1u);
    for (uint64_t end = now + hz / 100000u; USB_NOW() < end;) {}
    USB_WRITE(DEV_RST, USB_READ(DEV_RST) & ~1u);
    USB_WRITE(PW_CTRL2, USB_READ(PW_CTRL2) & ~1u);
    USB_WRITE(U2_CTRL, USB_READ(U2_CTRL) & ~3u);
    for (uint64_t end = now + hz / 1000u; USB_NOW() < end;) {}
    USB_WRITE(LV1IECR, ~0u);
    USB_WRITE(EPIECR, ~0u);
    USB_WRITE(EPISR, ~0u);
    USB_WRITE(COMMON_INTR, ~0u);
    USB_WRITE(LINK_INTR, ~0u);
    USB_WRITE(USB3_CONFIG, USB_READ(USB3_CONFIG) & ~1u); /* USB 2 only */
    USB_WRITE(LINK_RESET_INFO, USB_READ(LINK_RESET_INFO) & ~(15u << 16));
    USB_WRITE(LPM_PARAMETER, 0xAu << 12 | 4u << 8 | 0xFu << 4);
    usb_forget();
    USB_WRITE(POWER, USB_READ(POWER) | 1u << 14 | 1u << 13 | HS_ENABLE | SOFT_CONN | SUSPENDM);
}

/* To be called often. A few rounds, as one control transfer takes several */
static void usb_poll(uint64_t now, uint64_t hz) {
    if (!usb.connected) {
        if (now >= usb.connect_at) usb_connect(now, hz);
        return;
    }
    const uint32_t happened = USB_READ(COMMON_INTR);
    if (happened) USB_WRITE(COMMON_INTR, happened);
    if (happened & BUS_RESET) {
        usb.resets++;
        usb_event('R', happened, USB_READ(DEVICE_CONF));
        usb_forget();
    }
#ifdef USB_CYCLES /* a test: off the bus and on again, that many times */
    static uint32_t cycles;
    static uint64_t on_since;
    if (!usb.net_on || usb.notices) on_since = now;
    else if (cycles < USB_CYCLES && now - on_since > hz / 5u) {
        cycles++;
        usb_forget();
        usb_start(now, hz);
        return;
    }
#endif
#ifdef USB_TRACE
    usb_trace_check(now, hz);
#endif
    const uint32_t setups = usb.setups;
    usb_control(now);
    for (uint64_t end = now + hz / 500u; (usb.state || usb.setups != setups) && USB_NOW() < end;) usb_control(now);
    if (usb.owner == USB_DRIVER) USB_WRITE(QISR0, USB_READ(QISR0)); /* else macOS waits for this one, and clears it */
    usb_data(now, hz);
    usb_net();
}

/* ---- Changing hands ---- */

/* For the one that wants the port: 1 if it has it now. Not while a control transfer is under way, as half of that is not in the state. What the
 * queues and the console are doing goes on. Nothing on the bus shows that something has changed */
static uint32_t usb_take(uint32_t who) {
    if (usb.owner == who) return 1;
    if (!usb.connected || usb.state || (USB_READ(EP0CSR) & (EP0_SETUPPKTRDY | EP0_SENTSTALL))) return 0;
    USB_WRITE(LV1IECR, ~0u);
    USB_BARRIER();
    usb.owner = who;
    USB_BARRIER();
    return 1;
}

/* Around all that macOS's driver does with the port. 0: the port is not its own any more, so it may not go in */
__attribute__((unused)) static uint32_t usb_enter(uint32_t which) { /* unused in the stub */
    usb.inside[which] = 1;
    USB_BARRIER();
    if (usb.owner == USB_DRIVER) return 1;
    usb.inside[which] = 0;
    return 0;
}
__attribute__((unused)) static void usb_leave(uint32_t which) {
    USB_BARRIER();
    usb.inside[which] = 0;
}

/* Without asking, because the owner is dead or macOS panics. In a panic the other cores may still run, and one may be inside. It sees the new
 * owner before it goes in again. The wait has an end, as the one inside may be the core that waits here, or never come out. The computer
 * repeats a control transfer that has got no end */
static void usb_seize(uint32_t who, uint64_t hz) {
    usb.owner = who;
    USB_BARRIER();
    for (uint64_t end = USB_NOW() + hz / 200u; (usb.inside[0] | usb.inside[1]) && USB_NOW() < end;) {}
    USB_WRITE(LV1IECR, ~0u);
    USB_WRITE(EPIECR, ~0u);
    usb.state = 0;
    USB_BARRIER();
}

/* The console's side, always the stub's. 1: the owner of the port has to be told, as it may be asleep */
static uint32_t usb_putc(char c) {
    const uint32_t to = usb.out_to;
    usb.out[to % OUT_ROOM] = (uint8_t)c;
    USB_BARRIER();
    usb.out_to = to + 1u;
    USB_BARRIER();
    return usb.out_from == to;
}

static uint32_t usb_has_input(void) {
    return usb.in_from != usb.in_to;
}

static uint8_t usb_getc(uint32_t *tell) {
    const uint32_t from = usb.in_from;
    *tell = 0;
    if (from == usb.in_to) return 0;
    const uint8_t c = usb.in[from % IN_ROOM];
    *tell = IN_ROOM - (usb.in_to - from) < 512u;
    USB_BARRIER();
    usb.in_from = from + 1u;
    return c;
}
#endif
