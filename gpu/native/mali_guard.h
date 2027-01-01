/* SPDX-License-Identifier: MIT */
/* Mesa and LLVM check themselves, and end the program if something is wrong. Here that only ends the compilation: the function is refused, with the check that
 * failed, and the program goes on. What the compiler had taken by then is lost: some megabytes, once for such a function. */
#pragma once
#include <stdbool.h>
#include <stddef.h>

/* Calls f(context). False: a check failed in it, 'why' says which. What 'f' was writing to may be half done, so nobody may look at it or free it */
bool mali_guarded(void (*f)(void *), void *context, char *why, size_t size);
