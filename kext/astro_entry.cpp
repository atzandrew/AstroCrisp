// SPDX-License-Identifier: MIT
/* AstroCrisp's own drivers in macOS's kernel. After Malum's rk3588_entry.cpp: build_malum_kext.py puts a call to the first
 * function in the place of bsd_init()'s call to IOFindBSDRoot(), and wants the other names as well. */
#include "astro_display.hpp"
#include "astro_gpu.hpp"
#include "astro_net.hpp"
#include "astro_touch.hpp"
#include "netdisk.hpp"
#include "nvram_controller.hpp"
#include "trap_census.hpp"
#include "vma2_kpi.hpp"

/* For the EL1 shim, which reads it from the first word of the kext's data: nothing switched on */
__attribute__((
    used, section(".data.malum_trap_abi"))) constinit malum::trap_census::Abi malum_trap_census_abi = [] {
    malum::trap_census::Abi abi{};
    abi.magic = malum::trap_census::kAbiMagic;
    return abi;
}();

extern "C" int malum_pi5_before_find_bsd_root(char *name, unsigned int name_size, uint32_t *device,
                                              uint32_t *flags) {
    if (astro::start_network()) malum::netdisk::start(); /* all say themselves what is wrong */
    (void)astro::start_display();
    (void)astro::start_gpu();
    (void)astro::start_touch();
    (void)malum::nvram::register_controller(); /* mobileactivationd ends without it; in memory only */
    const int error = kpi_IOFindBSDRoot(name, name_size, device, flags);
    malum::netdisk::root_device_resolved();
    return error;
}

/* kern.hv_vmm_present: what the kernel itself would have answered */
extern "C" int malum_hv_vmm_present_hook(void *oid, void *, int, void *request) {
    uint32_t set = 0u;
    (void)kpi_PE_get_default("vmm-present", &set, sizeof(set));
    int present = set != 0u;
    return kpi_sysctl_handle_int(oid, &present, 0, request);
}

extern "C" void malum_halt_hook(uint32_t) {
    uint64_t daif = 0u;
    __asm__ volatile("mrs %0, daif" : "=r"(daif));
    if (daif & 0x80u) return; /* after a panic: a lock may never be free */
    malum::netdisk::quiesce();
}
