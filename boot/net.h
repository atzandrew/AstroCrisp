/* Ethernet frames between macOS's driver (macos/kext/astro_net.cpp) and the EL2 stub, in a piece of RAM that macOS does
 * not manage. Both sides map it as Device memory, so there is nothing to clean in a cache: aligned accesses only.
 *
 * Two rings. `put` and `get` count frames and never wrap at the ring's size. Only one side writes each. */
#ifndef ASTRO_NET_H
#define ASTRO_NET_H
#include <stdint.h>

#define NET_SLOTS 64u
#define NET_SLOT_BYTES 2048u
#define NET_FRAME_MAX 1514u
#define NET_MAGIC 0x54454E41u /* "ANET": the stub has it */
#define NET_GPD_AT 0x400u /* the USB controller's descriptors for the slots: only the stub uses them */
#define NET_USB_AT (0x1000u + 2u * NET_SLOTS * NET_SLOT_BYTES) /* usb.h's state, so that the USB port can change hands */
#define NET_BYTES (NET_USB_AT + 0x5000u)

struct net_ring {
    volatile uint32_t put, get, dropped, reserved[13];
};
struct net_area {
    volatile uint32_t magic, link, reserved[14]; /* link: the computer uses the network function */
    struct net_ring to_host, from_host;
};
/* A slot: the length, 4 unused bytes, the frame */
#define NET_SLOT(area, to_host, n) \
    ((area) + 0x1000u + ((to_host) ? 0u : NET_SLOTS * NET_SLOT_BYTES) + ((n) % NET_SLOTS) * NET_SLOT_BYTES)

/* hvc #0xA4: moves frames, if there are any. The driver calls it after it has put one, and once per millisecond. */
#define NET_POLL 0xA4

/* hvc #0xA8, for the driver in macOS that has the USB port itself (kext/astro_usb.hpp). x0 is what it wants, and the answer:
 * TAKE: 1, the port is the driver's from now on. 0: not now, ask again. GIVE: the stub has it again. */
#define USB_CALL 0xA8
#define USB_TAKE 1
#define USB_GIVE 2
#endif
