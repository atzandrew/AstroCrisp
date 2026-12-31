/* The EL2 stub's side of sharing the USB port with macOS's driver (kext/astro_usb.cpp). While the driver has it, the stub does not touch the
 * controller. It only puts the console's text into the ring, and wakes the driver with the port's own interrupt, which the GIC lets anybody
 * set. It takes the port back when macOS panics, when the watchdog gets no more food, and when the driver does not answer any more. */
#ifndef ASTRO_USB_OWNER_H
#define ASTRO_USB_OWNER_H
#define USB_ANSWERS_IN 3u /* seconds */

static struct {
    uint32_t waits, passes;
    uint64_t asked;
} usb_alive;

static void tell_usb_driver(void) {
    if (usb.owner != USB_DRIVER) return;
    __asm__ volatile("dsb sy");
    *(volatile uint32_t *)(uintptr_t)(GICD_PA + 0x200u + USB_INTERRUPT / 32u * 4u) = 1u << USB_INTERRUPT % 32u;
}

static void usb_back(const char *why) {
    if (usb.owner != USB_DRIVER) return;
    usb_seize(USB_STUB, READ(cntfrq_el0));
    log_puts("\n" TAG "USB is the stub's again: ");
    log_puts(why);
    log_puts("\n");
}

/* Once per second the driver has to show that it is there. The interrupt for that is the same as for everything else, so this tries it, too */
static void poll_usb(void) {
    const uint64_t now = ticks(), hz = READ(cntfrq_el0);
    if (usb.owner != USB_DRIVER) {
        usb_poll(now, hz);
        return;
    }
    if (usb_alive.waits && usb.passes != usb_alive.passes) usb_alive.waits = 0;
    if (usb_alive.waits) {
        if (now - usb_alive.asked > USB_ANSWERS_IN * hz) usb_back("the driver does not answer");
    } else if (now - usb_alive.asked > hz) {
        usb_alive.passes = usb.passes, usb_alive.asked = now, usb_alive.waits = 1;
        tell_usb_driver();
    }
}

static uint32_t usb_call(uint64_t what) {
    if (what == USB_TAKE) {
        usb_alive.waits = 0, usb_alive.asked = ticks();
        return usb_take(USB_DRIVER);
    }
    if (what == USB_GIVE) usb_back("the driver gives it back");
    return usb.owner == USB_STUB;
}
#endif
