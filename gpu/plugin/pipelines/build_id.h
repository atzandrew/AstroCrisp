/* SPDX-License-Identifier: MIT */
/* What tells this build of the driver from every other one: the linker's own number for the program file that this code is in (LC_UUID; a GNU build id elsewhere).
 * It follows from the content. False: the file has none */
#pragma once
#include <stdbool.h>
#include <stdint.h>
bool g57m_build_id(uint8_t to[32]);
