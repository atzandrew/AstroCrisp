// SPDX-License-Identifier: MIT
/* Memory for the GPU. What a program gets is macOS's pageable memory, wired while the GPU can reach it and charged to the program, so macOS sees who
 * has it, and a mapping that outlives the object keeps its pages by itself. The kernel has no mapping of its own: the caches are cleaned by way of the
 * map that it has of all RAM.
 *
 * IOKit's calls for the caches do nothing but a barrier in this kernel, as on Apple's chips every device sees them. This GPU does not. So each `dc` is
 * here, and it is never one that only invalidates: lines that the program wrote beside the GPU's would be lost. */
#include "g57_addresses.h" /* made by build.py */
#include "g57_kernel.hpp"

namespace astro::g57 {
using namespace malum;
namespace {

constexpr IOOptionBits kPageable = 0x20u, kPurgeable = 0x40u, kPhysical = 0x800u /* the address on the bus, without a mapper */;
constexpr IOOptionBits kAnywhere = 1u, kReadOnly = 0x1000u;
constexpr int kGraphics = 4; /* VM_LEDGER_TAG_GRAPHICS */
constexpr IOOptionBits kAsItIs = 1u, kNonvolatile = 2u, kVolatile = 3u, kEmpty = 4u; /* kIOMemoryPurgeable... */
constexpr uint64_t kLine = 64u;
constexpr uint64_t kFlushTime = 100'000u, kLeaveTime = 2'000'000u; /* us: to wait for an address, or for pages that are about to leave the GPU */

IOMemoryDescriptor *new_memory(IOOptionBits options, uint64_t bytes) noexcept { /* for no task: then nobody has a mapping of it */
    return reinterpret_cast<IOMemoryDescriptor *(*)(task_t, IOOptionBits, size_t, size_t)>(G57_NEW_MEMORY)(nullptr, options, bytes, G57_PAGE);
}
IOReturn set_owner(IOMemoryDescriptor *d, task_t task) noexcept {
    return reinterpret_cast<IOReturn (*)(IOMemoryDescriptor *, task_t, int, IOOptionBits)>(G57_SET_OWNER)(d, task, kGraphics, 0u);
}
IOReturn set_purgeable(IOMemoryDescriptor *d, IOOptionBits to, IOOptionBits &before) noexcept {
    return reinterpret_cast<IOReturn (*)(IOMemoryDescriptor *, IOOptionBits, IOOptionBits *)>(G57_SET_PURGEABLE)(d, to, &before);
}
IOMemoryMap *map_into(IOMemoryDescriptor *d, task_t task, IOOptionBits options) noexcept {
    return reinterpret_cast<IOMemoryMap *(*)(IOMemoryDescriptor *, task_t, uint64_t, IOOptionBits, uint64_t, uint64_t)>(G57_MAP_INTO)(d, task, 0u, kAnywhere | options, 0u, 0u);
}
/* Both ways, but for a program's pages that it can't write itself */
bool wire(IOMemoryDescriptor *d) noexcept { return kpi_IOGeneralMemoryDescriptor_prepare(d, kpi_IOMemoryDescriptor_getDirection(d)) == kIOReturnSuccess; }
void unwire(IOMemoryDescriptor *d) noexcept { (void)kpi_IOGeneralMemoryDescriptor_complete(d, kpi_IOMemoryDescriptor_getDirection(d)); }

struct Fence;
using Ready = void (*)(void *, void *, IOSurface *, int);

template <class T> void let_go(T *&o) noexcept {
    if (o) kpi_OSObject_release(reinterpret_cast<const OSObject *>(o));
    o = nullptr;
}
void unmap(IOMemoryMap *m) noexcept {
    if (m) (void)reinterpret_cast<IOReturn (*)(IOMemoryMap *)>(G57_UNMAP)(m);
}
void count(uint64_t &n, int by) noexcept { (void)__atomic_fetch_add(&n, uint64_t(int64_t{by}), __ATOMIC_RELAXED); }

/* ---- The CPU's caches ---- */

uintptr_t address_of(uint64_t pa) noexcept { return reinterpret_cast<uintptr_t (*)(uint64_t)>(G57_PHYSICAL_TO_VIRTUAL)(pa); } /* panics outside of RAM */
void clean_lines(uint64_t pa, uint64_t bytes) noexcept {
    for (uintptr_t p = address_of(pa), end = p + bytes; p < end; p += kLine)
        __asm__ volatile("dc cvac, %0" ::"r"(p) : "memory");
}
void empty_lines(uint64_t pa, uint64_t bytes) noexcept {
    for (uintptr_t p = address_of(pa), end = p + bytes; p < end; p += kLine)
        __asm__ volatile("dc civac, %0" ::"r"(p) : "memory");
}
void barrier() noexcept { __asm__ volatile("dsb sy" ::: "memory"); }

/* A page outside of macOS's RAM belongs to a device or to the firmware. Neither the GPU nor the kernel's map of RAM may be given one */
bool is_ram(uint64_t pa) noexcept {
    static constexpr struct {
        uint64_t first, end;
    } kRam[] = {G57_RAM};
    for (const auto &r : kRam)
        if (pa >= r.first && pa < r.end) return true;
    return false;
}

/* Of wired memory. False: one is not RAM, and then nothing of it may be used */
bool list_pages(IOMemoryDescriptor *d, uint64_t *page, uint32_t pages) noexcept {
    for (uint32_t i = 0u; i < pages;) {
        IOByteCount run = 0u;
        uint64_t pa = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(d, uint64_t{i} * G57_PAGE, &run, kPhysical);
        if (pa % G57_PAGE || run < G57_PAGE) return false;
        for (; run >= G57_PAGE && i < pages; run -= G57_PAGE, pa += G57_PAGE) {
            if (!is_ram(pa)) return false;
            __atomic_store_n(&page[i++], pa, __ATOMIC_RELAXED);
        }
    }
    return true;
}
/* New pages come zeroed, but the zeros may still be in the CPU's caches, and would be written over what the GPU or the program writes later */
void empty_pages(const uint64_t *page, uint32_t pages) noexcept {
    for (uint32_t i = 0u; i < pages; ++i)
        empty_lines(page[i], G57_PAGE);
    barrier();
}

/* Pageable memory of a program, with no mapping anywhere, wired and ready for the GPU. Null: there is none, or it can't be charged to the program */
IOMemoryDescriptor *new_pages(task_t task, IOOptionBits cache, uint64_t *page, uint32_t pages) noexcept {
    IOMemoryDescriptor *d = new_memory(kIODirectionInOut | kPageable | kPurgeable | cache, uint64_t{pages} * G57_PAGE);
    if (!d) return nullptr;
    if (const IOReturn e = set_owner(d, task)) {
        g_driver->os.log("[ASTRO-G57] macOS does not charge memory to its program: %x\n", uint32_t(e));
    } else if (wire(d)) {
        if (list_pages(d, page, pages)) return empty_pages(page, pages), d;
        unwire(d);
    }
    let_go(d);
    return nullptr;
}

/* A program's own pages, wired. Null: they are not there, or it may not do that with them */
IOMemoryDescriptor *pages_of(task_t task, uint64_t address, uint64_t bytes, IODirection direction) noexcept {
    IOMemoryDescriptor *d = reinterpret_cast<IOMemoryDescriptor *(*)(uint64_t, uint64_t, IOOptionBits, task_t)>(G57_RANGE_OF_TASK)(address, bytes, IOOptionBits(direction), task);
    /* prepare() and the rest are called for this class directly */
    if (d && kpi_OSMetaClassBase_metaCast(reinterpret_cast<const OSObject *>(d), "IOGeneralMemoryDescriptor") && wire(d)) return d;
    let_go(d);
    return nullptr;
}

/* ---- Objects ---- */

/* each_page() looks at it without the lock. So the pages are in the list before this says that they are there */
void set_stage(KernelMemory &m, Stage s) noexcept { __atomic_store_n(reinterpret_cast<uint8_t *>(&m.stage), uint8_t(s), __ATOMIC_RELEASE); }
Stage stage_of(const KernelMemory &m) noexcept { return Stage(__atomic_load_n(reinterpret_cast<const uint8_t *>(&m.stage), __ATOMIC_ACQUIRE)); }

uint64_t accepted(KernelConnection &c) noexcept {
    auto &d = *g_driver;
    d.os.lock(d.scheduler.work);
    const uint64_t n = c.connection.accepted;
    d.os.unlock(d.scheduler.work);
    return n;
}
void retire(KernelConnection &c, Range &r) noexcept {
    count(g_driver->retiring, 1);
    count(c.leaving, 1);
    c.space.retire(r, accepted(c));
    g_driver->os.wake_finisher();
}
/* One more address is free, and what the object was charged if nobody else has it */
void has_left(KernelConnection &c) noexcept {
    auto &os = g_driver->os;
    os.lock(c.lock);
    ++c.left;
    count(c.leaving, -1);
    os.unlock(c.lock);
    os.wake(&c.left);
}
/* With c.lock held: sleeps until one more range has left the GPU. Ok: look again */
Error wait_for_leaving(KernelConnection &c, uint64_t end) noexcept {
    if (c.closing) return Error::Closed;
    switch (g_driver->os.sleep(&c.left, c.lock, end)) {
    case Woken::Yes: return Error::Ok;
    case Woken::TimedOut: return Error::Busy;
    default: return Error::Aborted;
    }
}
/* An address that was freed can be had again once the GPU has forgotten it. This waits for the flush, and not for jobs */
Error reserve(KernelConnection &c, Range &r, uint64_t first, uint64_t bytes, bool heap, bool behind = false) noexcept {
    auto &os = g_driver->os;
    const uint64_t end = os.now() + kFlushTime;
    for (;;) {
        os.lock(c.lock);
        const uint32_t left = c.left;
        os.unlock(c.lock);
        Error e = c.space.reserve(r, first, bytes, heap, behind);
        if (e != Error::Busy) return e;
        os.lock(c.lock);
        e = c.left != left ? Error::Ok : wait_for_leaving(c, end);
        os.unlock(c.lock);
        if (e != Error::Ok) return e;
    }
}
/* Gives back a range whose object never got a handle. True: nobody has the object any more, and the caller destroys it */
bool cancel(KernelConnection &c, Range &r) noexcept {
    count(c.leaving, 1); /* first: the finisher may be faster than we are */
    if (c.space.cancel(r)) return count(c.leaving, -1), true;
    count(g_driver->retiring, 1);
    g_driver->os.wake_finisher();
    return false;
}
void drop(KernelConnection &c, KernelMemory &m) noexcept {
    m.freed = true, m.stage = Stage::Leaving; /* nobody else knows it yet, but the finisher may get it now */
    if (cancel(c, m.memory.range)) destroy_memory(m);
}

/* With its list of pages still empty */
KernelMemory *new_object(KernelConnection &c, uint64_t bytes) noexcept {
    auto &os = g_driver->os;
    const auto pages = uint32_t(bytes / G57_PAGE);
    auto *const page = static_cast<uint64_t *>(os.allocate(pages * sizeof(uint64_t)));
    auto *const m = page ? static_cast<KernelMemory *>(os.allocate(sizeof(KernelMemory))) : nullptr;
    if (!m) {
        if (page) os.release(page, pages * sizeof(uint64_t));
        return nullptr;
    }
    m->memory.object = {1u, Kind::Memory};
    m->page = page;
    m->pages = pages;
    m->connection = &c;
    (void)__atomic_fetch_add(&c.references, 1u, __ATOMIC_RELAXED);
    count(g_driver->objects, 1);
    return m;
}
Error charge(KernelConnection &c, uint64_t &charged, uint64_t bytes) noexcept {
    const Error e = g_driver->scheduler.charge(*c.connection.account, bytes);
    if (e == Error::Ok) charged += bytes;
    return e;
}
/* What a program has freed is charged to it until the GPU has forgotten it. So this waits for that before it says that there is no more, but not for jobs */
Error charge_or_wait(KernelConnection &c, uint64_t &charged, uint64_t bytes) noexcept {
    auto &os = g_driver->os;
    const uint64_t end = os.now() + kFlushTime;
    for (;;) {
        os.lock(c.lock);
        const uint32_t left = c.left;
        const bool more = __atomic_load_n(&c.leaving, __ATOMIC_RELAXED) != 0u;
        os.unlock(c.lock);
        const Error e = charge(c, charged, bytes);
        if (e != Error::NoResources || !more) return e;
        os.lock(c.lock);
        const Error w = c.left != left ? Error::Ok : wait_for_leaving(c, end);
        os.unlock(c.lock);
        if (w != Error::Ok) return w == Error::Busy ? e : w;
    }
}
Access access_of(const Memory &m) noexcept {
    return m.type == G57_CODE ? Access::Execute : m.gpu_writes ? Access::Write : Access::Read;
}
/* With the page of zeros behind it. The GPU runs vertices that a draw doesn't have, next to those that it has, and they read behind the end of a buffer */
Error enter_all(KernelConnection &c, KernelMemory &m) noexcept {
    return c.space.enter(m.memory.range, 0u, m.page, m.pages, access_of(m.memory), m.memory.range.behind ? &g_driver->zeros.pa : nullptr);
}
/* The last step for every kind. After an error the object is gone, and after success it may be, too, as the program can free it at once */
Error enter_and_name(KernelConnection &c, KernelMemory &m, uint32_t &handle) noexcept {
    Error e = enter_all(c, m);
    if (e == Error::Ok) e = add_handle(g_driver->os, c.space.lock, c.handles, m.memory.object, handle);
    if (e != Error::Ok) drop(c, m);
    return e;
}

/* ---- IOSurfaces ---- */

/* One for each IOSurface, whichever programs have it. Found by its address, which can't come again while we have a reference. Takes the caller's */
Surface *surface_for(IOSurface *of, uint32_t id) noexcept {
    auto &d = *g_driver;
    auto *const fresh = static_cast<KernelSurface *>(d.os.allocate(sizeof(KernelSurface)));
    if (!fresh) return let_go(of), nullptr;
    d.os.lock(d.scheduler.work);
    KernelSurface *s = d.surfaces;
    while (s && s->of != of)
        s = s->next;
    const bool found = s != nullptr;
    if (!found) {
        s = fresh;
        s->of = of;
        s->surface.id = id;
        s->next = d.surfaces;
        d.surfaces = s;
    }
    ++s->surface.references;
    d.os.unlock(d.scheduler.work);
    if (found) d.os.release(fresh, sizeof(KernelSurface)), let_go(of);
    return &s->surface;
}
void drop_surface(Surface &surface) noexcept {
    auto &d = *g_driver;
    auto *const s = reinterpret_cast<KernelSurface *>(&surface);
    d.os.lock(d.scheduler.work);
    const bool last = !--surface.references;
    if (last) {
        KernelSurface **at = &d.surfaces;
        while (*at != s)
            at = &(*at)->next;
        *at = s->next;
    }
    d.os.unlock(d.scheduler.work);
    if (!last) return;
    let_go(s->of);
    d.os.release(s, sizeof(KernelSurface));
}
/* Our number for its fences */
uint32_t accelerator(IOSurfaceRoot *root) noexcept {
    auto &n = g_driver->accelerator;
    if (uint32_t none = 0u; !__atomic_load_n(&n, __ATOMIC_RELAXED)) {
        const uint32_t fresh = reinterpret_cast<uint32_t (*)(IOSurfaceRoot *, void *)>(G57_NEW_ACCELERATOR)(root, nullptr);
        (void)__atomic_compare_exchange_n(&n, &none, fresh, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    }
    return n;
}
void ready(void *, void *, IOSurface *, int) noexcept {}

} // namespace

/* ---- Pages that a program may read ---- */

bool show(Shown &s, task_t task) noexcept {
    s = {};
    IOMemoryDescriptor *d = new_memory(kIODirectionInOut | kPageable | kIOMapCopybackCache, G57_PAGE);
    if (!d) return false;
    if (!wire(d)) return let_go(d), false;
    s.memory = d;
    s.own = kpi_IOMemoryDescriptor_map(d, 0u);
    s.kernel = s.own ? reinterpret_cast<void *>(kpi_IOMemoryMap_getVirtualAddress(s.own)) : nullptr;
    if (s.kernel) {
        mem_zero(s.kernel, G57_PAGE);
        s.map = map_into(d, task, kReadOnly | kIOMapCopybackCache);
        s.program = s.map ? kpi_IOMemoryMap_getVirtualAddress(s.map) : 0u;
    }
    if (s.program) return true;
    hide(s);
    return false;
}
void hide(Shown &s) noexcept {
    unmap(s.map);
    let_go(s.map);
    let_go(s.own);
    if (s.memory) unwire(s.memory);
    let_go(s.memory);
    s = {};
}

/* ---- Making ---- */

Error make_memory(KernelConnection &c, const g57_memory &in, g57_memory_made &out) noexcept {
    if (const Error e = check_memory(in, g_driver->info.largest_memory); e != Error::Ok) return e;
    KernelMemory *const m = new_object(c, in.bytes);
    if (!m) return Error::NoMemory;
    m->memory.type = uint8_t(in.kind), m->memory.cpu = uint8_t(in.cpu);
    m->memory.gpu_writes = in.kind == G57_DATA;
    Error e = charge_or_wait(c, m->charged, in.bytes + kObjectCost);
    if (e == Error::Ok) e = reserve(c, m->memory.range, in.address, in.bytes, false, m->memory.type == G57_DATA);
    if (e != Error::Ok) return destroy_memory(*m), e;

    const auto task = reinterpret_cast<task_t>(c.connection.task);
    const IOOptionBits cache = in.cpu == G57_WRITE_COMBINED ? kIOMapWriteCombineCache : kIOMapCopybackCache;
    m->descriptor = new_pages(task, cache, m->page, m->pages);
    m->wired = m->descriptor != nullptr;
    if (m->wired && in.cpu) m->map = map_into(m->descriptor, task, cache);
    g57_memory_made made{m->map ? kpi_IOMemoryMap_getVirtualAddress(m->map) : 0u, in.bytes, 0u, 0u};
    if (!m->wired || (in.cpu && !made.cpu)) return drop(c, *m), Error::NoMemory;
    e = enter_and_name(c, *m, made.handle);
    if (e == Error::Ok) out = made;
    return e;
}

Error make_surface_memory(KernelConnection &c, const g57_surface_memory &in, g57_memory_made &out) noexcept {
    if (const Error e = check_surface_memory(in); e != Error::Ok) return e;
    auto *const root = *reinterpret_cast<IOSurfaceRoot *const volatile *>(G57_SURFACE_ROOT);
    /* IOSurface decides whether the program may have it */
    IOSurface *of = root ? kpi_IOSurfaceRoot_lookupSurface(root, in.surface, reinterpret_cast<task_t>(c.connection.task)) : nullptr;
    if (!of) return Error::NoHandle;
    (void)accelerator(root);
    IOMemoryDescriptor *const pages = kpi_IOSurface_getMemoryDescriptor(of);
    /* prepare() and the rest are called for this class directly */
    const bool known = pages && kpi_OSMetaClassBase_metaCast(reinterpret_cast<const OSObject *>(pages), "IOGeneralMemoryDescriptor");
    const uint64_t bytes = known ? kpi_IOMemoryDescriptor_getLength(pages) : 0u;
    Error e = !known || bytes % G57_PAGE || kpi_IOMemoryDescriptor_getDirection(pages) != kIODirectionInOut ? Error::NotAllowed : check_place(in.address, bytes);
    if (e == Error::Ok && bytes > g_driver->info.largest_memory) e = Error::NoResources;
    KernelMemory *const m = e == Error::Ok ? new_object(c, bytes) : nullptr;
    if (!m) return let_go(of), e == Error::Ok ? Error::NoMemory : e;
    kpi_OSObject_retain(reinterpret_cast<const OSObject *>(pages));
    m->descriptor = pages;
    m->memory.type = G57_DATA, m->memory.cpu = G57_CACHED;
    m->memory.gpu_writes = in.writes;
    m->memory.surface = surface_for(of, in.surface);
    e = m->memory.surface ? charge_or_wait(c, m->charged, bytes + kObjectCost) : Error::NoMemory;
    if (e == Error::Ok) e = reserve(c, m->memory.range, in.address, bytes, false, true);
    if (e != Error::Ok) return destroy_memory(*m), e;
    m->wired = wire(pages);
    if (!m->wired) return drop(c, *m), Error::NoMemory;
    if (!list_pages(pages, m->page, m->pages)) return drop(c, *m), Error::NotAllowed;
    empty_pages(m->page, m->pages);
    g57_memory_made made{0u, bytes, 0u, 0u};
    e = enter_and_name(c, *m, made.handle);
    if (e == Error::Ok) out = made;
    return e;
}

/* The pages stay where they are, and stay the program's: they are charged like a surface's. Where the program can write they are wired for writing even if the
 * GPU only reads. Else a page that the program hasn't touched yet, or shares until it writes, would be replaced by another one below the GPU */
Error make_import(KernelConnection &c, const g57_import &in, g57_memory_made &out) noexcept {
    if (const Error e = check_import(in, g_driver->info.largest_memory); e != Error::Ok) return e;
    KernelMemory *const m = new_object(c, in.bytes);
    if (!m) return Error::NoMemory;
    m->memory.type = G57_DATA, m->memory.cpu = G57_CACHED;
    m->memory.gpu_writes = in.writes;
    m->memory.imported = true;
    Error e = charge_or_wait(c, m->charged, in.bytes + kObjectCost);
    if (e == Error::Ok) e = reserve(c, m->memory.range, in.address, in.bytes, false, m->memory.type == G57_DATA);
    if (e != Error::Ok) return destroy_memory(*m), e;

    const auto task = reinterpret_cast<task_t>(c.connection.task);
    m->descriptor = pages_of(task, in.cpu, in.bytes, kIODirectionInOut);
    if (!m->descriptor && !in.writes) m->descriptor = pages_of(task, in.cpu, in.bytes, kIODirectionOut);
    m->wired = m->descriptor != nullptr;
    if (!m->wired || !list_pages(m->descriptor, m->page, m->pages)) return drop(c, *m), Error::NotAllowed;
    empty_pages(m->page, m->pages);
    g57_memory_made made{in.cpu, in.bytes, 0u, 0u};
    e = enter_and_name(c, *m, made.handle);
    if (e == Error::Ok) out = made;
    return e;
}

Error make_heap(KernelConnection &c, const g57_heap &in, uint32_t &handle) noexcept {
    if (const Error e = check_heap(in); e != Error::Ok) return e;
    auto &os = g_driver->os;
    const auto pieces = uint32_t(in.bytes / kHeapPiece);
    auto *const h = static_cast<KernelHeap *>(os.allocate(sizeof(KernelHeap) + pieces * sizeof(IOMemoryDescriptor *)));
    if (!h) return Error::NoMemory;
    h->heap.object = {1u, Kind::Heap};
    h->pieces = pieces;
    h->connection = &c;
    (void)__atomic_fetch_add(&c.references, 1u, __ATOMIC_RELAXED);
    count(g_driver->objects, 1);
    Error e = charge_or_wait(c, h->charged, kObjectCost);
    if (e == Error::Ok) e = reserve(c, h->heap.range, in.address, in.bytes, true);
    if (e != Error::Ok) return destroy_heap(*h), e;
    e = add_handle(os, c.space.lock, c.handles, h->heap.object, handle);
    if (e != Error::Ok && cancel(c, h->heap.range)) destroy_heap(*h);
    return e;
}

/* ---- Giving back ---- */

void destroy_memory(KernelMemory &m) noexcept {
    auto &d = *g_driver;
    KernelConnection &c = *m.connection;
    unmap(m.map);
    let_go(m.map);
    if (m.wired) unwire(m.descriptor);
    let_go(m.descriptor);
    if (m.memory.surface) drop_surface(*m.memory.surface);
    d.os.release(m.page, m.pages * sizeof(uint64_t));
    if (m.charged) d.scheduler.discharge(*c.connection.account, m.charged);
    d.os.release(&m, sizeof(KernelMemory));
    count(d.objects, -1);
    drop_connection(c);
}
void destroy_heap(KernelHeap &h) noexcept {
    auto &d = *g_driver;
    KernelConnection &c = *h.connection;
    for (uint32_t i = 0u; i < h.pieces; ++i)
        if (h.piece[i]) unwire(h.piece[i]), let_go(h.piece[i]);
    if (h.charged) d.scheduler.discharge(*c.connection.account, h.charged);
    d.os.release(&h, sizeof(KernelHeap) + h.pieces * sizeof(IOMemoryDescriptor *));
    count(d.objects, -1);
    drop_connection(c);
}

void free_heap(KernelHeap &h) noexcept { retire(*h.connection, h.heap.range); }

/* Changes something about the object, and looks in the same moment whether it is to go: it is freed, and no purge() is under way, which would look
 * again at its end. So exactly one thread gives the handle's reference back, and after this the object may be gone */
template <class Change> static void settle(KernelMemory &m, Change change) noexcept {
    auto &os = g_driver->os;
    KernelConnection &c = *m.connection;
    os.lock(c.lock);
    change();
    const Stage was = m.freed && !m.purging ? m.stage : Stage::Gone;
    if (was == Stage::Here) m.stage = Stage::Leaving;
    if (was == Stage::Away) m.stage = Stage::Gone;
    os.unlock(c.lock);
    if (was == Stage::Here) retire(c, m.memory.range); /* the reference goes in retired() */
    if (was == Stage::Away) release(os, m.memory.object);
}
void free_memory(KernelMemory &m) noexcept {
    unmap(m.map); /* the program's own side goes at once */
    settle(m, [&]() noexcept { m.freed = true; });
}

/* The finisher: the GPU has forgotten it, and its address is free */
void KernelOs::retired(Range &r) noexcept {
    count(g_driver->retiring, -1);
    uint8_t *const object = reinterpret_cast<uint8_t *>(&r) - offsetof(Memory, range);
    KernelConnection &c = r.heap ? *reinterpret_cast<KernelHeap *>(object)->connection : *reinterpret_cast<KernelMemory *>(object)->connection;
    (void)__atomic_fetch_add(&c.references, 1u, __ATOMIC_RELAXED); /* the object may take the connection with it */
    if (r.heap) {
        g57::release(*this, *reinterpret_cast<Object *>(object));
    } else {
        auto &m = *reinterpret_cast<KernelMemory *>(object);
        lock(c.lock);
        const bool freed = m.freed && !m.purging;
        if (freed) m.stage = Stage::Gone;
        const uint32_t wanted = m.wanted;
        unlock(c.lock);
        if (freed) {
            g57::release(*this, m.memory.object);
        } else {
            /* From now on macOS may read or move the pages by its own mapping, so nothing of them stays in the caches. Wired ones can't be purged */
            empty_pages(m.page, m.pages);
            unwire(m.descriptor);
            m.wired = false;
            IOOptionBits before = 0u;
            (void)set_purgeable(m.descriptor, wanted == G57_PURGE_EMPTY ? kEmpty : kVolatile, before);
            settle(m, [&]() noexcept { set_stage(m, Stage::Away); });
        }
    }
    has_left(c);
    drop_connection(c);
}

/* ---- Purgeable ---- */

static uint32_t state_of(IOOptionBits s) noexcept { return s == kEmpty ? G57_PURGE_EMPTY : s == kVolatile ? G57_PURGE_VOLATILE : G57_PURGE_KEEP; }

/* Pages that macOS has or had, back to where they were. They may be new ones, and empty: `before` says so */
static Error come_back(KernelMemory &m, uint32_t &before) noexcept {
    KernelConnection &c = *m.connection;
    Range &r = m.memory.range;
    Error e = reserve(c, r, r.first, r.size(), false, r.behind != 0u);
    if (e != Error::Ok) return e;
    IOOptionBits old = kVolatile, now = 0u;
    if (set_purgeable(m.descriptor, kNonvolatile, old)) return (void)c.space.cancel(r), Error::NoMemory;
    before = state_of(old);
    m.wired = wire(m.descriptor);
    e = m.wired && list_pages(m.descriptor, m.page, m.pages) ? Error::Ok : Error::NoMemory;
    if (e == Error::Ok) {
        empty_pages(m.page, m.pages);
        e = enter_all(c, m);
    }
    if (e == Error::Ok) return e;
    if (m.wired) unwire(m.descriptor);
    m.wired = false;
    (void)set_purgeable(m.descriptor, old == kEmpty ? kEmpty : kVolatile, now);
    (void)c.space.cancel(r); /* nothing of it was entered */
    return e;
}

static Error change(KernelMemory &m, uint32_t wanted, uint32_t &before) noexcept {
    auto &os = g_driver->os;
    KernelConnection &c = *m.connection;
    const uint64_t end = os.now() + kLeaveTime;
    before = G57_PURGE_KEEP;
    os.lock(c.lock);
    if (m.stage == Stage::Here) {
        const bool leave = wanted == G57_PURGE_VOLATILE || wanted == G57_PURGE_EMPTY;
        if (leave) m.stage = Stage::Leaving, m.wanted = wanted;
        os.unlock(c.lock);
        if (leave) retire(c, m.memory.range);
        return Error::Ok;
    }
    if (m.stage == Stage::Leaving) {
        before = m.wanted;
        if (wanted == G57_PURGE_ASK || wanted == before) return os.unlock(c.lock), Error::Ok;
        if (wanted == G57_PURGE_KEEP) {
            os.unlock(c.lock);
            const bool kept = c.space.keep(m.memory.range);
            os.lock(c.lock);
            if (kept) {
                m.stage = Stage::Here;
                count(c.leaving, -1);
                os.unlock(c.lock);
                count(g_driver->retiring, -1);
                return Error::Ok;
            }
        }
        /* The finisher may have decided already what it does with the pages. So the new state is set once it is done */
        while (m.stage == Stage::Leaving)
            if (const Error e = wait_for_leaving(c, end); e != Error::Ok) return os.unlock(c.lock), e;
    }
    os.unlock(c.lock);
    if (wanted == G57_PURGE_KEEP) {
        const Error e = come_back(m, before);
        if (e != Error::Ok) return e;
        os.lock(c.lock);
        set_stage(m, Stage::Here);
        os.unlock(c.lock);
        return e;
    }
    IOOptionBits old = 0u;
    if (set_purgeable(m.descriptor, wanted == G57_PURGE_ASK ? kAsItIs : wanted == G57_PURGE_EMPTY ? kEmpty : kVolatile, old)) return Error::NoResources;
    before = state_of(old);
    return Error::Ok;
}

Error purge(KernelMemory &m, uint32_t wanted, uint32_t &before) noexcept {
    if (const Error e = check_purge(m.memory, wanted); e != Error::Ok) return e;
    if (m.memory.surface || m.memory.imported) return before = G57_PURGE_KEEP, Error::Ok;
    auto &os = g_driver->os;
    os.lock(m.connection->lock);
    const Error may = m.freed ? Error::NoHandle : m.purging ? Error::Busy : Error::Ok;
    if (may == Error::Ok) m.purging = true;
    os.unlock(m.connection->lock);
    if (may != Error::Ok) return may;
    const Error e = change(m, wanted, before);
    settle(m, [&]() noexcept { m.purging = false; }); /* it may have been freed meanwhile */
    return e;
}

/* ---- What the other parts ask for ---- */

void *KernelOs::allocate(uint64_t bytes) noexcept {
    void *const p = kpi_IOMallocData(bytes);
    if (p) ram_zero(p, bytes);
    return p;
}

/* The CPU's only mapping is not cached, so a barrier is all that the GPU needs to see an entry */
bool KernelOs::table_page(TablePage &p) noexcept {
    auto *const own = kpi_IOBufferMemoryDescriptor_withOptions(kIODirectionInOut | kIOMapWriteCombineCache, G57_PAGE, G57_PAGE);
    auto *d = reinterpret_cast<IOMemoryDescriptor *>(own);
    if (!d) return false;
    if (wire(d)) {
        constexpr uint32_t kNotCached = 0x44u;
        void *const at = kpi_IOBufferMemoryDescriptor_getBytesNoCopy(own);
        uint64_t pa = 0u;
        if (at && memory_attribute(at) == kNotCached && list_pages(d, &pa, 1u)) {
            empty_pages(&pa, 1u);
            mem_zero(at, G57_PAGE);
            barrier();
            p = {static_cast<volatile uint64_t *>(at), pa, d};
            return true;
        }
        unwire(d);
    }
    let_go(d);
    return false;
}
void KernelOs::release_table_page(const TablePage &p) noexcept {
    auto *d = static_cast<IOMemoryDescriptor *>(p.backing);
    unwire(d);
    let_go(d);
}

/* Only the grower. A piece that could not be entered stays the heap's, and is there when it is asked for again */
bool KernelOs::heap_piece(Heap &heap, uint32_t n, uint64_t (&pages)[128]) noexcept {
    auto &h = reinterpret_cast<KernelHeap &>(heap);
    if (n >= h.pieces) return false;
    if (h.piece[n]) return list_pages(h.piece[n], pages, 128u);
    if (charge(*h.connection, h.charged, kHeapPiece) != Error::Ok) return false;
    h.piece[n] = new_pages(reinterpret_cast<task_t>(h.connection->connection.task), kIOMapCopybackCache, pages, 128u);
    if (h.piece[n]) return true;
    h.charged -= kHeapPiece;
    g_driver->scheduler.discharge(*h.connection->connection.account, kHeapPiece);
    return false;
}

/* The submission has a reference, but the program may have made the memory volatile. Then there is nothing to do. Should that happen just now: to clean
 * a page that is somebody else's already does no harm, as nothing gets lost by it */
template <class Each> static void each_page(Memory &memory, uint64_t offset, uint64_t bytes, Each each) noexcept {
    const auto &m = reinterpret_cast<const KernelMemory &>(memory);
    if (stage_of(m) == Stage::Away || offset >= memory.range.size()) return;
    if (bytes > memory.range.size() - offset) bytes = memory.range.size() - offset;
    for (uint64_t at = offset & ~(kLine - 1u), end = offset + bytes; at < end;) {
        const uint64_t in = at % G57_PAGE, n = G57_PAGE - in < end - at ? G57_PAGE - in : end - at;
        each(__atomic_load_n(&m.page[at / G57_PAGE], __ATOMIC_RELAXED) + in, n);
        at += n;
    }
    barrier();
}
void KernelOs::clean(Memory &m, uint64_t offset, uint64_t bytes) noexcept {
    if (m.cpu == G57_CACHED) each_page(m, offset, bytes, clean_lines);
}
void KernelOs::forget(Memory &m, uint64_t offset, uint64_t bytes) noexcept {
    if (m.cpu == G57_CACHED) each_page(m, offset, bytes, empty_lines);
}

/* As Apple's GPU drivers do it: a fence for a surface that is written, which also counts as use. The form with a function to call never waits. Our own
 * jobs are in order without it. The fence leaves the surface's seed as it is, by which other programs see that there is something new. So that is moved
 * before the fence ends, with IOSurface's call for devices that have written. It takes the surface's lock, but only for a moment */
void KernelOs::surface_begins(SurfaceUse &u) noexcept {
    IOSurface *const of = reinterpret_cast<KernelSurface *>(u.surface)->of;
    u.fence = nullptr;
    if (!(u.access & G57_WRITES)) return reinterpret_cast<void (*)(IOSurface *)>(G57_SURFACE_USE)(of);
    Fence *fence = nullptr;
    (void)reinterpret_cast<bool (*)(IOSurface *, Fence **, uint32_t, uint32_t, Ready, void *, void *, uint32_t)>(G57_NEW_FENCE)(
        of, &fence, 2u /* writes */, g_driver->accelerator, ready, nullptr, nullptr, 0u);
    u.fence = fence;
}
void KernelOs::surface_ends(SurfaceUse &u, bool good) noexcept {
    if (!(u.access & G57_WRITES)) return reinterpret_cast<void (*)(IOSurface *)>(G57_SURFACE_UNUSE)(reinterpret_cast<KernelSurface *>(u.surface)->of);
    (void)reinterpret_cast<IOReturn (*)(IOSurface *, uint32_t)>(G57_SURFACE_WRITTEN)(reinterpret_cast<KernelSurface *>(u.surface)->of, 0u /* not only read */);
    auto *fence = static_cast<Fence *>(u.fence);
    if (fence) (void)reinterpret_cast<IOReturn (*)(Fence *, int)>(G57_END_FENCE)(fence, good ? kIOReturnSuccess : kIOReturnError);
    let_go(fence);
    u.fence = nullptr;
}

} // namespace astro::g57
