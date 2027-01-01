// SPDX-License-Identifier: MIT
/* AstroCrisp's own drivers in macOS's kernel. After Malum's rk3588_entry.cpp: build_malum_kext.py puts a call to the first
 * function in the place of bsd_init()'s call to IOFindBSDRoot(), and wants the other names as well. */
#include "astro_backlight.hpp"
#include "astro_battery.hpp"
#include "astro_display.hpp"
#include "astro_gpu.hpp"
#include "astro_net.hpp"
#include "astro_panic.hpp"
#include "astro_pwrap.hpp"
#include "astro_rtc.hpp"
#include "astro_side.hpp"
#include "astro_sound.hpp"
#include "astro_thermal.hpp"
#include "astro_touch.hpp"
#include "astro_ufs.hpp"
#include "astro_watchdog.hpp"
#include "astro_wlan.hpp"
#include "g57/g57_driver.hpp"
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
    (void)astro::start_panic_notice(); /* before anything takes hardware from the EL2 stub */
    (void)astro::start_rtc();
    (void)astro::start_watchdog();
    if (astro::start_network()) malum::netdisk::start(); /* all say themselves what is wrong */
    if (astro::start_display()) (void)astro::start_backlight();
    (void)astro::start_gpu();   /* astro_gpu=1 */
    (void)astro::prepare_g57(); /* astro_gpu=2 */
    (void)astro::start_touch();
    (void)astro::start_wlan();
    (void)astro::start_side_keys();
    (void)astro::start_battery();
    (void)astro::start_sound();
    (void)astro::start_thermal();
    (void)astro::start_g57();
    (void)malum::nvram::register_controller(); /* mobileactivationd ends without it; in memory only */
    uint32_t from_ufs = 0u;
    if (kpi_PE_parse_boot_argn("astro_ufs_root", &from_ufs, sizeof(from_ufs)) && from_ufs == 1u) (void)astro::start_ufs();
    const int error = kpi_IOFindBSDRoot(name, name_size, device, flags);
    malum::netdisk::root_device_resolved();
    (void)astro::start_ufs(); /* after the root: its disk gets a number behind those of the startup disk */
    return error;
}

/* kern.hv_vmm_present: what the kernel itself would have answered */
extern "C" int malum_hv_vmm_present_hook(void *oid, void *, int, void *request) {
    uint32_t set = 0u;
    (void)kpi_PE_get_default("vmm-present", &set, sizeof(set));
    int present = set != 0u;
    return kpi_sysctl_handle_int(oid, &present, 0, request);
}

/* The last that macOS does before it asks the firmware to restart or to switch off. That does not switch the Astro off, so the PMIC has to. If
 * the board keeps its power, the EL2 stub restarts it */
extern "C" void malum_halt_hook(uint32_t restart) {
    uint64_t daif = 0u;
    __asm__ volatile("mrs %0, daif" : "=r"(daif));
    if (daif & 0x80u) return; /* after a panic: a lock may never be free */
    astro::stop_g57();
    malum::netdisk::quiesce();
    astro::save_ufs();
    if (!restart) astro::pmic::switch_off();
}
