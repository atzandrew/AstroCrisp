/* SPDX-License-Identifier: MIT */
/* A few IOSurfaces for tests: plain memory with a number, also for the stand-in for the kernel. The calls of IOSurface.framework that the plug-in makes, and one of
 * our own to make them */
#pragma once
#include "metal_spi.h"
struct fake_plane { uint32_t width, height, bytes_per_element, row_bytes /* 0: as is usual, a multiple of 64 */, offset; };
IOSurfaceRef fake_surface_make(uint32_t format, const struct fake_plane *plane, unsigned planes);
unsigned fake_surface_uses(IOSurfaceRef s, bool writes); /* submissions that had it so far */
bool fake_surface_in_use(IOSurfaceRef s);                /* by the GPU, now */

void *CFRetain(const void *o);
void CFRelease(const void *o);
IOSurfaceRef IOSurfaceLookup(uint32_t id);
uint32_t IOSurfaceGetID(IOSurfaceRef s);
size_t IOSurfaceGetWidth(IOSurfaceRef s);
size_t IOSurfaceGetHeight(IOSurfaceRef s);
size_t IOSurfaceGetBytesPerRow(IOSurfaceRef s);
size_t IOSurfaceGetBytesPerElement(IOSurfaceRef s);
size_t IOSurfaceGetAllocSize(IOSurfaceRef s);
size_t IOSurfaceGetPlaneCount(IOSurfaceRef s);
size_t IOSurfaceGetWidthOfPlane(IOSurfaceRef s, size_t p);
size_t IOSurfaceGetHeightOfPlane(IOSurfaceRef s, size_t p);
size_t IOSurfaceGetBytesPerRowOfPlane(IOSurfaceRef s, size_t p);
size_t IOSurfaceGetBytesPerElementOfPlane(IOSurfaceRef s, size_t p);
size_t IOSurfaceGetOffsetOfPlane(IOSurfaceRef s, size_t p);
void *IOSurfaceGetBaseAddress(IOSurfaceRef s);
void *IOSurfaceGetBaseAddressOfPlane(IOSurfaceRef s, size_t p);
uint32_t IOSurfaceGetPixelFormat(IOSurfaceRef s);
uint32_t IOSurfaceGetSeed(IOSurfaceRef s);
int IOSurfaceLock(IOSurfaceRef s, uint32_t options, uint32_t *seed);
int IOSurfaceUnlock(IOSurfaceRef s, uint32_t options, uint32_t *seed);
