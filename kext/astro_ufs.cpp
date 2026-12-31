// SPDX-License-Identifier: MIT
/* The Astro's own storage: UFS, at MediaTek's controller 0x11270000. Each unit with data is a disk of its own in macOS. ufs_command.hpp has the
 * lists of what the storage may be asked, and there is no way around them.
 *
 * astro_ufs=1: only reading. The disk is write protected.
 * astro_ufs=2: also writing, but only inside macOS's own partitions, which boot/pack.py --ufs-write has named in the device tree by their unique numbers.
 *   ufs_partitions.hpp looks for them in the partition table, and any doubt there ends in "only reading".
 * astro_ufs_start=1: this driver may start the controller, the link and the storage by itself, at the start and after a fault. Without it Linux has
 *   to leave them on (linux/keep_ufs.c), and after a fault the disks are gone until the next start of the board.
 *
 * The storage keeps what it is given in a cache of its own until SYNCHRONIZE CACHE. A start after a fault loses that cache. If it was not empty, macOS
 * must not believe that all is well: from then on writing and synchronizing fail, and the file system stops at its last good state.
 *
 * Requests run side by side, one for each slot of the controller. Its interrupt wakes a thread, which ends them. */
#include "astro_ufs.hpp"
#include "irq_kernel.hpp"
#include "platform_helpers.hpp"
#include "request_memory.hpp"
#include "storage_media.hpp"
#include "storage_props.hpp"
#include "ufs_clocks.hpp"
#include "ufs_host.hpp"
#include "ufs_partitions.hpp"

namespace astro {
using namespace malum;
namespace {

constexpr uint32_t kReferenceClock = ufs::kReferenceClock, kBlock = 4096u, kMost = 1u << 20, kUnits = 8u, kLine = 64u;
constexpr uint32_t kRestarts = 5u; /* so many faults, and it stays off */
constexpr uint32_t kTries = 5u, kInstanceBytes = 0x400u;
constexpr uint32_t kPatience = 30u; /* seconds for a command, as in Linux; astro_ufs_wait= for tests */

struct Regs : MmioRegion {
    void barrier() const noexcept { platform::dsb_sy(); }
};
void wait_us(uint32_t us) noexcept { kpi_IODelay(us); }

struct Request {
    ufs::Upiu command;
    IOMemoryDescriptor *buffer; /* null: one of the driver's own commands */
    IOStorageCompletion completion;
    uint64_t begun;
    uint32_t bytes, pieces, tries;
    bool taken, bounced, over, write;
    ufs::Answer answer;
};
struct Unit {
    uint64_t blocks;
    uint8_t number;
    char name[24];
};
struct Driver {
    Regs regs;
    ufs::Host<Regs> host;
    platform::UncachedDmaRegion memory;
    IOBufferMemoryDescriptor *bounce; /* for data that shares a cache line with something else */
    uint8_t *bounce_va;
    uint64_t bounce_pa;
    bool bounce_taken;
    IOLock *lock;
    DeviceInterrupt irq;
    void *worker;
    uint32_t events, link_errors[5], interrupts, waiting, limit, lent, copies;
    uint64_t interrupt_at, reads, read_bytes, storage_us, wake_us; /* of all reads: until the interrupt, and from there to the worker */
    uint32_t finished; /* slots whose requests have ended, and nobody has been told yet */
    bool dead;
    bool may_start, writing;    /* the boot arguments; writing only with a window */
    uint32_t restarts, patience;
    uint64_t written, saved; /* writes that have ended, and how many of them a SYNCHRONIZE CACHE has covered */
    bool lost;               /* the storage's cache was lost with something in it */
    bool attention;          /* we have started the storage, and it has not said so yet (UNIT ATTENTION) */
    MmioRegion clocks;
    Request requests[ufs::kSlotsMost];
    Unit units[kUnits];
    char vendor[9], product[17], revision[5];
    CustomMetaClass meta;
};
Driver *g = nullptr;
constexpr uint32_t kNone = ~0u;

/* ---- Memory */

/* The caches for memory that the storage writes to, before and after, and for memory that it reads, before */
bool clean(uint64_t pa, uint64_t bytes) noexcept {
    while (bytes) {
        const uint64_t room = kHostPageSize - (pa & (kHostPageSize - 1u)), now = bytes < room ? bytes : room;
        const uintptr_t va = kpi_ml_static_ptovirt(pa);
        if (!va) return false;
        cpu_cache_clean_inv(reinterpret_cast<void *>(va), now);
        pa += now;
        bytes -= now;
    }
    return true;
}
template <class Use> bool segments(IOMemoryDescriptor *md, uint64_t bytes, Use use) noexcept {
    for (uint64_t at = 0; at < bytes;) {
        uint64_t length = 0;
        const uint64_t pa = request_memory::segment(md, at, &length);
        if (!pa || !length) return false;
        if (length > bytes - at) length = bytes - at;
        if (!use(pa, length)) return false;
        at += length;
    }
    return true;
}

/* ---- Requests */

void sleep_on(void *event) noexcept { /* with the lock */
    ++g->waiting;
    kpi_IOLockSleep(g->lock, event, kThreadUnint);
    --g->waiting;
}
bool serve() noexcept;

/* A free slot, or kNone if the controller is off. With the lock */
uint32_t take_slot() noexcept {
    for (;;) {
        if (g->dead) return kNone;
        uint32_t n = kNone, used = 0;
        for (uint32_t i = 0; i < g->host.slots; ++i) {
            if (g->requests[i].taken) ++used;
            else if (n == kNone) n = i;
        }
        if (g->lent != kNone && kpi_current_thread() == g->worker) n = g->lent, g->lent = kNone; /* see finish() */
        else if (used >= g->limit) n = kNone;
        if (n != kNone) {
            g->requests[n] = {};
            g->requests[n].taken = true;
            return n;
        }
        sleep_on(&g->requests);
    }
}
void give_slot(uint32_t n) noexcept { /* with the lock */
    if (g->requests[n].bounced) g->bounce_taken = false;
    g->requests[n].taken = g->requests[n].bounced = false;
    if (g->waiting) kpi_IOLockWakeup(g->lock, &g->requests, false);
}
bool take_bounce(uint32_t n) noexcept { /* with the lock */
    while (g->bounce_taken && !g->dead) {
        if (kpi_current_thread() == g->worker) { /* nobody else would end the request that has it */
            const uint32_t ticket = g->irq.ticket();
            kpi_IOLockUnlock(g->lock);
            if (!serve()) (void)g->irq.sleep(ticket, 1'000'000u);
            kpi_IOLockLock(g->lock);
        } else {
            sleep_on(&g->requests);
        }
    }
    if (g->dead) return false;
    return g->bounce_taken = g->requests[n].bounced = true;
}

/* Where the data goes: straight into the buffer, or if that cannot be, into the driver's own memory first. Without the lock */
IOReturn place(uint32_t n) noexcept {
    Request &r = g->requests[n];
    const bool direct = r.buffer && request_memory::has_segments(r.buffer) && segments(r.buffer, r.bytes, [&](uint64_t pa, uint64_t bytes) {
        return !((pa | bytes) & (kLine - 1u)) && g->host.piece(n, r.pieces, pa, bytes) && clean(pa, bytes);
    });
    if (direct) return kIOReturnSuccess;
    r.pieces = 0;
    {
        platform::ScopedIoLock guard(g->lock);
        if (!take_bounce(n)) return kIOReturnOffline;
    }
    if (r.write && kpi_IOMemoryDescriptor_readBytes(r.buffer, 0, g->bounce_va, r.bytes) != r.bytes) return kIOReturnIOError;
    if (r.buffer && !g->copies++) klog("[ASTRO-UFS] a buffer that is not at a multiple of 64 bytes: its data goes through the driver's memory\n");
    cpu_cache_clean_inv(g->bounce_va, r.bytes);
    return g->host.piece(n, r.pieces, g->bounce_pa, (r.bytes + 3u) & ~3u) ? kIOReturnSuccess : kIOReturnIOError;
}
bool issue(uint32_t n) noexcept { /* with the lock */
    Request &r = g->requests[n];
    r.begun = now_usec();
    ++r.tries;
    return !g->dead && g->host.issue(n, r.command, r.pieces);
}

/* The end of a request, by the worker, without the lock. The slot stays lent to this thread while macOS hears of it, as that may ask for the
 * next piece at once: then there always is a slot, also when others wait for one */
void finish(uint32_t n) noexcept {
    Request &r = g->requests[n];
    const ufs::Answer a = r.answer;
    if (!r.buffer) {
        platform::ScopedIoLock guard(g->lock);
        r.over = true;
        kpi_IOLockWakeup(g->lock, &r, false);
        return;
    }
    const IOStorageCompletion completion = r.completion;
    const uint32_t bytes = r.bytes;
    IOReturn status = a.result == ufs::Result::Ok && !a.missing ? kIOReturnSuccess : g->dead ? kIOReturnOffline : kIOReturnIOError;
    if (r.write) { /* nothing comes back */
    } else if (!status && r.bounced) {
        cpu_cache_clean_inv(g->bounce_va, bytes);
        if (kpi_IOMemoryDescriptor_writeBytes(r.buffer, 0, g->bounce_va, bytes) != bytes) status = kIOReturnIOError;
    } else if (!status && !segments(r.buffer, bytes, clean)) {
        status = kIOReturnIOError;
    }
    if (status)
        klog("[ASTRO-UFS] %s %u bytes at block %llu failed: overall %x, response %x, status %x, sense %x/%x/%x, %u bytes missing\n", r.write ? "writing" : "reading", bytes,
             uint64_t{ufs::be32(r.command.b + 18)}, a.overall, a.response, a.status, a.sense, a.code, a.qualifier, a.missing);
    kpi_IOLockLock(g->lock);
    if (r.bounced) g->bounce_taken = r.bounced = false;
    if (g->waiting) kpi_IOLockWakeup(g->lock, &g->requests, false);
    const uint32_t before = g->lent;
    g->lent = n;
    kpi_IOLockUnlock(g->lock);
    if (completion.action) completion.action(completion.target, completion.parameter, status, status ? 0u : bytes);
    kpi_IOLockLock(g->lock);
    if (g->lent == n) give_slot(n); /* else it is in use again */
    g->lent = before;
    kpi_IOLockUnlock(g->lock);
}

/* One request that has ended, by the worker. One at a time from g->finished, as finish() can come back to here (take_bounce) */
bool finish_one() noexcept {
    uint32_t n;
    {
        platform::ScopedIoLock guard(g->lock);
        if (!g->finished) return false;
        n = uint32_t(__builtin_ctz(g->finished));
        g->finished &= ~(1u << n);
    }
    finish(n);
    return true;
}

/* For good. What is still under way ends with an error, but only once the controller surely writes to no memory of macOS any more */
void fail(const char *why) noexcept {
    uint32_t open;
    bool off;
    {
        platform::ScopedIoLock guard(g->lock);
        if (g->dead) return;
        g->dead = true;
        open = g->host.issued;
        off = g->host.stop(wait_us);
        for (uint32_t n = 0; n < g->host.slots; ++n) {
            if (!(open & 1u << n) || (!off && g->requests[n].buffer)) continue; /* the driver's own commands use its own memory */
            g->host.release(n);
            g->requests[n].answer = {};
            g->finished |= 1u << n;
        }
        kpi_IOLockWakeup(g->lock, &g->requests, false);
    }
    klog("[ASTRO-UFS] %s: events %x, link errors %x %x %x %x %x, open %x. The storage is off until the next start\n", why, g->events, g->link_errors[0],
         g->link_errors[1], g->link_errors[2], g->link_errors[3], g->link_errors[4], open);
    if (!off) klog("[ASTRO-UFS] the controller does not stop: what macOS has asked for never ends\n");
    g->irq.signal();
}

/* The Astro's firmware has the storage's reset pin and a part of its reference clock. The EL2 stub lets just these calls through (boot/el2.c) */
uint64_t firmware(uint64_t what, uint64_t a, uint64_t b) noexcept {
    register uint64_t x0 __asm__("x0") = 0xc2000276u, x1 __asm__("x1") = what, x2 __asm__("x2") = a, x3 __asm__("x3") = b;
    register uint64_t x4 __asm__("x4") = 0, x5 __asm__("x5") = 0, x6 __asm__("x6") = 0, x7 __asm__("x7") = 0;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7) : : "x8", "x9", "x10", "x11", "x12", "x13", "x14",
                     "x15", "x16", "x17", "memory");
    return x0;
}
void reset_pin(bool high) noexcept {
    if (g->host.mediatek) (void)firmware(2u, high, 0);
}
/* The controller's clocks, before the first access to its registers */
const char *clocks_on() noexcept {
    if (!g->host.mediatek) return nullptr;
    static MmioRegion top, plls;
    if (!top.map(ufs::kTopPa, 0x1000u) || !plls.map(ufs::kPllPa, 0x1000u)) return "no memory";
    const uint32_t before[] = {plls.rd32(ufs::kStoragePll.base), plls.rd32(ufs::kStoragePll.power), top.rd32(ufs::kSwitches)};
    const char *const why = ufs::clocks_on(top, plls, g->clocks, wait_us);
    klog("[ASTRO-UFS] PLL %x/%x, now %x/%x; switches %x, now %x; gates %x\n", before[0], before[1], plls.rd32(ufs::kStoragePll.base), plls.rd32(ufs::kStoragePll.power),
         before[2], top.rd32(ufs::kSwitches), g->clocks.rd32(ufs::kGates));
    if (why) return why;
    if (g->regs.rd32(kReferenceClock) == 3u) return nullptr;
    (void)firmware(8u, 1u, 0u); /* before, and after */
    g->host.request_clock();
    for (uint32_t i = 0; g->regs.rd32(kReferenceClock) != 3u; ++i) {
        if (i == 30u) return "its reference clock does not start";
        wait_us(100u);
    }
    wait_us(32u);
    (void)firmware(8u, 1u, 1u);
    return nullptr;
}

/* After a fault: everything from the start again, and then what was under way once more. That is safe also for writes, as macOS has not heard of their
 * end, and so has not asked for anything later in the same place. By the worker. False if the storage does not come back */
bool restart(const char *why) noexcept {
    platform::ScopedIoLock guard(g->lock);
    if (g->dead || !g->may_start || g->restarts >= kRestarts) return false;
    ++g->restarts;
    const uint32_t open = g->host.issued, events = __atomic_exchange_n(&g->events, 0u, __ATOMIC_ACQ_REL);
    const uint64_t begun = now_usec();
    const char *const wrong = g->host.start(wait_us, reset_pin);
    if (g->written != g->saved) g->lost = true;
    g->attention = true;
    klog("[ASTRO-UFS] %s: events %x, open %x, link errors %x %x %x %x %x. Started again (%u of %u) in %llu us: %s\n", why, events, open, g->link_errors[0], g->link_errors[1],
         g->link_errors[2], g->link_errors[3], g->link_errors[4], g->restarts, kRestarts, now_usec() - begun, wrong ? wrong : "ok");
    if (g->lost) klog("[ASTRO-UFS] %llu writes were not saved yet, and may be lost. No more writing until the next start\n", g->written - g->saved);
    if (wrong) return false;
    __atomic_store_n(&g->events, 0u, __ATOMIC_RELEASE);
    for (uint32_t n = 0; n < g->host.slots; ++n) {
        if (!(open & 1u << n)) continue;
        Request &r = g->requests[n];
        if ((r.write && g->lost) || !issue(n)) {
            r.answer = {};
            g->finished |= 1u << n;
        }
    }
    g->irq.signal();
    return true;
}

/* Where the time of a read goes, for the log: at 256 reads and each time there are twice as many. With the lock */
void note_time(const Request &r) noexcept {
    const uint64_t now = now_usec(), at = __atomic_load_n(&g->interrupt_at, __ATOMIC_RELAXED), ended = at > r.begun && at < now ? at : now;
    g->storage_us += ended - r.begun;
    g->wake_us += now - ended;
    g->read_bytes += r.bytes;
    if (++g->reads < 256u || g->reads & (g->reads - 1u)) return;
    klog("[ASTRO-UFS] %llu reads, on average %llu bytes, %llu us in the storage, %llu us until the driver ran; %u interrupts\n", g->reads,
         g->read_bytes / g->reads, g->storage_us / g->reads, g->wake_us / g->reads, g->interrupts);
}

/* Ends what has ended. By the worker. Whether there was something */
bool serve() noexcept {
    bool broken = false;
    {
        platform::ScopedIoLock guard(g->lock);
        const uint32_t done = g->dead ? 0u : g->host.ended();
        for (uint32_t n = 0; n < g->host.slots; ++n) {
            if (!(done & 1u << n)) continue;
            Request &r = g->requests[n];
            r.answer = g->host.answer(n);
            if (ufs::fault(r.answer.overall) && g->may_start && g->restarts < kRestarts) { /* it stays under way */
                broken = true;
                continue;
            }
            g->host.release(n);
            if (r.buffer && !r.write) note_time(r);
            if (r.write && r.answer.result == ufs::Result::Ok) ++g->written;
            if (r.answer.sense == 6u && r.answer.code == 0x29u) { /* it was reset */
                if (!g->attention && g->written != g->saved) {
                    g->lost = true;
                    klog("[ASTRO-UFS] the storage has started again by itself, and %llu writes were not saved yet. No more writing until the next start\n", g->written - g->saved);
                }
                g->attention = false;
            }
            if (r.answer.result != ufs::Result::Again || r.tries >= kTries || !issue(n)) g->finished |= 1u << n;
        }
    }
    if (broken && !restart("the controller has lost a command")) fail("the controller has lost a command");
    bool any = broken;
    while (finish_one()) any = true;
    return any;
}

void worker(void *) noexcept {
    g->worker = kpi_current_thread();
    for (;;) {
        const uint32_t ticket = g->irq.ticket();
        if (!g->dead && __atomic_load_n(&g->events, __ATOMIC_ACQUIRE) & ufs::kFatal && !restart("the controller reports a fault")) fail("the controller reports a fault");
        if (serve()) continue;
        if (g->irq.sleep(ticket, g->patience < 5u ? 1'000'000u : 5'000'000u)) continue;
        /* So long without an interrupt: is there one that should have come long ago? */
        kpi_IOLockLock(g->lock);
        bool late = false;
        const uint64_t now = now_usec();
        for (uint32_t n = 0; n < g->host.slots; ++n) late |= (g->host.issued & 1u << n) && now - g->requests[n].begun > g->patience * 1'000'000ull;
        kpi_IOLockUnlock(g->lock);
        if (late && !restart("a command does not end")) fail("a command does not end");
    }
}

void on_interrupt(OSObject *, void *, IOService *, int) noexcept {
    const uint32_t now = g->host.events();
    if (!now) return;
    if (now & ufs::kLinkError) /* the link repairs most of them itself; reading empties the registers */
        for (uint32_t i = 0; i < 5u; ++i) g->link_errors[i] |= g->regs.rd32(ufs::kLinkErrors + 4u * i);
    __atomic_fetch_or(&g->events, now, __ATOMIC_RELEASE);
    __atomic_store_n(&g->interrupt_at, now_usec(), __ATOMIC_RELAXED);
    __atomic_fetch_add(&g->interrupts, 1u, __ATOMIC_RELAXED);
    g->irq.signal();
}

/* One of the driver's own commands. Its data, if any, is in the bounce memory until release_own() */
bool ask(const ufs::Upiu &command, uint32_t bytes, uint32_t &n, ufs::Answer &a) noexcept {
    kpi_IOLockLock(g->lock);
    n = take_slot();
    kpi_IOLockUnlock(g->lock);
    if (n == kNone) return false;
    Request &r = g->requests[n];
    r.command = command;
    r.bytes = bytes;
    const bool placed = !bytes || !place(n);
    platform::ScopedIoLock guard(g->lock);
    if (!placed || !issue(n)) {
        give_slot(n);
        n = kNone;
        return false;
    }
    while (!r.over) {
        if (kpi_current_thread() != g->worker) {
            kpi_IOLockSleep(g->lock, &r, kThreadUnint);
            continue;
        }
        const uint32_t ticket = g->irq.ticket(); /* nobody else would end it */
        kpi_IOLockUnlock(g->lock);
        if (!serve()) (void)g->irq.sleep(ticket, 1'000'000u);
        kpi_IOLockLock(g->lock);
    }
    a = r.answer;
    if (bytes) cpu_cache_clean_inv(g->bounce_va, bytes);
    return a.result == ufs::Result::Ok;
}
void release_own(uint32_t n) noexcept {
    if (n == kNone) return;
    platform::ScopedIoLock guard(g->lock);
    give_slot(n);
}

/* ---- What macOS sees */

const Unit *unit_of(void *self) noexcept {
    const auto *place = reinterpret_cast<const uint64_t *>(static_cast<uint8_t *>(self) + kInstanceBytes);
    return &g->units[*place];
}
storage::Media describe(void *self) noexcept {
    return {g->vendor, g->product, g->revision, "UFS", unit_of(self)->blocks, kBlock, true, !g->dead, false, false};
}
bool writes_to(void *self) noexcept { return g->writing && g->host.window.unit == unit_of(self)->number; }
/* True to macOS: when this says yes, all that was written before is on the storage, and not only in its cache */
IOReturn flush(void *self) noexcept {
    if (!writes_to(self)) return kIOReturnSuccess;
    uint64_t before;
    {
        platform::ScopedIoLock guard(g->lock);
        if (g->lost) return kIOReturnIOError;
        before = g->written;
        if (before == g->saved) return kIOReturnSuccess;
    }
    ufs::Answer a;
    uint32_t n = kNone;
    bool ok = ask(ufs::synchronize(unit_of(self)->number), 0, n, a);
    release_own(n);
    platform::ScopedIoLock guard(g->lock);
    ok = ok && !g->lost; /* the storage may have started again meanwhile */
    if (ok && before > g->saved) g->saved = before; /* else another one was faster */
    if (ok) return kIOReturnSuccess;
    klog("[ASTRO-UFS] SYNCHRONIZE CACHE failed: overall %x, status %x, sense %x/%x\n", a.overall, a.status, a.sense, a.code);
    return kIOReturnIOError;
}
IOReturn write_protected(void *self, bool *out) noexcept {
    if (out) *out = !writes_to(self);
    return kIOReturnSuccess;
}
IOReturn no_write_cache(void *, bool) noexcept { return kIOReturnUnsupported; }
IOReturn no_discard(void *, uint64_t, uint64_t) noexcept { return kIOReturnNotWritable; }
IOReturn no_unmap(void *, void *, uint32_t, uint32_t) noexcept { return kIOReturnNotWritable; }

IOReturn move_blocks(void *self, IOMemoryDescriptor *buffer, uint64_t first, uint64_t blocks, IOStorageAttributes *, IOStorageCompletion *completion) noexcept {
    const Unit &unit = *unit_of(self);
    if (!buffer || !completion || !blocks) return kIOReturnBadArgument;
    const uint32_t direction = kpi_IOMemoryDescriptor_getDirection(buffer) & 3u;
    const bool write = direction == kIODirectionOut;
    if (!write && direction != kIODirectionIn) return kIOReturnBadArgument;
    if (first >= unit.blocks || blocks > unit.blocks - first || blocks > kMost / kBlock) return kIOReturnBadArgument;
    if (write && (!writes_to(self) || !g->host.window.holds(unit.number, first, blocks))) return kIOReturnNotWritable;
    if (write && g->lost) return kIOReturnIOError;
    kpi_IOLockLock(g->lock);
    const uint32_t n = take_slot();
    kpi_IOLockUnlock(g->lock);
    if (n == kNone) return kIOReturnOffline;
    Request &r = g->requests[n];
    r.write = write;
    r.buffer = buffer;
    r.completion = *completion;
    r.bytes = uint32_t(blocks) * kBlock;
    r.command = write ? ufs::write(unit.number, uint32_t(first), uint16_t(blocks)) : ufs::read(unit.number, first, uint16_t(blocks), r.bytes);
    IOReturn error = place(n);
    platform::ScopedIoLock guard(g->lock);
    if (!error && !issue(n)) error = kIOReturnOffline;
    if (error) give_slot(n);
    return error;
}

const OSMetaClass *get_meta(const void *) noexcept { return g->meta.as_meta(); }
OSObject *no_alloc(const OSMetaClass *) noexcept { return nullptr; }
void no_destructor(void *) noexcept {}

bool publish(uint32_t which, uint64_t *vtable, IOService *parent) noexcept {
    auto *object = static_cast<uint8_t *>(kpi_IOMallocData(kInstanceBytes + 8u));
    if (!object) return false;
    mem_zero(object, kInstanceBytes + 8u);
    *reinterpret_cast<uint64_t *>(object + kInstanceBytes) = which;
    auto *disk = reinterpret_cast<IOService *>(object);
    kpi_IOBlockStorageDevice_ctor(disk, g->meta.as_meta());
    install_vptr(disk, vtable);
    kpi_OSMetaClass_instanceConstructed(g->meta.as_meta());
    if (!kpi_IOBlockStorageDevice_init(disk, nullptr) || !kpi_IOService_attach(disk, parent)) return false;
    kpi_IORegistryEntry_setName(disk, "AstroUFSDisk", nullptr);
    kpi_IORegistryEntry_setPropStr(disk, "IOClass", "AstroUFSDisk");
    kpi_IORegistryEntry_setPropU64(disk, "Logical Unit Number", g->units[which].number, 32u);
    if (!writes_to(disk)) kpi_IORegistryEntry_setPropBool(disk, "autodiskmount", false); /* Disk Arbitration: do not mount what is on it by itself */
    kpi_IORegistryEntry_setPropU64(disk, "IOMaximumByteCountRead", kMost, 64u);
    kpi_IORegistryEntry_setPropU64(disk, "IOMaximumBlockCountRead", kMost / kBlock, 64u);
    kpi_IORegistryEntry_setPropU64(disk, "IOMaximumByteCountWrite", kMost, 64u);
    kpi_IORegistryEntry_setPropU64(disk, "IOMaximumBlockCountWrite", kMost / kBlock, 64u);
    storage_props::publish(disk, {g->vendor, g->product, g->revision, nullptr, "Solid State", "Universal Flash Storage", "Internal"});
    kpi_IOService_start(disk, parent);
    kpi_IOService_registerService(disk, 0u);
    return true;
}
bool publish_all(IOService *parent, uint32_t count) noexcept {
    void *mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    const bool ok = g->meta.init("AstroUFSDisk", &kpi_gMetaClass_IOBlockStorageDevice, kInstanceBytes, no_alloc);
    if (mod) kpi_OSMetaClass_postModLoad(mod);
    uint64_t *vtable = clone_vtable(kpi_vtable_IOBlockStorageDevice, kpi::kVtableSlotsIOBlockStorageDevice);
    if (!ok || !vtable) return false;
    set_vslot(vtable, kpi::kSlotDtorD1, no_destructor);
    set_vslot(vtable, kpi::kSlotDtorD0, no_destructor);
    set_vslot(vtable, kpi::kSlotGetMetaClass, get_meta);
    storage::BlockService<describe, flush, kIOReturnUnsupported>::install(vtable);
    set_vslot(vtable, kpi::kSlotBlkReportWriteProtection, write_protected);
    set_vslot(vtable, kpi::kSlotBlkSetWriteCacheState, no_write_cache);
    set_vslot(vtable, kpi::kSlotBlkDoDiscard, no_discard);
    set_vslot(vtable, kpi::kSlotBlkDoUnmap, no_unmap);
    set_vslot(vtable, kpi::kSlotBlkDoAsyncReadWrite, move_blocks);
    for (uint32_t i = 0; i < count; ++i)
        if (!publish(i, vtable, parent)) return false;
    return true;
}

/* ---- Start */

/* Text of an INQUIRY, without the spaces at its end */
void text(char *to, const uint8_t *from, uint32_t length) noexcept {
    uint32_t end = 0;
    for (uint32_t i = 0; i < length; ++i) {
        to[i] = from[i] >= ' ' && from[i] <= '~' ? char(from[i]) : ' ';
        if (to[i] != ' ') end = i + 1u;
    }
    to[end] = 0;
}

/* The unique numbers of the partitions that macOS may write to, from the device tree. How many */
uint32_t read_names(ufs::Guid (&to)[ufs::kSpans]) noexcept {
    auto *node = kpi_IOBSDRegistryEntryForDeviceTree("/arm-io/ufs");
    if (!node) return 0;
    OSObject *data = kpi_IORegistryEntry_copyProperty(node, "macos-partitions");
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(node));
    if (!data) return 0;
    uint32_t bytes = kpi_OSMetaClassBase_metaCast(data, "OSData") ? kpi_OSData_getLength(data) : 0u;
    if (bytes > sizeof(to) || bytes % sizeof(ufs::Guid)) bytes = 0;
    if (bytes) kpi_memcpy(to, kpi_OSData_getBytesNoCopy(data), bytes);
    kpi_OSObject_release(data);
    return bytes / sizeof(ufs::Guid);
}

/* Asks the storage what it is. Null, or what is wrong */
const char *look(uint32_t &count) noexcept {
    ufs::Answer a;
    uint32_t n = kNone;
    bool ok = ask(ufs::nop(), 0, n, a);
    release_own(n);
    if (!ok) return "the storage does not answer";
    ok = ask(ufs::query(ufs::kReadFlag, 1, 0, 0), 0, n, a); /* fDeviceInit: 0 once it is ready */
    release_own(n);
    if (!ok || a.value & 1u) return "the storage has not been started";
    ok = ask(ufs::query(ufs::kReadAttribute, 2, 0, 0), 0, n, a); /* bCurrentPowerMode: active, or idle */
    release_own(n);
    if (!ok || (a.value != 0x11u && a.value)) return "the storage is asleep";
    for (uint32_t unit = 0; unit < kUnits; ++unit) {
        ok = ask(ufs::query(ufs::kReadDescriptor, 2, uint8_t(unit), 64), 0, n, a);
        uint8_t d[0x13] = {};
        if (n != kNone)
            for (uint32_t i = 0; i < sizeof(d); ++i) d[i] = g->host.answer_byte(n, 32u + i);
        release_own(n);
        if (g->dead) return "the storage stopped";
        if (!ok || d[0] < sizeof(d) || d[1] != 2u || !d[3]) continue; /* no such unit, or not in use */
        const uint64_t blocks = ufs::be64(d + 0xb);
        klog("[ASTRO-UFS] unit %u: %llu blocks of %u bytes%s, queue %u, write protection %u\n", unit, blocks, 1u << (d[0xa] & 31u), d[4] ? ", for starting the board" : "", d[6], d[5]);
        if (d[4] || d[0xa] != 12u || !blocks) continue; /* the preloader's two units are not disks for macOS */
        if (d[6] && d[6] < g->limit) g->limit = d[6];
        if (!count) {
            ok = ask(ufs::inquiry(uint8_t(unit), 36), 36, n, a);
            if (ok) {
                text(g->vendor, g->bounce_va + 8, 8);
                text(g->product, g->bounce_va + 16, 16);
                text(g->revision, g->bounce_va + 32, 4);
            }
            release_own(n);
            if (!ok) return "it does not say what it is";
        }
        ok = ask(ufs::read_capacity(uint8_t(unit)), 32, n, a);
        const uint64_t last = ok ? ufs::be64(g->bounce_va) : 0u;
        const uint32_t size = ok ? ufs::be32(g->bounce_va + 8) : 0u;
        release_own(n);
        if (last + 1u != blocks || size != kBlock) {
            klog("[ASTRO-UFS] unit %u says %llu blocks of %u the second time: not used\n", unit, last + 1u, size);
            continue;
        }
        g->units[count].number = uint8_t(unit);
        g->units[count++].blocks = blocks;
    }
    return count ? nullptr : "no unit with data";
}

/* Finds macOS's own partitions, and opens the window on them. Null, or why nothing may be written */
const char *open_window(uint32_t count) noexcept {
    ufs::Guid wanted[ufs::kSpans]{};
    const uint32_t named = read_names(wanted);
    if (!named) return "no partitions are named";
    auto *copy = static_cast<uint8_t *>(kpi_IOMallocData(ufs::kTableBytes + ufs::kSpareBytes));
    if (!copy) return "no memory";
    const char *why = "no unit has them";
    for (uint32_t i = 0; i < count && why; ++i) {
        const Unit &unit = g->units[i];
        bool ok = unit.blocks > 64u && unit.blocks <= 0xffffffffu;
        for (uint32_t end = 0; end < 2u && ok; ++end) {
            ufs::Answer a;
            uint32_t n = kNone;
            const uint32_t many = end ? ufs::kSpareBlocks : ufs::kTableBlocks, bytes = many * ufs::kBlockBytes;
            ok = ask(ufs::read(unit.number, end ? unit.blocks - many : 1u, many, bytes), bytes, n, a) && !a.missing;
            if (ok) kpi_memcpy(copy + end * ufs::kTableBytes, g->bounce_va, bytes);
            release_own(n);
        }
        why = ok ? ufs::find_own(copy, copy + ufs::kTableBytes, unit.blocks, unit.number, wanted, named, g->host.window) : "the partition table cannot be read";
    }
    kpi_IOFreeData(copy, ufs::kTableBytes + ufs::kSpareBytes);
    if (!why)
        for (const ufs::Span &s : g->host.window.spans)
            if (s.end) klog("[ASTRO-UFS] unit %u, blocks %llu to %llu: macOS may write there\n", g->host.window.unit, s.first, s.end - 1u);
    return why;
}

bool read_place(uint64_t (&place)[2]) noexcept {
    auto *node = kpi_IOBSDRegistryEntryForDeviceTree("/arm-io/ufs");
    if (!node) return false;
    OSObject *data = kpi_IORegistryEntry_copyProperty(node, "registers");
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(node));
    if (!data) return false;
    const bool good = kpi_OSMetaClassBase_metaCast(data, "OSData") && kpi_OSData_getLength(data) == sizeof(place);
    if (good) kpi_memcpy(place, kpi_OSData_getBytesNoCopy(data), sizeof(place));
    kpi_OSObject_release(data);
    return good && place[0];
}

bool allocate() noexcept {
    g->lock = kpi_IOLockAlloc();
    if (!g->lock || !g->memory.alloc_combined(ufs::kSlotsMost * ufs::kSlotBytes + ufs::kListBytes, 16384u)) return false;
    g->host.memory = g->memory.as<volatile uint32_t>();
    g->host.memory_pa = g->memory.phys;
    g->host.list = g->host.memory + ufs::kSlotsMost * ufs::kSlotBytes / 4u;
    g->host.list_pa = g->memory.phys + ufs::kSlotsMost * ufs::kSlotBytes;
    g->host.regs = &g->regs;
    g->bounce = kpi_IOBufferMemoryDescriptor_withOptions(kIODirectionInOut | 0x10u /* contiguous */, kMost, 16384u);
    auto *md = reinterpret_cast<IOMemoryDescriptor *>(g->bounce);
    if (!md || kpi_IOGeneralMemoryDescriptor_prepare(md, kIODirectionInOut)) return false;
    uint64_t length = 0;
    g->bounce_pa = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(md, 0, &length, 0u);
    g->bounce_va = static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(g->bounce));
    return g->bounce_va && g->bounce_pa && length >= kMost;
}

} // namespace

bool start_ufs() noexcept {
    uint32_t enable = 0u;
    if (g || !kpi_PE_parse_boot_argn("astro_ufs", &enable, sizeof(enable)) || !enable || enable > 2u) return false;
    uint32_t may_start = 0u;
    if (!kpi_PE_parse_boot_argn("astro_ufs_start", &may_start, sizeof(may_start))) may_start = 0u;
    const auto off = [](const char *why) noexcept {
        klog("[ASTRO-UFS] no storage: %s\n", why);
        return false;
    };
    uint64_t place[2]{}; /* boot/pack.py: the controller, and the clock controller that it hangs on (none in QEMU) */
    if (!read_place(place)) return off("not in the device tree");
    g = static_cast<Driver *>(kpi_IOMallocData(sizeof(Driver)));
    if (!g) return off("no memory");
    mem_zero(g, sizeof(Driver));
    g->lent = kNone;
    g->may_start = may_start == 1u;
    if (!kpi_PE_parse_boot_argn("astro_ufs_wait", &g->patience, sizeof(g->patience)) || !g->patience) g->patience = kPatience;
    g->host.mediatek = place[1] != 0;
    if ((place[1] && !g->clocks.map(place[1], 0x1000u)) || !g->regs.map(place[0], 0x1000u) || !allocate()) return off("no memory");
    if (place[1]) {
        const uint32_t gates = g->clocks.rd32(ufs::kGates);
        klog("[ASTRO-UFS] clock gates %x\n", gates);
        if (gates & ufs::kNeeded && !g->may_start) return off("its clocks are off: was keep_ufs.ko loaded?"); /* an access to its registers would stop the bus */
        if (g->may_start)
            if (const char *why = clocks_on()) return off(why);
    }
    klog("[ASTRO-UFS] controller as it was left: capabilities %x, version %x, on %x, state %x, idle timer %x, reference clock %x\n", g->regs.rd32(ufs::kCapabilities),
         g->regs.rd32(ufs::kVersion), g->regs.rd32(ufs::kHostEnable), g->regs.rd32(ufs::kHostStatus), g->regs.rd32(ufs::kIdleTimer), g->regs.rd32(kReferenceClock));
    if (place[1] && g->regs.rd32(kReferenceClock) != 3u) return off("its reference clock is off");
    if (!g->irq.enable()) return off("no memory");
    if (const char *why = g->host.take_over(wait_us)) {
        if (!g->may_start) return off(why);
        const uint64_t begun = now_usec();
        klog("[ASTRO-UFS] not running (%s): starting it\n", why);
        if ((why = g->host.start(wait_us, reset_pin))) return off(why);
        g->attention = true;
        klog("[ASTRO-UFS] started in %llu us: gear %u, %u lanes\n", now_usec() - begun, g->host.gear, g->host.lanes);
    }
    g->limit = g->host.slots;
    IOService *nub = take_interrupt("/arm-io/ufs", 0, on_interrupt, nullptr);
    if (!nub || !kpi_IOCreateThread(worker, nullptr)) {
        (void)g->host.stop(wait_us);
        return off(nub ? "no thread" : "no interrupt");
    }
    uint32_t count = 0;
    if (const char *why = look(count)) {
        fail(why);
        return false;
    }
    if (enable == 2u) {
        const char *why = open_window(count);
        g->writing = !why;
        if (why) klog("[ASTRO-UFS] nothing may be written: %s\n", why);
    }
    klog("[ASTRO-UFS] %s %s %s: %u disk, %u requests at a time, %u interrupts so far. %s\n", g->vendor, g->product, g->revision, count, g->limit, g->interrupts,
         g->writing ? "Writing only in macOS's own partitions" : "Read-only");
    return publish_all(nub, count) || off("macOS does not take the disk");
}

/* What the storage still has only in its cache, before the power goes. Looks for the end itself, as other threads may not run any more */
void save_ufs() noexcept {
    if (!g || !g->writing || g->dead || g->lost || g->written == g->saved) return;
    uint32_t n = kNone;
    const uint64_t limit = now_usec() + 5'000'000u;
    ufs::Answer a;
    while (now_usec() < limit) {
        {
            platform::ScopedIoLock guard(g->lock);
            for (uint32_t i = 0; i < g->host.slots && n == kNone; ++i) {
                if (g->requests[i].taken) continue;
                n = i;
                g->requests[n] = {};
                g->requests[n].taken = true;
                g->requests[n].command = ufs::synchronize(g->host.window.unit);
                if (!issue(n)) return;
            }
            if (n != kNone && g->requests[n].over) { /* the worker was faster */
                a = g->requests[n].answer;
                break;
            }
            if (n != kNone && g->host.ended() & 1u << n) {
                a = g->host.answer(n);
                g->host.release(n);
                if (a.result != ufs::Result::Again || !issue(n)) break;
            }
        }
        wait_us(50u);
    }
    klog("[ASTRO-UFS] before the power goes: %s\n", a.result == ufs::Result::Ok ? "all is saved" : "SYNCHRONIZE CACHE did not end well");
}

} // namespace astro
