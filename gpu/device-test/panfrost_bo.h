#pragma once
#include <stdint.h>
/* A GPU buffer, as the Metal plug-in would have one: a number for Malum's render code, and memory for the CPU */
uint32_t bo_new(uint64_t size, void **memory);
/* The same memory again, by that number */
void *bo_memory(uint32_t handle, uint64_t *size);
