// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

/* Interrupts from the chip's pins. All of them share one line to the interrupt controller, so there is one driver for them */
namespace astro::eint {

enum class Trigger { low, high, falling, rising };
using Handler = void (*)(void *context); /* in interrupt context: it may only wake a thread */

/* Takes a pin, which has to be an input already. It stays silent until arm(). False if the pin is taken or there are no such interrupts */
bool attach(uint32_t pin, Trigger trigger, Handler handler, void *context) noexcept;

/* Once the pin has fired it is silent again, until its driver has done its work and calls this */
void arm(uint32_t pin) noexcept;

/* The same for a pin with two states that both matter: fires when it is not, or no longer, at `level` */
void arm_change(uint32_t pin, bool level) noexcept;

/* Fires a pin that is armed without the pin's doing, to try the way to its driver. Only for a pin that is attached.
 * It may fire a second time */
void raise(uint32_t pin) noexcept;

bool level(uint32_t pin) noexcept; /* only for a pin that is attached */

} // namespace astro::eint
