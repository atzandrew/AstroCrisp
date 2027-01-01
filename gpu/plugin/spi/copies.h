/* SPDX-License-Identifier: MIT */
/* What encoders/blit.m needs of Metal beyond metal_spi.h */
#pragma once
#include "metal_spi.h"

@protocol MTLCommandEncoder
@end
@protocol MTLBlitCommandEncoder <MTLCommandEncoder>
@end
@protocol MTLBlitCommandEncoderSPI <MTLBlitCommandEncoder>
@end

enum { MTLBlitOptionNone = 0, MTLBlitOptionDepthFromDepthStencil = 1, MTLBlitOptionStencilFromDepthStencil = 2, MTLBlitOptionRowLinearPVRTC = 4 };
