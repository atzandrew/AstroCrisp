// SPDX-License-Identifier: MIT
/* en0: an Ethernet cable between macOS and the computer at the other end of the USB cable. The EL2 stub has the USB
 * controller (boot/usb.h). This side only puts frames into the rings of boot/net.h and takes them out.
 *
 * What an interface needs is after Malum's rk3588_gmac.cpp, and rk3588_eth_registry.cpp is used as it is. */
#include "astro_net.hpp"
#include "astro_addresses.h" /* made by build.py */
#include "../boot/net.h"
#include "eth_rp1_macb.hpp"
#include "netdisk.hpp"
#include "rk3588_eth.hpp"

using namespace malum;
using namespace malum::rk3588_eth;

namespace astro {
namespace {

constexpr uint32_t kHeader = 14u, kRoom = 2048u, kMbitPerSecond = 100u;
constexpr errno_t kErrorInvalid = 22, kErrorNetDown = 50, kErrorNoBuffers = 55;
constexpr uint8_t kMac[6] = {0x02, 0x41, 0x43, 0x00, 0x00, 0x02};
static_assert(kRoom >= NET_FRAME_MAX + 2u + 8u);

uintptr_t g_area = 0u; /* Device memory: aligned accesses only */
IOLock *g_lock = nullptr;
ifnet_t g_ifp = nullptr;
bool g_attached = false, g_up = false;
uint8_t g_out[kRoom] __attribute__((aligned(8))); /* with the lock */
uint64_t *g_in = nullptr;                         /* kRoom bytes, the worker's; the kext's own memory is nearly full */

net_area *area() noexcept {
    return reinterpret_cast<net_area *>(g_area);
}

void poll_stub() noexcept {
    __asm__ volatile("dsb sy\n\thvc %0\n\tdsb sy" ::"i"(NET_POLL) : "x0", "memory");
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
    if (ring.put - ring.get >= NET_SLOTS) poll_stub();
    return ring.put - ring.get < NET_SLOTS;
}

errno_t output(ifnet_t ifp, mbuf_t m) noexcept {
    if (!m) return 0;
    const size_t length = kpi_mbuf_pkthdr_len(m);
    errno_t error = length < kHeader || length > NET_FRAME_MAX ? kErrorInvalid : 0;
    if (!error) kpi_bpf_tap_out(ifp, kDltEn10mb, m, nullptr, 0u);
    kpi_IOLockLock(g_lock);
    if (!error && !g_up) error = kErrorNetDown;
    if (!error && !room()) error = kErrorNoBuffers;
    if (!error && kpi_mbuf_copydata(m, 0u, length, g_out) != 0) error = kErrorInvalid;
    if (!error) {
        put(length);
        poll_stub();
    }
    kpi_IOLockUnlock(g_lock);
    kpi_mbuf_freem(m);
    kpi_ifnet_stat_increment_out(ifp, error ? 0u : 1u, error ? 0u : static_cast<uint32_t>(length), error ? 1u : 0u);
    return error;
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
        const uintptr_t slot = NET_SLOT(g_area, 0, ring.get);
        const uint32_t length = *reinterpret_cast<volatile uint32_t *>(slot);
        mbuf_t m = nullptr;
        unsigned int chunks = 1u;
        const bool good = length >= kHeader && length <= NET_FRAME_MAX;
        any = true;
        for (uint32_t at = 0; good && at < length; at += 8u) /* the slot has room for the last 8 */
            g_in[at / 8u] = *reinterpret_cast<volatile uint64_t *>(slot + 8u + at);
        if (!good) {
            ++stats.errors_in;
        } else if (netdisk::receive(reinterpret_cast<const uint8_t *>(g_in), length) || !up) {
            /* not for macOS */
        } else if (kpi_mbuf_allocpacket(kMbufDontWait, kRoom, &chunks, &m) != 0 || !m) {
            ++stats.dropped;
        } else {
            /* 2 bytes in, so that the IP header behind the 14 bytes is at a multiple of 4 */
            auto *data = static_cast<uint8_t *>(kpi_mbuf_data(m)) + 2u;
            kpi_memcpy(data, g_in, length);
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
    /* So that other work does not keep frames waiting. There is no interrupt, so a sleep of 1 ms would hold up every answer: while frames
     * move, this does not sleep. With one core it has to, or nothing else would run. */
    uint32_t cores = 1u;
    size_t size = sizeof(cores);
    const auto sysctl = reinterpret_cast<int (*)(const char *, void *, size_t *, void *, size_t)>(ASTRO_KERNEL_SYSCTLBYNAME);
    if (sysctl("hw.ncpu", &cores, &size, nullptr, 0u)) cores = 1u;
    const uint64_t busy_us = cores > 2u ? 2000u : 0u;
    klog("[ASTRO-NET] %u cores: polls %s\n", cores, busy_us ? "without a pause while frames move" : "once per ms");
    if (const int error = make_current_thread_realtime(1000u, 500u)) klog("[ASTRO-NET] not real-time: %d\n", error);
    bool link = false;
    uint32_t sent = area()->to_host.get;
    uint64_t last = 0u;
    for (;;) {
        kpi_IOLockLock(g_lock);
        poll_stub();
        kpi_IOLockUnlock(g_lock);
        const bool now = area()->link != 0u;
        if (now != link) report_link(link = now);
        bool moved = receive();
        if (area()->to_host.get != sent) sent = area()->to_host.get, moved = true;
        const uint64_t t = now_usec();
        if (moved) last = t;
        if (t - last >= busy_us) kpi_IOSleep(1u);
    }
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
    g_in = static_cast<uint64_t *>(kpi_IOMallocData(kRoom));
    g_lock = g_in ? kpi_IOLockAlloc() : nullptr;
    if (!g_lock) return off("no memory");
    if (!kpi_IOCreateThread(worker, nullptr)) return off("no thread");
    const Interface en0{"astrocrisp-usb-en0", nullptr, output, ioctl, kMac, 1500u, kMbitPerSecond * 1000000ull};
    if (!attach_en0(en0, g_ifp)) return off("cannot attach en0"); /* the worker waits for ever */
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
        kpi_memcpy(astro::g_out, head, head_len);
        if (body_len) kpi_memcpy(astro::g_out + head_len, body, body_len);
        astro::put(head_len + body_len);
    }
    kpi_IOLockUnlock(astro::g_lock);
    return ok;
}

void raw_kick() noexcept {
    kpi_IOLockLock(astro::g_lock);
    astro::poll_stub();
    kpi_IOLockUnlock(astro::g_lock);
}

bool link_is_up() noexcept {
    return astro::area()->link != 0u;
}
} // namespace malum::eth
