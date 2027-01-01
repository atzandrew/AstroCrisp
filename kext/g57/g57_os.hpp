// SPDX-License-Identifier: MIT
/* The kernel's Os for the parts of this driver (what each function has to do is in g57_types.hpp), and what the macOS side keeps behind its objects. */
#pragma once
#include "g57_objects.hpp"
#include "vma2_kpi.hpp"

namespace astro::g57 {

/* IOKit's lock. It can't be made without memory, so whoever owns one asks good() before use */
struct KernelLock {
    malum::IOLock *lock = kpi_IOLockAlloc();
    KernelLock() noexcept = default;
    ~KernelLock() noexcept {
        if (lock) kpi_IOLockFree(lock);
    }
    KernelLock(const KernelLock &) = delete;
    KernelLock &operator=(const KernelLock &) = delete;
    bool good() const noexcept { return lock != nullptr; }
};

/* Without state of its own: what it needs is the driver's (g57_driver.cpp), of which there is one */
struct KernelOs {
    using Lock = KernelLock;
    void lock(Lock &l) noexcept { kpi_IOLockLock(l.lock); }
    void unlock(Lock &l) noexcept { kpi_IOLockUnlock(l.lock); }

    uint64_t now() noexcept { return malum::now_usec(); }
    void delay(uint32_t us) noexcept { kpi_IODelay(us); }
    bool until(uint32_t raw, uint32_t bits, uint32_t us) noexcept;
    bool power(bool on) noexcept;
    void busy(bool on) noexcept;

    Woken sleep(const void *on, Lock &l, uint64_t until_us) noexcept;
    void wake(const void *on) noexcept { (void)kpi_thread_wakeup_prim(const_cast<void *>(on), false, malum::kThreadAwakened); }
    void wake_gpu() noexcept;
    void wake_finisher() noexcept;
    void wake_grower() noexcept;

    void *allocate(uint64_t bytes) noexcept;
    void release(void *p, uint64_t bytes) noexcept { kpi_IOFreeData(p, bytes); }
    bool table_page(TablePage &p) noexcept;
    void release_table_page(const TablePage &p) noexcept;
    bool heap_piece(Heap &h, uint32_t n, uint64_t (&pages)[128]) noexcept;

    void clean(Memory &m, uint64_t offset, uint64_t bytes) noexcept;
    void forget(Memory &m, uint64_t offset, uint64_t bytes) noexcept;
    void surface_begins(SurfaceUse &u) noexcept;
    void surface_ends(SurfaceUse &u, bool good) noexcept;

    uint64_t event_value(void *event) noexcept;
    void event_signal(void *event, uint64_t value) noexcept;
    bool event_listen(void *event, uint64_t value) noexcept;
    void event_release(void *event) noexcept;

    void destroy(Object &o) noexcept;
    void retired(Range &r) noexcept;
    void connection_gone(Connection &c) noexcept;

    /* A program can make errors without end, so only so many lines at a time */
    bool may_log() noexcept;
    template <class... A> void log(const char *format, A... a) noexcept {
        if (may_log()) malum::klog(format, a...);
    }
};

} // namespace astro::g57
