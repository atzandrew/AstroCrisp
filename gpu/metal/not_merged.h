/* Calls of pull request 107 that Malum's merged kernel driver does not have. It answers kIOReturnUnsupported, and the plug-in goes on
 * without: the kernel shows WindowServer's surfaces, and an application's own memory is copied. */
#pragma once
enum { MALUM_MALI_MAP_PLANE0 = 0xF00, MALUM_MALI_BO_IMPORT_MEMORY = 0x119 };
