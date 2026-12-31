// SPDX-License-Identifier: MIT
/* The tiler's memory. On the Mali-G57 it is one range of addresses for each program, which the tiler fills from its start. Only what it has
 * reached has memory: a job that runs into a page that is not there waits, gets the next piece, and goes on (gpu_jobs.hpp). So it is in
 * Linux's panfrost, too. The calls are Malum's for the Mali-G610, whose firmware wants a chain of chunks instead. */
#include "astro_heap.hpp"
#include "platform_helpers.hpp"
#include "rk3588_graphics_kpi.hpp"
#include "rk3588_mali_heap.hpp"

namespace malum::rk3588_mali {
IOLock *vm_lock() noexcept; /* these are in astro_vm.cpp */
bool client_is_closing(uintptr_t owner) noexcept;
bool submission_active_locked(uintptr_t owner) noexcept;
bool vm_try_reserve_bytes_locked(uintptr_t owner, uint64_t bytes, bool allow_spare) noexcept;
void vm_release_bytes_locked(uintptr_t owner, uint64_t bytes) noexcept;
bool vm_map_md_range_locked(uintptr_t owner, IOMemoryDescriptor *md, uint64_t bo_offset, uint64_t va, uint64_t bytes, bool wr, bool ex, bool nc,
                            bool running) noexcept;
void as1_client_unmap_range(uintptr_t owner, uint64_t va, uint64_t bytes) noexcept;
void quarantine_chunk_locked(uintptr_t owner, IOBufferMemoryDescriptor *chunk) noexcept;
DeviceDone revoke_client(uintptr_t owner) noexcept;

namespace {

constexpr uint64_t kFrom = 1ull << 32; /* Mesa's own addresses for this GPU end below */
constexpr uint32_t kHandle = 1u;       /* a program has one */

struct Heap {
    uintptr_t owner;
    uint32_t piece, most;
    IOBufferMemoryDescriptor *pieces[MALUM_MALI_HEAP_MAX_CHUNKS];
};
Heap *g_heaps[64]; /* with vm_lock(), as many as client_limit() */

Heap **find(uintptr_t owner) noexcept {
    for (auto &h : g_heaps)
        if (owner ? h && h->owner == owner : !h) return &h;
    return nullptr;
}

/* With the lock, which it gives away for a while. The heap stays: only a call of its own program ends it, and that comes after this one */
bool add(Heap &h, uint32_t n) noexcept {
    if (!vm_try_reserve_bytes_locked(h.owner, h.piece, true)) return false;
    kpi_IOLockUnlock(vm_lock());
    auto *const d = make_pages(h.piece);
    kpi_IOLockLock(vm_lock());
    if (d && vm_map_md_range_locked(h.owner, reinterpret_cast<IOMemoryDescriptor *>(d), 0u, kFrom + uint64_t(n) * h.piece, h.piece, true, false, false, false)) {
        h.pieces[n] = d;
        return true;
    }
    if (d && client_is_closing(h.owner)) { /* the GPU may still reach a part of it */
        quarantine_chunk_locked(h.owner, d);
        return false;
    }
    if (d) release_pages(d);
    vm_release_bytes_locked(h.owner, h.piece);
    return false;
}

/* The GPU cannot reach it any more */
void end(Heap **at) noexcept {
    Heap *const h = *at;
    for (auto *d : h->pieces) {
        if (!d) continue;
        release_pages(d);
        vm_release_bytes_locked(h->owner, h->piece);
    }
    kpi_IOFreeData(h, sizeof(*h));
    *at = nullptr;
}

} // namespace

void release_pages(IOBufferMemoryDescriptor *d) noexcept {
    (void)kpi_IOGeneralMemoryDescriptor_complete(reinterpret_cast<IOMemoryDescriptor *>(d), kIODirectionInOut);
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(d));
}

IOBufferMemoryDescriptor *make_pages(uint32_t bytes) noexcept {
    auto *const d = kpi_IOBufferMemoryDescriptor_withOptions(kIODirectionInOut, bytes, kHostPageSize);
    if (!d) return nullptr;
    if (kpi_IOGeneralMemoryDescriptor_prepare(reinterpret_cast<IOMemoryDescriptor *>(d), kIODirectionInOut)) {
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(d));
        return nullptr;
    }
    void *const cpu = kpi_IOBufferMemoryDescriptor_getBytesNoCopy(d);
    if (!cpu) {
        release_pages(d);
        return nullptr;
    }
    mem_zero(cpu, bytes);
    cpu_cache_clean_inv(cpu, bytes);
    return d;
}

IOReturn create_tiler_heap(uintptr_t owner, uint32_t piece, uint32_t now, uint32_t most, uint32_t, HeapCreateOut &out) noexcept {
    if (piece < MALUM_MALI_HEAP_MIN_CHUNK || piece > MALUM_MALI_HEAP_MAX_CHUNK || piece % kHostPageSize || !most || most > MALUM_MALI_HEAP_MAX_CHUNKS || now > most)
        return kIOReturnBadArgument;
    auto *const h = static_cast<Heap *>(kpi_IOMallocData(sizeof(Heap)));
    if (!h) return kIOReturnNoMemory;
    mem_zero(h, sizeof(*h));
    h->owner = owner, h->piece = piece, h->most = most;
    platform::ScopedIoLock guard(vm_lock());
    Heap **const at = find(0u);
    if (!at || find(owner) || client_is_closing(owner) || submission_active_locked(owner)) {
        kpi_IOFreeData(h, sizeof(*h));
        return at ? kIOReturnBusy : kIOReturnNoMemory;
    }
    *at = h;
    for (uint32_t n = 0u; n < now; ++n) {
        if (add(*h, n)) continue;
        as1_client_unmap_range(owner, kFrom, uint64_t(n) * piece);
        if (revoke_client(owner)) end(at); /* or else it goes with the program */
        return kIOReturnNoMemory;
    }
    out = {kHandle, kFrom, kFrom};
    return kIOReturnSuccess;
}

IOReturn destroy_tiler_heap(uintptr_t owner, uint32_t handle) noexcept {
    platform::ScopedIoLock guard(vm_lock());
    Heap **const at = find(owner);
    if (!at || handle != kHandle) return kIOReturnNotFound;
    if (submission_active_locked(owner)) return kIOReturnBusy;
    as1_client_unmap_range(owner, kFrom, uint64_t((*at)->most) * (*at)->piece);
    if (!revoke_client(owner)) return kIOReturnIOError;
    end(at);
    return kIOReturnSuccess;
}

/* On the thread that waits for the program's job */
astro::gpu::More grow_tiler_heap(uintptr_t owner, uint64_t va) noexcept {
    using astro::gpu::More;
    platform::ScopedIoLock guard(vm_lock());
    Heap **const at = find(owner);
    if (!at || va < kFrom || (va - kFrom) / (*at)->piece >= (*at)->most || client_is_closing(owner)) return More::No;
    const auto n = uint32_t((va - kFrom) / (*at)->piece);
    if ((*at)->pieces[n]) return More::There;
    return add(**at, n) ? More::New : More::No;
}

void vm_destroy_owner_heaps_locked(uintptr_t owner, DeviceDone done) noexcept {
    Heap **const at = find(owner);
    if (at && done) end(at);
    else if (at) (*at)->owner = UINTPTR_MAX; /* the GPU may still write to it: never given back */
}

} // namespace malum::rk3588_mali
