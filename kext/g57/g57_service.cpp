// SPDX-License-Identifier: MIT
/* The service that programs open, and their calls (g57_calls.h). A client belongs to the task that has opened it, and nobody else may use it. Every call
 * has its exact sizes. Calls may come at the same time and while the client closes: then those inside are woken, and the last one to leave, or the
 * closing itself, gives everything back. */
#include "g57_addresses.h" /* made by build.py */
#include "g57_kernel.hpp"
#include "vma2_kpi_slots.hpp"

namespace astro::g57 {
using namespace malum;
namespace {

constexpr char kService[] = G57_SERVICE, kClient[] = G57_SERVICE "Client";
constexpr char kDisplayRight[] = "com.apple.private.allow-explicit-graphics-priority"; /* macOS's own for it. The window server has it */
constexpr uint32_t kWindowServer = 88u;

struct Classes {
    CustomMetaClass service, client;
    IOService *published;
    uint64_t *client_slots;
    uint32_t client_bytes; /* of macOS's class, and behind it is ours */
};
Classes g_classes{};

struct Client {
    KernelConnection *connection; /* null: it may only measure */
    task_t task;
    uint32_t rights;
};
Client &client_of(void *self) noexcept { return *reinterpret_cast<Client *>(static_cast<uint8_t *>(self) + g_classes.client_bytes); }

constexpr IOReturn code(uint32_t n) noexcept { return static_cast<IOReturn>(0xe0000000u | n); }
IOReturn answer(Error e) noexcept {
    switch (e) {
    case Error::Ok: return kIOReturnSuccess;
    case Error::NoHandle: return kIOReturnNotFound;
    case Error::NoResources: return code(0x2be);
    case Error::NoMemory: return kIOReturnNoMemory;
    case Error::NotAllowed: return kIOReturnNotPrivileged;
    case Error::Closed: return kIOReturnNotOpen;
    case Error::TimedOut: return code(0x2d6);
    case Error::Aborted: return kIOReturnAborted;
    case Error::Gone: return code(0x2ed); /* does not respond */
    case Error::Busy: return kIOReturnBusy;
    case Error::BadArgument: break;
    }
    return kIOReturnBadArgument;
}

/* ---- Coming and going ---- */

/* The handle's reference is the caller's now. What the GPU still uses goes when it is done */
void free_object(Object &o) noexcept {
    auto &d = *g_driver;
    switch (o.kind) {
    case Kind::Memory: return free_memory(reinterpret_cast<KernelMemory &>(o));
    case Kind::Heap: return free_heap(reinterpret_cast<KernelHeap &>(o));
    case Kind::Queue: d.scheduler.queue_close(reinterpret_cast<Queue &>(o)); break;
    case Kind::Timeline: d.scheduler.timeline_close(reinterpret_cast<Timeline &>(o)); break;
    case Kind::None: break;
    }
    release(d.os, o);
}

bool come_in(KernelConnection &c) noexcept {
    auto &os = g_driver->os;
    os.lock(c.lock);
    const bool open = !c.closing;
    c.inside += open;
    os.unlock(c.lock);
    return open;
}
void go_out(KernelConnection &c) noexcept {
    auto &d = *g_driver;
    d.os.lock(c.lock);
    const bool last = --c.inside == 0u;
    d.os.unlock(c.lock);
    if (!last) return;
    for (;;) { /* closed, and nobody is inside any more: nothing is added now */
        d.os.lock(c.space.lock);
        Object *const o = c.handles.any();
        d.os.unlock(c.space.lock);
        if (!o) break;
        free_object(*o);
    }
    d.scheduler.left(c.connection);
}
/* Once or more, on any thread. Waits for nothing but short locks, and not for the GPU */
void shut(KernelConnection &c) noexcept {
    auto &d = *g_driver;
    d.os.lock(c.lock);
    const bool first = !c.closing;
    c.closing = true;
    d.os.wake(&c.left);
    d.os.unlock(c.lock);
    if (!first) return;
    d.os.lock(c.space.lock);
    c.handles.close();
    d.os.unlock(c.space.lock);
    d.scheduler.close(c.connection);
    go_out(c);
}

KernelConnection *new_connection(task_t task, uint32_t rights, Error &e) noexcept {
    auto &d = *g_driver;
    e = Error::NoMemory;
    void *const memory = d.os.allocate(sizeof(KernelConnection));
    if (!memory) return nullptr;
    auto &c = *new (memory, Here{}) KernelConnection{};
    reinterpret_cast<void (*)(task_t)>(G57_TASK_REFERENCE)(task);
    c.connection.task = reinterpret_cast<uintptr_t>(task);
    c.connection.rights = rights;
    c.connection.space = &c.space;
    c.references = 2u; /* the client's and the scheduler's */
    c.inside = 1u;
    if (c.lock.good() && c.space.lock.good() && c.space.init(d.os, d.pa_bits)) {
        e = d.scheduler.connect(c.connection);
        if (e == Error::Ok) return &c;
        c.space.destroy(); /* the scheduler never had it, so it does not do this */
    }
    c.references = 1u;
    drop_connection(c);
    return nullptr;
}

/* ---- IOSurface's shared events ---- */

/* On a thread of IOSurface's, without locks of its events. A request can't be taken back: it ends when the value is there, at the latest when the last port
 * of the event is gone. So it has nothing of ours with it, and the scheduler looks the event up, which it may have forgotten long ago */
void moved(OSObject *, void *event, uint64_t asked, uint64_t) noexcept { g_driver->scheduler.event_moved(event, asked); }

bool want_listener() noexcept {
    auto &at = g_driver->listener;
    if (__atomic_load_n(&at, __ATOMIC_ACQUIRE)) return true;
    void *const fresh = reinterpret_cast<void *(*)(uint32_t)>(G57_NEW_LISTENER)(1u /* THREAD_CALL_PRIORITY_KERNEL */);
    if (!fresh) return false;
    if (void *none = nullptr; !__atomic_compare_exchange_n(&at, &none, fresh, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        kpi_OSObject_release(static_cast<const OSObject *>(fresh));
    return true;
}

/* ---- Queues and timelines ---- */

Error make_queue(KernelConnection &c, uint64_t priority, uint64_t (&out)[2]) noexcept {
    auto &d = *g_driver;
    Error e = check_queue(c.connection.rights, priority);
    if (e != Error::Ok) return e;
    auto *const q = static_cast<KernelQueue *>(d.os.allocate(sizeof(KernelQueue)));
    if (!q) return Error::NoMemory;
    q->queue.object = {1u, Kind::Queue};
    q->queue.level = uint32_t(priority);
    q->connection = &c;
    (void)__atomic_fetch_add(&c.references, 1u, __ATOMIC_RELAXED);
    (void)__atomic_fetch_add(&d.objects, 1u, __ATOMIC_RELAXED);
    e = d.scheduler.charge(*c.connection.account, kObjectCost);
    if (e != Error::Ok) return release(d.os, q->queue.object), e;
    q->charged = true;
    if (!show(q->page, reinterpret_cast<task_t>(c.connection.task))) return release(d.os, q->queue.object), Error::NoMemory;
    q->queue.page = static_cast<g57_queue_page *>(q->page.kernel);
    e = d.scheduler.queue_open(c.connection, q->queue);
    if (e != Error::Ok) return release(d.os, q->queue.object), e;
    const uint64_t address = q->page.program; /* once it has a handle the program can free it */
    uint32_t handle = 0u;
    e = add_handle(d.os, c.space.lock, c.handles, q->queue.object, handle);
    if (e != Error::Ok) return free_object(q->queue.object), e;
    out[0] = handle, out[1] = address;
    return e;
}

/* The page with the values of this connection's timelines, which comes with the first one and stays */
bool want_values(KernelConnection &c) noexcept {
    auto &os = g_driver->os;
    os.lock(c.lock);
    const bool there = c.values.kernel != nullptr;
    os.unlock(c.lock);
    if (there) return true;
    Shown fresh;
    if (!show(fresh, reinterpret_cast<task_t>(c.connection.task))) return false;
    os.lock(c.lock);
    const bool late = c.values.kernel != nullptr;
    if (!late) c.values = fresh;
    os.unlock(c.lock);
    if (late) hide(fresh);
    return true;
}
Error make_timeline(KernelConnection &c, uint64_t (&out)[2]) noexcept {
    auto &d = *g_driver;
    constexpr uint32_t kPlaces = G57_PAGE / sizeof(uint64_t);
    if (!want_values(c)) return Error::NoMemory;
    auto *const t = static_cast<KernelTimeline *>(d.os.allocate(sizeof(KernelTimeline)));
    if (!t) return Error::NoMemory;
    d.os.lock(c.lock);
    uint32_t n = 0u;
    while (n < kPlaces && !~c.used[n / 64u])
        n += 64u;
    if (n < kPlaces) {
        uint64_t &word = c.used[n / 64u];
        const auto bit = uint32_t(__builtin_ctzll(~word));
        word |= 1ull << bit, n += bit;
    }
    d.os.unlock(c.lock);
    if (n >= kPlaces) return d.os.release(t, sizeof(KernelTimeline)), Error::NoResources;
    t->timeline.object = {1u, Kind::Timeline};
    t->timeline.copy = static_cast<volatile uint64_t *>(c.values.kernel) + n;
    *t->timeline.copy = 0u;
    t->connection = &c;
    t->place = n;
    (void)__atomic_fetch_add(&c.references, 1u, __ATOMIC_RELAXED);
    (void)__atomic_fetch_add(&d.objects, 1u, __ATOMIC_RELAXED);
    Error e = d.scheduler.timeline_open(c.connection, t->timeline);
    if (e != Error::Ok) return release(d.os, t->timeline.object), e;
    uint32_t handle = 0u;
    e = add_handle(d.os, c.space.lock, c.handles, t->timeline.object, handle);
    if (e != Error::Ok) return free_object(t->timeline.object), e;
    out[0] = handle, out[1] = c.values.program + n * sizeof(uint64_t);
    return e;
}

/* One of IOSurface's shared events. `port` is the program's name for it. There is no page with its value, as the event has one itself, so they are charged
 * like a queue */
Error make_event_timeline(KernelConnection &c, uint64_t port, uint64_t &out) noexcept {
    auto &d = *g_driver;
    uint32_t name = 0u;
    if (!narrow(port, name)) return Error::NoHandle;
    /* Looks itself what kind of port it is */
    void *const event = reinterpret_cast<void *(*)(task_t, uint32_t)>(G57_EVENT_OF_TASK)(reinterpret_cast<task_t>(c.connection.task), name);
    if (!event) return Error::NoHandle;
    auto *const t = want_listener() ? static_cast<KernelTimeline *>(d.os.allocate(sizeof(KernelTimeline))) : nullptr;
    if (!t) return d.os.event_release(event), Error::NoMemory;
    t->timeline.object = {1u, Kind::Timeline};
    t->connection = &c;
    (void)__atomic_fetch_add(&c.references, 1u, __ATOMIC_RELAXED);
    (void)__atomic_fetch_add(&d.objects, 1u, __ATOMIC_RELAXED);
    Error e = d.scheduler.charge(*c.connection.account, kObjectCost);
    if (e != Error::Ok) return d.os.event_release(event), release(d.os, t->timeline.object), e;
    t->charged = true;
    e = d.scheduler.event_open(c.connection, t->timeline, event);
    if (e != Error::Ok) return release(d.os, t->timeline.object), e;
    uint32_t handle = 0u;
    e = add_handle(d.os, c.space.lock, c.handles, t->timeline.object, handle);
    if (e != Error::Ok) return free_object(t->timeline.object), e;
    out = handle;
    return e;
}

/* ---- Calls ---- */

Object *take(KernelConnection &c, uint64_t scalar, Kind kind) noexcept {
    auto &os = g_driver->os;
    uint32_t handle = 0u;
    if (!narrow(scalar, handle)) return nullptr;
    os.lock(c.space.lock);
    Object *const o = c.handles.take(handle, kind);
    os.unlock(c.space.lock);
    return o;
}
Error free_handle(KernelConnection &c, uint64_t scalar) noexcept {
    auto &os = g_driver->os;
    uint32_t handle = 0u;
    if (!narrow(scalar, handle)) return Error::NoHandle;
    os.lock(c.space.lock);
    Object *const o = c.handles.remove(handle);
    os.unlock(c.space.lock);
    if (!o) return Error::NoHandle;
    free_object(*o);
    return Error::Ok;
}
Error signal(KernelConnection &c, uint64_t scalar, uint64_t value) noexcept {
    auto &d = *g_driver;
    Object *const o = take(c, scalar, Kind::Timeline);
    if (!o) return Error::NoHandle;
    const Error e = d.scheduler.signal(reinterpret_cast<Timeline &>(*o), value);
    release(d.os, *o);
    return e;
}
Error change_state(KernelConnection &c, uint64_t scalar, uint64_t state, uint64_t &out) noexcept {
    uint32_t wanted = 0u, before = 0u;
    if (!narrow(state, wanted)) return Error::BadArgument;
    Object *const o = take(c, scalar, Kind::Memory);
    if (!o) return Error::NoHandle;
    const Error e = purge(reinterpret_cast<KernelMemory &>(*o), wanted, before);
    release(g_driver->os, *o);
    if (e == Error::Ok) out = before;
    return e;
}
Error wait(KernelConnection &c, const g57_wait &in) noexcept {
    auto &d = *g_driver;
    Point point[G57_WAIT_POINTS];
    Error e = read_wait(d.os, c.handles, c.space.lock, in, point);
    if (e != Error::Ok) return e;
    e = d.scheduler.wait(c.connection, point, in.points, in.all, in.timeout_us);
    drop_points(d.os, point, in.points);
    return e;
}
Error submit(KernelConnection &c, const void *request, uint64_t bytes, uint64_t &number) noexcept {
    auto &d = *g_driver;
    Submission *s = nullptr;
    Error e = read_submission(d.os, c.handles, c.space.lock, c.connection, request, bytes, s);
    if (e != Error::Ok) return e;
    e = d.scheduler.submit(s, number);
    if (e != Error::Ok) drop_submission(d.os, s);
    return e;
}
/* More than 4,096 bytes come as the program's own memory. They are read once, into a copy that it can't change */
Error submit_large(KernelConnection &c, IOMemoryDescriptor *from, uint64_t &number) noexcept {
    auto &os = g_driver->os;
    const uint64_t bytes = kpi_IOMemoryDescriptor_getLength(from);
    if (bytes < kSmallestRequest || bytes > kLargestRequest ||
        !kpi_OSMetaClassBase_metaCast(reinterpret_cast<const OSObject *>(from), "IOGeneralMemoryDescriptor"))
        return Error::BadArgument;
    void *const copy = os.allocate(bytes);
    if (!copy) return Error::NoMemory;
    Error e = Error::BadArgument;
    if (!kpi_IOGeneralMemoryDescriptor_prepare(from, kIODirectionOut)) {
        if (kpi_IOMemoryDescriptor_readBytes(from, 0u, copy, bytes) == bytes) e = Error::Ok;
        (void)kpi_IOGeneralMemoryDescriptor_complete(from, kIODirectionOut);
    }
    if (e == Error::Ok) e = submit(c, copy, bytes, number);
    os.release(copy, bytes);
    return e;
}
void read_counters(g57_counters &out) noexcept {
    auto &d = *g_driver;
    d.scheduler.counters(out);
    out.interrupts = __atomic_load_n(&d.interrupts, __ATOMIC_RELAXED);
    out.objects = __atomic_load_n(&d.objects, __ATOMIC_RELAXED);
    out.retiring = __atomic_load_n(&d.retiring, __ATOMIC_RELAXED);
}

struct Shape {
    uint8_t numbers_in, numbers_out;
    uint16_t bytes_in, bytes_out;
};
constexpr uint16_t kAny = 0xffffu;
constexpr Shape kShapes[] = {
    {0, 0, 0, sizeof(g57_info)},                                 /* GET_INFO */
    {0, 0, sizeof(g57_memory), sizeof(g57_memory_made)},         /* MEMORY_CREATE */
    {0, 0, sizeof(g57_surface_memory), sizeof(g57_memory_made)}, /* MEMORY_SURFACE */
    {2, 1, 0, 0},                                                /* MEMORY_PURGE */
    {0, 1, sizeof(g57_heap), 0},                                 /* HEAP_CREATE */
    {1, 2, 0, 0},                                                /* QUEUE_CREATE */
    {0, 2, 0, 0},                                                /* TIMELINE_CREATE */
    {2, 0, 0, 0},                                                /* SIGNAL */
    {1, 0, 0, 0},                                                /* FREE */
    {0, 1, kAny, 0},                                             /* SUBMIT */
    {0, 0, sizeof(g57_wait), 0},                                 /* WAIT */
    {0, 0, 0, sizeof(g57_counters)},                             /* COUNTERS */
    {0, 0, sizeof(g57_import), sizeof(g57_memory_made)},         /* MEMORY_IMPORT */
    {1, 1, 0, 0},                                                /* TIMELINE_EVENT */
};
static_assert(sizeof kShapes == G57_CALLS * sizeof(Shape));
bool fits(const Shape &s, const IOExternalMethodArguments &a) noexcept {
    if (a.scalarInputCount != s.numbers_in || a.scalarOutputCount != s.numbers_out || a.structureOutputDescriptor || a.structureOutputSize != s.bytes_out)
        return false;
    if ((s.numbers_in && !a.scalarInput) || (s.numbers_out && !a.scalarOutput) || (s.bytes_out && !a.structureOutput)) return false;
    if (s.bytes_in == kAny) return a.structureInputDescriptor || a.structureInput;
    return !a.structureInputDescriptor && a.structureInputSize == s.bytes_in && (!s.bytes_in || a.structureInput);
}
template <class T> T read(const IOExternalMethodArguments &a) noexcept { /* it may not be aligned */
    T v;
    mem_copy(&v, a.structureInput, sizeof v);
    return v;
}
template <class T> void write(const IOExternalMethodArguments &a, const T &v) noexcept { mem_copy(a.structureOutput, &v, sizeof v); }

Error dispatch(KernelConnection &c, uint32_t call, const IOExternalMethodArguments &a) noexcept {
    const uint64_t *const in = a.scalarInput;
    uint64_t two[2]{};
    uint32_t handle = 0u;
    Error e;
    switch (call) {
    case G57_GET_INFO: return write(a, g_driver->info), Error::Ok;
    case G57_MEMORY_CREATE:
    case G57_MEMORY_SURFACE:
    case G57_MEMORY_IMPORT: {
        g57_memory_made made{};
        e = call == G57_MEMORY_CREATE    ? make_memory(c, read<g57_memory>(a), made)
            : call == G57_MEMORY_SURFACE ? make_surface_memory(c, read<g57_surface_memory>(a), made)
                                         : make_import(c, read<g57_import>(a), made);
        if (e == Error::Ok) write(a, made);
        return e;
    }
    case G57_MEMORY_PURGE: return change_state(c, in[0], in[1], a.scalarOutput[0]);
    case G57_HEAP_CREATE:
        e = make_heap(c, read<g57_heap>(a), handle);
        if (e == Error::Ok) a.scalarOutput[0] = handle;
        return e;
    case G57_QUEUE_CREATE:
    case G57_TIMELINE_CREATE:
        e = call == G57_QUEUE_CREATE ? make_queue(c, in[0], two) : make_timeline(c, two);
        if (e == Error::Ok) a.scalarOutput[0] = two[0], a.scalarOutput[1] = two[1];
        return e;
    case G57_TIMELINE_EVENT: return make_event_timeline(c, in[0], a.scalarOutput[0]);
    case G57_SIGNAL: return signal(c, in[0], in[1]);
    case G57_FREE: return free_handle(c, in[0]);
    case G57_SUBMIT:
        return a.structureInputDescriptor ? submit_large(c, a.structureInputDescriptor, a.scalarOutput[0])
                                          : submit(c, a.structureInput, a.structureInputSize, a.scalarOutput[0]);
    case G57_WAIT: return wait(c, read<g57_wait>(a));
    default: return Error::BadArgument;
    }
}

/* IOKit keeps the client while a call runs */
IOReturn call(void *self, uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *) noexcept {
    if (!a) return kIOReturnBadArgument;
    Client &client = client_of(self);
    if (client.task != kpi_current_task()) return kIOReturnNotPrivileged;
    Error e = allowed(client.rights, selector);
    if (e != Error::Ok) return answer(e);
    if (a->asyncWakePort || !fits(kShapes[selector], *a)) return kIOReturnBadArgument;
    for (uint32_t i = 0u; i < a->scalarOutputCount; ++i)
        a->scalarOutput[i] = 0u;
    if (a->structureOutputSize) mem_zero(a->structureOutput, a->structureOutputSize);
    if (!client.connection) {
        g57_counters now{};
        read_counters(now);
        write(*a, now);
        return kIOReturnSuccess;
    }
    if (!come_in(*client.connection)) return kIOReturnNotOpen;
    e = dispatch(*client.connection, selector, *a);
    go_out(*client.connection);
    return answer(e);
}

/* ---- The client ---- */

IOReturn close(void *self) noexcept {
    if (KernelConnection *const c = client_of(self).connection) shut(*c);
    return kpi_IOService_terminate(static_cast<IOService *>(self), 0u) ? kIOReturnSuccess : kIOReturnError;
}
void destroy(void *self) noexcept {
    if (KernelConnection *const c = client_of(self).connection) shut(*c), drop_connection(*c);
    reinterpret_cast<void (*)(void *)>(kpi_vtable_IOUserClient[2 + kpi::kSlotDtorD1])(self);
    kpi_IOFreeData(self, g_classes.client_bytes + sizeof(Client));
}

/* A program that may not have what it asks for gets nothing, and not something less */
bool may_open(task_t task, void *security, uint32_t type) noexcept {
    if (type == G57_DRAW) return true;
    if (type == G57_MEASURE) return kpi_IOUserClient_clientHasPrivilege(security, "root") == kIOReturnSuccess;
    const uint32_t user = kpi_kauth_getuid();
    return (user == 0u || user == kWindowServer) && reinterpret_cast<bool (*)(task_t, const char *)>(G57_TASK_HAS_ENTITLEMENT)(task, kDisplayRight);
}
IOReturn open(void *self, task_t task, void *security, uint32_t type, OSDictionary *properties, IOUserClient **out) noexcept {
    if (!out) return kIOReturnBadArgument;
    *out = nullptr;
    if (self != g_classes.published || (type != G57_DRAW && type != G57_DISPLAY && type != G57_MEASURE)) return kIOReturnUnsupported;
    if (!task || task != kpi_current_task() || !may_open(task, security, type)) return kIOReturnNotPrivileged;
    auto *const node = static_cast<IOService *>(g_driver->os.allocate(g_classes.client_bytes + sizeof(Client)));
    if (!node) return kIOReturnNoMemory;
    kpi_IOUserClient_ctor(node, g_classes.client.as_meta());
    install_vptr(node, g_classes.client_slots);
    kpi_OSMetaClass_instanceConstructed(g_classes.client.as_meta());
    Client &client = client_of(node);
    client.task = task, client.rights = type;
    IOReturn result = kIOReturnError;
    /* Our locks are our own. IOKit's would make every call wait while one sleeps in G57_WAIT */
    if (kpi_IOUserClient_initWithTask4(node, task, security, type, properties) && kpi_IORegistryEntry_setPropBool(node, "IOUserClientDefaultLocking", false)) {
        Error e = Error::Ok;
        if (type != G57_MEASURE) client.connection = new_connection(task, type, e);
        if (e != Error::Ok) {
            result = answer(e);
        } else if (kpi_IOService_attach(node, g_classes.published)) {
            if (kpi_IOService_start(node, g_classes.published)) {
                *out = reinterpret_cast<IOUserClient *>(node);
                return kIOReturnSuccess;
            }
            kpi_IOService_detach(node, g_classes.published);
        }
    }
    g_driver->os.log("[ASTRO-G57] a program gets no connection: %x\n", uint32_t(result));
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(node));
    return result;
}
IOReturn open_basic(void *self, task_t task, void *security, uint32_t type, IOUserClient **out) noexcept {
    return open(self, task, security, type, nullptr, out);
}

OSObject *no_object(const OSMetaClass *) noexcept { return nullptr; }
const OSMetaClass *service_class(const void *) noexcept { return g_classes.service.as_meta(); }
const OSMetaClass *client_class(const void *) noexcept { return g_classes.client.as_meta(); }
void stays(void *) noexcept {}

/* ---- Last references ---- */

void destroy_queue(KernelQueue &q) noexcept {
    auto &d = *g_driver;
    KernelConnection &c = *q.connection;
    hide(q.page);
    if (q.charged) d.scheduler.discharge(*c.connection.account, kObjectCost);
    d.os.release(&q, sizeof(KernelQueue));
    (void)__atomic_fetch_sub(&d.objects, 1u, __ATOMIC_RELAXED);
    drop_connection(c);
}
void destroy_timeline(KernelTimeline &t) noexcept {
    auto &d = *g_driver;
    KernelConnection &c = *t.connection;
    if (t.timeline.copy) {
        d.os.lock(c.lock);
        c.used[t.place / 64u] &= ~(1ull << t.place % 64u);
        d.os.unlock(c.lock);
    }
    d.scheduler.event_close(t.timeline);
    if (t.charged) d.scheduler.discharge(*c.connection.account, kObjectCost);
    d.os.release(&t, sizeof(KernelTimeline));
    (void)__atomic_fetch_sub(&d.objects, 1u, __ATOMIC_RELAXED);
    drop_connection(c);
}

} // namespace

void drop_connection(KernelConnection &c) noexcept {
    if (__atomic_fetch_sub(&c.references, 1u, __ATOMIC_ACQ_REL) != 1u) return;
    auto &os = g_driver->os;
    hide(c.values);
    free_handles(os, c.handles);
    reinterpret_cast<void (*)(task_t)>(G57_TASK_DEALLOCATE)(reinterpret_cast<task_t>(c.connection.task));
    c.~KernelConnection();
    os.release(&c, sizeof(KernelConnection));
}
uint64_t KernelOs::event_value(void *event) noexcept { return reinterpret_cast<uint64_t (*)(const void *)>(G57_EVENT_VALUE)(event); }
void KernelOs::event_signal(void *event, uint64_t value) noexcept { reinterpret_cast<void (*)(void *, uint64_t)>(G57_EVENT_SIGNAL)(event, value); }
bool KernelOs::event_listen(void *event, uint64_t value) noexcept {
    using Moved = void (*)(OSObject *, void *, uint64_t, uint64_t) noexcept;
    return !reinterpret_cast<IOReturn (*)(void *, void *, uint64_t, uint64_t, OSObject *, Moved)>(G57_EVENT_NOTIFY)(event, g_driver->listener, value, 0u, nullptr, moved);
}
void KernelOs::event_release(void *event) noexcept { kpi_OSObject_release(static_cast<const OSObject *>(event)); }

void KernelOs::connection_gone(Connection &c) noexcept { drop_connection(reinterpret_cast<KernelConnection &>(c)); }
void KernelOs::destroy(Object &o) noexcept {
    switch (o.kind) {
    case Kind::Memory: return destroy_memory(reinterpret_cast<KernelMemory &>(o));
    case Kind::Heap: return destroy_heap(reinterpret_cast<KernelHeap &>(o));
    case Kind::Queue: return destroy_queue(reinterpret_cast<KernelQueue &>(o));
    case Kind::Timeline: return destroy_timeline(reinterpret_cast<KernelTimeline &>(o));
    case Kind::None: break;
    }
}

/* ---- The service ---- */

/* Metal looks for services of class IOAccelerator, which adds nothing to IOService, and then for the two names. Nothing of Apple's GPU family is behind it */
bool publish_service() noexcept {
    auto &g = g_classes;
    const uint32_t bytes = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOAccelerator), client = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOUserClient);
    IOService *const resources = kpi_IOService_getResourceService();
    if (!resources || !bytes || bytes > 0x1000u || !client || client > 0x1000u) return false;
    g.client_bytes = (client + 15u) & ~15u;
    void *const mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit"); /* a new class has to belong to a kext that macOS knows */
    if (!mod) return false;
    const bool classes = g.service.init(kService, &kpi_gMetaClass_IOAccelerator, bytes, no_object) &&
                         g.client.init(kClient, &kpi_gMetaClass_IOUserClient, g.client_bytes + uint32_t(sizeof(Client)), no_object);
    if (kpi_OSMetaClass_postModLoad(mod) || !classes) return false;
    uint64_t *const slots = clone_vtable(kpi_vtable_IOAccelerator, kpi::kVtableSlotsIOAccelerator);
    g.client_slots = clone_vtable(kpi_vtable_IOUserClient, kpi::kVtableSlotsIOUserClient);
    auto *const service = slots && g.client_slots ? static_cast<IOService *>(g_driver->os.allocate(bytes)) : nullptr;
    if (!service) return false;
    set_vslot(slots, kpi::kSlotDtorD1, stays);
    set_vslot(slots, kpi::kSlotDtorD0, stays);
    set_vslot(slots, kpi::kSlotGetMetaClass, service_class);
    set_vslot(slots, kpi::kSlotNewUserClient4, open_basic);
    set_vslot(slots, kpi::kSlotNewUserClient5, open);
    set_vslot(g.client_slots, kpi::kSlotDtorD0, destroy);
    set_vslot(g.client_slots, kpi::kSlotGetMetaClass, client_class);
    set_vslot(g.client_slots, kpi::kSlotUCClientClose, close);
    set_vslot(g.client_slots, kpi::kSlotUCExternalMethod, call);
    kpi_IOAccelerator_ctor(service, g.service.as_meta());
    install_vptr(service, slots);
    kpi_OSMetaClass_instanceConstructed(g.service.as_meta());
    if (!kpi_IOService_init(service, nullptr)) return false;
    kpi_IORegistryEntry_setName(service, kService, nullptr);
    kpi_IORegistryEntry_setPropStr(service, "IOClass", kService);
    kpi_IORegistryEntry_setPropStr(service, "IOUserClientClass", kClient);
    kpi_IORegistryEntry_setPropStr(service, "IOMatchCategory", "IOAccelerator");
    kpi_IORegistryEntry_setPropStr(service, "model", "Arm Mali-G57");
    kpi_IORegistryEntry_setPropU64(service, "IOAccelRevision", 2u, 32u); /* CoreDisplay asks for it */
    kpi_IORegistryEntry_setPropU64(service, "GPUCoreCount", uint64_t(__builtin_popcount(g_driver->info.cores)), 32u);
    if (uint32_t metal = 0u; kpi_PE_parse_boot_argn("astro_metal", &metal, sizeof(metal)) && metal == 1u) {
        kpi_IORegistryEntry_setPropStr(service, "MetalPluginName", "AstroG57Metal");
        kpi_IORegistryEntry_setPropStr(service, "MetalPluginClassName", "AstroG57Device");
    }
    if (!kpi_IOService_attach(service, resources)) return false;
    g.published = service;
    if (!kpi_IOService_start(service, resources)) return false;
    kpi_IOService_registerService(service, 0u);
    return true;
}

} // namespace astro::g57
