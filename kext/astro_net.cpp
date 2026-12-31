// SPDX-License-Identifier: MIT
/* en0: an Ethernet cable between macOS and the computer at the other end of the USB cable. The USB controller is astro_usb.cpp's, or with
 * astro_usb=0 the EL2 stub's (boot/usb.h). This side only puts frames into the rings of boot/net.h and takes them out.
 *
 * What an interface needs is after Malum's rk3588_gmac.cpp, and rk3588_eth_registry.cpp is used as it is. */
#include "astro_net.hpp"
#include "astro_usb.hpp"
#include "astro_addresses.h" /* made by build.py */
#include "../boot/net.h"
#include "eth_rp1_macb.hpp"
#include "irq_kernel.hpp"
#include "netdisk.hpp"
#include "rk3588_eth.hpp"

using namespace malum;
using namespace malum::rk3588_eth;

namespace astro {
namespace {

constexpr uint32_t kHeader = 14u, kRoom = 2048u, kMbitPerSecond = 100u;
constexpr errno_t kErrorInvalid = 22;
constexpr uint8_t kMac[6] = {0x02, 0x41, 0x43, 0x00, 0x00, 0x02};
static_assert(kRoom >= NET_FRAME_MAX + 2u + 8u);

constexpr uint32_t kCached = 0x2u, kReadOnly = 1u; /* VM_WIMG_COPYBACK, VM_PROT_READ */

uintptr_t g_area = 0u; /* Device memory: aligned accesses only */
/* The same RAM, cached and only for reading: for the frames that arrive. In Device memory the core waits for each 8 bytes before it asks for the next */
uintptr_t g_frames = 0u;
IOLock *g_lock = nullptr;
ifnet_t g_ifp = nullptr;
bool g_attached = false, g_up = false;
uint8_t g_out[kRoom] __attribute__((aligned(8))); /* with the lock */

net_area *area() noexcept {
    return reinterpret_cast<net_area *>(g_area);
}

void poll_stub() noexcept {
    __asm__ volatile("dsb sy\n\thvc %0\n\tdsb sy" ::"i"(NET_POLL) : "x0", "memory");
}

/* With the lock: whoever has the USB port looks at the rings now */
void kick() noexcept {
    if (usb_port::ours()) usb_port::frames();
    else poll_stub();
}

/* With the lock. g_out has the frame; it goes at the next poll. */
void put(size_t length) noexcept {
    net_ring &ring = area()->to_host;
    const uintptr_t slot = NET_SLOT(g_area, 1, ring.put);
    const auto *from = reinterpret_cast<const uint64_t *>(g_out);
    for (size_t at = 0; at < length; at += 8u)
        *reinterpret_cast<volatile uint64_t *>(slot + 8u + at) = from[at / 8u];
    *reinterpret_cast<volatile uint32_t *>(slot) = static_cast<uint32_t>(length);
    __asm__ volatile("dsb sy" ::: "memory");
    ring.put = ring.put + 1u;
}

bool room() noexcept {
    net_ring &ring = area()->to_host;
    if (ring.put - ring.get >= NET_SLOTS) kick();
    return ring.put - ring.get < NET_SLOTS;
}

/* macOS keeps what is to go out in a queue of its own, and start() takes from it what the ring has room for. If the ring is full, the rest stays
 * there, and the senders notice; the worker says when to go on. The startup disk's requests are not in that queue, so they have slots left */
constexpr uint32_t kForMacos = NET_SLOTS - 8u, kGoOnAt = NET_SLOTS / 2u;
bool g_stalled = false; /* with the lock */

uint32_t waiting() noexcept {
    net_ring &ring = area()->to_host;
    return ring.put - ring.get;
}

/* struct ifnet_init_eparams of XNU's net/kpi_interface.h, version 2 */
struct Extended {
    uint32_t version, bytes, flags, reserved0;
    const void *uniqueid;
    uint32_t uniqueid_len;
    const char *name;
    uint32_t unit;
    ifnet_family_t family;
    uint32_t type, queue_most;
    void *output, *pre_enqueue;
    void (*start)(ifnet_t);
    uint64_t scheduling[17]; /* and more of the kind: zeros for what macOS usually does */
    decltype(ifnet_init_params::demux) demux;
    decltype(ifnet_init_params::add_proto) add_proto;
    decltype(ifnet_init_params::del_proto) del_proto;
    decltype(ifnet_init_params::check_multi) check_multi;
    decltype(ifnet_init_params::framer) framer;
    void *softc;
    decltype(ifnet_init_params::ioctl) ioctl;
    void *set_bpf_tap, *detach, *event;
    const void *broadcast_addr;
    uint32_t broadcast_len, reserved1[9];
};
static_assert(sizeof(Extended) == 0x158u && offsetof(Extended, name) == 32u && offsetof(Extended, start) == 72u && offsetof(Extended, demux) == 216u &&
              offsetof(Extended, ioctl) == 264u && offsetof(Extended, broadcast_addr) == 296u);
constexpr uint32_t kNoNexus = 1u << 2; /* IFNET_INIT_NX_NOAUTO, as ifnet_allocate() has it */
const auto ifnet_allocate_extended = reinterpret_cast<errno_t (*)(const Extended *, ifnet_t *)>(ASTRO_IFNET_ALLOCATE_EXTENDED);
const auto ifnet_dequeue = reinterpret_cast<errno_t (*)(ifnet_t, mbuf_t *)>(ASTRO_IFNET_DEQUEUE);
const auto ifnet_start = reinterpret_cast<void (*)(ifnet_t)>(ASTRO_IFNET_START);

void tell_when_sent() noexcept;

/* From macOS's thread for this interface */
void start(ifnet_t ifp) noexcept {
    uint32_t frames = 0u, bytes = 0u, errors = 0u;
    kpi_IOLockLock(g_lock);
    while (g_up) {
        if (waiting() >= kForMacos) kick();
        if (waiting() >= kForMacos) {
            g_stalled = true;
            tell_when_sent();
            break;
        }
        mbuf_t m = nullptr;
        if (ifnet_dequeue(ifp, &m) != 0 || !m) break;
        const size_t length = kpi_mbuf_pkthdr_len(m);
        if (length < kHeader || length > NET_FRAME_MAX || kpi_mbuf_copydata(m, 0u, length, g_out) != 0) {
            ++errors;
        } else {
            kpi_bpf_tap_out(ifp, kDltEn10mb, m, nullptr, 0u);
            put(length);
            ++frames, bytes += static_cast<uint32_t>(length);
        }
        kpi_mbuf_freem(m);
    }
    if (frames) kick();
    kpi_IOLockUnlock(g_lock);
    if (frames || errors) kpi_ifnet_stat_increment_out(ifp, frames, bytes, errors);
}

/* Only the worker calls this. Whether there was something. The network disk gets its frames also while macOS has en0 down. */
bool receive() noexcept {
    const bool up = __atomic_load_n(&g_up, __ATOMIC_ACQUIRE);
    bool any = false;
    net_ring &ring = area()->from_host;
    mbuf_t head = nullptr, tail = nullptr;
    ifnet_stat_increment_param stats{};
    for (uint32_t n = 0; n < NET_SLOTS && ring.get != ring.put; ++n) {
        __asm__ volatile("dsb sy" ::: "memory");
        const uint32_t length = *reinterpret_cast<volatile uint32_t *>(NET_SLOT(g_area, 0, ring.get));
        auto *const frame = reinterpret_cast<uint8_t *>(NET_SLOT(g_frames, 0, ring.get) + 8u);
        mbuf_t m = nullptr;
        unsigned int chunks = 1u;
        const bool good = length >= kHeader && length <= NET_FRAME_MAX;
        any = true;
        if (good) cpu_cache_clean_inv(frame, length); /* the controller has written past the cache. Nothing in it is ever changed, so this only drops it */
        if (!good) {
            ++stats.errors_in;
        } else if (netdisk::receive(frame, length)) {
            usb_port::disk_answered();
        } else if (!up) {
            /* not for macOS */
        } else if (kpi_mbuf_allocpacket(kMbufDontWait, kRoom, &chunks, &m) != 0 || !m) {
            ++stats.dropped;
        } else {
            /* 2 bytes in, so that the IP header behind the 14 bytes is at a multiple of 4 */
            auto *data = static_cast<uint8_t *>(kpi_mbuf_data(m)) + 2u;
            kpi_memcpy(data, frame, length);
            kpi_mbuf_pkthdr_setheader(m, data);
            kpi_mbuf_setdata(m, data + kHeader, length - kHeader);
            kpi_mbuf_pkthdr_setlen(m, length - kHeader);
            kpi_mbuf_pkthdr_setrcvif(m, g_ifp);
            kpi_mbuf_setnextpkt(m, nullptr);
            kpi_bpf_tap_in(g_ifp, kDltEn10mb, m, data, kHeader);
            if (tail)
                kpi_mbuf_setnextpkt(tail, m);
            else
                head = m;
            tail = m;
            ++stats.packets_in;
            stats.bytes_in += length;
        }
        __asm__ volatile("dmb ld" ::: "memory"); /* the slot is the controller's again only when all of it has been read */
        ring.get = ring.get + 1u;
    }
    if (head)
        kpi_ifnet_input_extended(g_ifp, head, tail, &stats);
    else if (stats.errors_in || stats.dropped)
        kpi_ifnet_stat_increment(g_ifp, &stats);
    return any;
}

errno_t ioctl(ifnet_t ifp, unsigned long command, void *data) noexcept {
    switch (command) {
    case kSiocSifFlags: {
        const bool up = (kpi_ifnet_flags(ifp) & kIffUp) != 0u;
        __atomic_store_n(&g_up, up, __ATOMIC_RELEASE);
        kpi_ifnet_set_flags(ifp, up ? kIffRunning : 0u, kIffRunning);
        if (up) ifnet_start(ifp);
        return 0;
    }
    case kSiocAddMulti:
    case kSiocDelMulti:
        return 0; /* everything arrives, macOS sorts it */
    case kSiocSifMtu: {
        if (!data) return kErrorInvalid;
        const int mtu = static_cast<const IfReqMtu *>(data)->ifr_mtu;
        if (mtu < 68 || mtu > 1500) return kErrorInvalid;
        return kpi_ifnet_set_mtu(ifp, static_cast<uint32_t>(mtu));
    }
    case kSiocSifMedia:
        return set_media(data);
    case kSiocGifMedia:
    case kSiocGifXMedia:
    case kSiocGifMedia64:
    case kSiocGifMedia32:
    case kSiocGifXMedia32:
    case kSiocGifXMedia64:
        return fill_media(command, data, area()->link != 0u, kMbitPerSecond, true, false);
    default:
        return kpi_ether_ioctl(ifp, static_cast<uint32_t>(command), data);
    }
}

/* The controller's interrupt while the EL2 stub has the port. The stub does the work on its registers (boot/usb.h); what is here only says when there is some. The names of
 * these registers in Linux's mtu3 driver: LV1IESR, LV1IECR, EPIESR, QISAR0, QIESR0, COMMON_USB_INTR_ENABLE */
constexpr uint32_t kTell = 0x008u, kSilence = 0x00cu, kEndpointTell = 0x088u, kQueueDone = 0x700u, kQueueTell = 0x708u, kQueueSilence = 0x70cu, kBusTell = 0x2418u;
constexpr uint32_t kEndpoints = 1u << 0, kQueues = 1u << 1, kBus = 1u << 4;                /* the three sources of interrupts */
constexpr uint32_t kControl = 1u << 0 | 1u << 16, kConsole = 1u << (16u + 1u), kFrames = 1u << (16u + 3u); /* DATA_EP and NET_EP, what they receive */
constexpr uint32_t kSent = 1u << 3; /* NET_EP: a frame has gone out */
constexpr uint32_t kReset = 1u << 2, kLongUs = 1000000u, kTryEvery = 100u, kTryFor = 20000u;
uintptr_t g_usb = 0u;
DeviceInterrupt g_wake;
bool g_listens = false; /* with the lock */

volatile uint32_t &usb(uint32_t at) noexcept {
    return *reinterpret_cast<volatile uint32_t *>(g_usb + at);
}

void on_usb(OSObject *, void *, IOService *, int) {
    usb(kSilence) = ~0u; /* until the worker has looked */
    __asm__ volatile("dsb sy" ::: "memory");
    g_wake.signal();
}

/* Everything again each time: the stub switches all of it off when it connects to the bus */
void listen() noexcept {
    usb(kEndpointTell) = kControl | kConsole;
    kpi_IOLockLock(g_lock);
    g_listens = true;
    usb(g_stalled ? kQueueTell : kQueueSilence) = kSent;
    kpi_IOLockUnlock(g_lock);
    usb(kQueueTell) = kFrames;
    usb(kBusTell) = kReset;
    usb(kTell) = kEndpoints | kQueues | kBus;
    __asm__ volatile("dsb sy" ::: "memory");
}

/* With the lock, for start(). astro_usb.cpp always hears of it */
void tell_when_sent() noexcept {
    if (g_listens && !usb_port::ours()) usb(kQueueTell) = kSent;
}

bool take_usb() noexcept {
    if (!g_usb) g_usb = kpi_ml_io_map(0x11201000u, 0x3000u);
    return g_usb && g_wake.enable() && take_interrupt("/arm-io/usb-device", 0, on_usb, nullptr);
}

/* struct kev_msg of <sys/kern_event.h> for a link that has come up or gone */
void report_link(bool up) noexcept {
    struct {
        uint32_t total_size, vendor_code, kev_class, kev_subclass, id, event_code;
        uint32_t if_family, if_unit;
        char if_name[16];
    } event{};
    event.total_size = sizeof(event);
    event.vendor_code = 1u; /* Apple */
    event.kev_class = 1u;   /* network */
    event.kev_subclass = 2u; /* data link */
    event.event_code = up ? 13u : 12u;
    event.if_family = kIfnetFamilyEther;
    event.if_name[0] = 'e';
    event.if_name[1] = 'n';
    kpi_ifnet_set_baudrate(g_ifp, up ? kMbitPerSecond * 1000000ull : 0u);
    kpi_ifnet_event(g_ifp, &event);
    update_registry_link(up, up ? kMbitPerSecond : 0u);
}

/* The RAM disk has no ifconfig. So `astro_ip=1` in the boot arguments gives en0 the address 10.73.0.2/24. With a whole
 * macOS, configd asks the computer for one instead. */
void set_address() noexcept {
    struct Address {
        uint8_t length, family;
        uint16_t port;
        uint8_t ip[4], zero[8];
    };
    struct {
        char name[16];
        Address own, broadcast, mask;
    } alias{{'e', 'n', '0'}, {16u, 2u, 0u, {10, 73, 0, 2}, {}}, {16u, 2u, 0u, {10, 73, 0, 255}, {}}, {16u, 2u, 0u, {255, 255, 255, 0}, {}}};
    static_assert(sizeof(alias) == 64u);
    struct {
        char name[16];
        int16_t flags;
        uint8_t rest[14];
    } request{{'e', 'n', '0'}, kIffUp, {}};
    static_assert(sizeof(request) == 32u);
    void *socket = nullptr;
    const auto sock_socket = reinterpret_cast<errno_t (*)(int, int, int, void *, void *, void **)>(ASTRO_SOCK_SOCKET);
    const auto sock_ioctl = reinterpret_cast<errno_t (*)(void *, unsigned long, void *)>(ASTRO_SOCK_IOCTL);
    const auto sock_close = reinterpret_cast<void (*)(void *)>(ASTRO_SOCK_CLOSE);
    if (const errno_t error = sock_socket(2, 2, 0, nullptr, nullptr, &socket)) {
        klog("[ASTRO-NET] no socket: %d\n", error);
        return;
    }
    const errno_t added = sock_ioctl(socket, 0x8040691AUL /* SIOCAIFADDR */, &alias);
    const errno_t up = sock_ioctl(socket, kSiocSifFlags, &request);
    sock_close(socket);
    klog("[ASTRO-NET] en0 has 10.73.0.2/24: %d %d\n", added, up);
}

void worker(void *) {
    while (!__atomic_load_n(&g_attached, __ATOMIC_ACQUIRE))
        kpi_IOSleep(1u);
    int enable = 0;
    if (kpi_PE_parse_boot_argn("astro_ip", &enable, sizeof(enable)) && enable == 1) set_address();
    if (const int error = make_current_thread_realtime(1000u, 500u)) klog("[ASTRO-NET] not real-time: %d\n", error);
    bool link = false, interrupts = false;
    const bool wanted = usb_port::wanted(); /* astro_usb.cpp takes the port and its interrupt, and nothing here does */
    bool ready = false, had = false, over = false;
    /* The interrupt controller's driver may start after this one. Until then, and in QEMU, which has no such USB controller, it looks once per ms */
    for (uint32_t looks = 0u;; ++looks) {
        if (wanted && !ready && looks < kTryFor && !(looks % kTryEvery)) ready = usb_port::prepare(g_area);
        if (wanted && !ready && looks == kTryFor) klog("[ASTRO-USB] no interrupt: the EL2 stub keeps the USB port\n");
        if (!wanted && !interrupts && looks < kTryFor && !(looks % kTryEvery) && (interrupts = take_usb())) klog("[ASTRO-NET] sleeps until the USB controller has something\n");
        const uint32_t ticket = ready ? usb_port::ticket() : g_wake.ticket();
        bool more = false;
        if (interrupts) usb(kQueueDone) = usb(kQueueDone); /* before the look: what comes later interrupts again */
        kpi_IOLockLock(g_lock);
        if (ready && !had && usb_port::take()) {
            had = true;
            klog("[ASTRO-USB] macOS has the USB port, by interrupt\n");
        }
        const bool ours = usb_port::ours();
        if (ours) more = usb_port::pass();
        else poll_stub();
        const bool go_on = g_stalled && waiting() <= kGoOnAt;
        if (go_on) g_stalled = false;
        kpi_IOLockUnlock(g_lock);
        if (go_on) ifnet_start(g_ifp);
        if (had && !ours && !over) {
            over = true; /* the stub does not take it back without a reason, so it keeps it */
            klog("[ASTRO-USB] the EL2 stub has the USB port again\n");
        }
        if (ours) usb_port::look();
        const bool now = area()->link != 0u;
        if (now != link) report_link(link = now);
        if (receive()) continue; /* the next look gives the slots back */
        if (ours) {
            if (!more) usb_port::sleep(ticket);
            continue;
        }
        if (!interrupts) {
            kpi_IOSleep(1u);
            continue;
        }
        listen();
        (void)g_wake.sleep(ticket, kLongUs);
    }
}

/* As Malum's attach_en0(), but with a queue */
bool attach() noexcept {
    static constexpr char kId[] = "astrocrisp-usb-en0";
    static constexpr uint8_t kEverybody[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    Extended about{};
    about.version = 2u, about.bytes = sizeof(about), about.flags = kNoNexus;
    about.uniqueid = kId, about.uniqueid_len = sizeof(kId) - 1u;
    about.name = "en", about.family = kIfnetFamilyEther, about.type = kIftEther;
    about.start = start;
    about.demux = kpi_ether_demux, about.add_proto = kpi_ether_add_proto, about.del_proto = kpi_ether_del_proto;
    about.check_multi = kpi_ether_check_multi, about.framer = kpi_ether_frameout, about.ioctl = ioctl;
    about.broadcast_addr = kEverybody, about.broadcast_len = sizeof(kEverybody);
    if (const errno_t error = ifnet_allocate_extended(&about, &g_ifp); error || !g_ifp) {
        klog("[ASTRO-NET] macOS makes no en0: %d\n", error);
        return false;
    }
    kpi_ifnet_set_mtu(g_ifp, 1500u);
    kpi_ifnet_set_addrlen(g_ifp, sizeof(kMac));
    kpi_ifnet_set_hdrlen(g_ifp, kHeader);
    kpi_ifnet_set_baudrate(g_ifp, kMbitPerSecond * 1000000ull);
    kpi_ifnet_set_flags(g_ifp, kIffBroadcast | kIffSimplex | kIffMulticast | kIffRunning, 0xffffu);
    kpi_ifnet_set_offload(g_ifp, 0u);
    sockaddr_dl address{};
    address.sdl_len = sizeof(address), address.sdl_family = kAfLink, address.sdl_type = kIftEther, address.sdl_alen = sizeof(kMac);
    kpi_memcpy(address.sdl_data, kMac, sizeof(kMac));
    if (const errno_t error = kpi_ifnet_attach(g_ifp, &address)) {
        klog("[ASTRO-NET] macOS does not take en0: %d\n", error);
        kpi_ifnet_release(g_ifp);
        g_ifp = nullptr;
        return false;
    }
    kpi_bpfattach(g_ifp, kDltEn10mb, kHeader);
    return true;
}

} // namespace

bool start_network() noexcept {
    static_assert(NET_BYTES <= ASTRO_NET_BYTES);
    const auto off = [](const char *why) noexcept {
        klog("[ASTRO-NET] no network: %s\n", why);
        return false;
    };
    g_area = kpi_ml_io_map(ASTRO_NET_PA, ASTRO_NET_BYTES);
    if (!g_area) return off("cannot map the rings");
    if (area()->magic != NET_MAGIC) return off("the EL2 stub has none");
    g_frames = kpi_io_map(ASTRO_NET_PA, ASTRO_NET_BYTES, kCached, kReadOnly, 0u);
    if (!g_frames || memory_attribute(reinterpret_cast<const void *>(g_frames)) != 0xffu) return off("the frames are not cached");
    g_lock = kpi_IOLockAlloc();
    if (!g_lock) return off("no memory");
    if (!kpi_IOCreateThread(worker, nullptr)) return off("no thread");
    if (!attach()) return off("cannot attach en0"); /* the worker waits for ever */
    if (!register_io_ethernet_registry(g_ifp, kMac)) klog("[ASTRO-NET] en0 is not in the IORegistry: no DHCP\n");
    __atomic_store_n(&g_attached, true, __ATOMIC_RELEASE);
    klog("[ASTRO-NET] en0 is the USB cable\n");
    return true;
}

} // namespace astro

/* For the network disk */
namespace malum::eth {
void get_mac_address(uint8_t out_mac[6]) noexcept {
    kpi_memcpy(out_mac, astro::kMac, sizeof(astro::kMac));
}

bool raw_prepare() noexcept {
    return astro::g_area && astro::g_lock;
}

bool raw_tx(const void *head, uint32_t head_len, const void *body, uint32_t body_len) noexcept {
    if (head_len + body_len > NET_FRAME_MAX) return false;
    kpi_IOLockLock(astro::g_lock);
    const bool ok = astro::room();
    if (ok) {
        astro::usb_port::disk_asked();
        kpi_memcpy(astro::g_out, head, head_len);
        if (body_len) kpi_memcpy(astro::g_out + head_len, body, body_len);
        astro::put(head_len + body_len);
    }
    kpi_IOLockUnlock(astro::g_lock);
    return ok;
}

void raw_kick() noexcept {
    kpi_IOLockLock(astro::g_lock);
    astro::kick();
    kpi_IOLockUnlock(astro::g_lock);
}

bool link_is_up() noexcept {
    return astro::area()->link != 0u;
}
} // namespace malum::eth
