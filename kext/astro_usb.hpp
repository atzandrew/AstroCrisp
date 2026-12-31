// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

/* The controller of the USB port, for astro_net.cpp. The EL2 stub has it first; this takes it over, if `astro_usb=0` is not in the boot arguments. */
namespace astro::usb_port {

/* Whether this driver is to have the port. Then nothing else in the kext may take the port's interrupt */
bool wanted() noexcept;
/* `area`: where the rings of boot/net.h are mapped. False as long as there is no interrupt: ask again. Allocates all that is ever needed */
bool prepare(uintptr_t area) noexcept;
/* Asks the stub. Again, if this is false: it does not hand the port over in the middle of a control transfer */
bool take() noexcept;
/* Also false when the stub has taken it back */
bool ours() noexcept;
/* Whether a computer uses the phone as its USB device. True as well while the stub has the port, as this driver does not know then */
bool used_by_computer() noexcept;

/* These need the lock of astro_net.cpp, and the port. pass() does everything, and says whether it has to be called again;
 * frames() only does what the network needs */
bool pass() noexcept;
void frames() noexcept;

/* For the worker: take a ticket, work until nothing is left, then sleep. What has happened in between ends the sleep at once */
uint32_t ticket() noexcept;
void sleep(uint32_t ticket) noexcept;

/* The startup disk's requests and answers also come over this port. Its driver says when one goes out and when one arrives, and look() logs how
 * long the longest one took, a few times after the port has changed hands, and what the controller looks like if there is no answer */
void disk_asked() noexcept;
void disk_answered() noexcept;
void look() noexcept;

} // namespace astro::usb_port
