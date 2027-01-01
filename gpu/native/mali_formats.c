/* SPDX-License-Identifier: MIT */
/* Metal's formats: what they are for the hardware, and what it can do with them. Only what Mesa's table for the Mali-G57 says (src/panfrost/lib/pan_format.c) and
 * what OpenGL ES, whose tests Panfrost passes there, makes use of. The numbers are those of Metal's public headers.
 *
 * Not offered, because the chip has no such form: PVRTC, BC4 to BC7 (and so no BC at all), extended range (XR), 24-bit depth, A1BGR5 (its alpha is at the other end).
 * Shown on the phone (test/native_textures.c): kernels that write sRGB, drawing to RGB9E5. They don't write A8: the value would have to come from the other end of
 * the colour. They have no GBGR422 and BGRG422. ASTC HDR: the chip has it, but no device that we claim to be does. */
#include <stddef.h>

#include "mali_texture.h"
#include "util/format/u_formats.h"

#define MANY (MALI_CAN_SAMPLES | MALI_CAN_RESOLVE)
#define TARGETS (MALI_CAN_SAMPLE | MALI_CAN_FILTER | MALI_CAN_TARGET | MANY)
#define BLENDS MALI_CAN_BLEND
#define ALL (TARGETS | BLENDS | MALI_CAN_WRITE | MALI_CAN_BUFFER)
#define WHOLE (MALI_CAN_SAMPLE | MALI_CAN_TARGET | MALI_CAN_SAMPLES | MALI_CAN_WRITE | MALI_CAN_BUFFER) /* whole numbers: no filter, no blending, no average */
#define DEPTHS TARGETS
#define STENCILS (MALI_CAN_SAMPLE | MALI_CAN_TARGET | MANY)
#define AS_IT_IS {PIPE_SWIZZLE_X, PIPE_SWIZZLE_Y, PIPE_SWIZZLE_Z, PIPE_SWIZZLE_W}
#define PLAIN(f, whole, bytes, abilities, ...) \
    {.pipe = PIPE_FORMAT_##f, .raw = PIPE_FORMAT_##whole, .can = abilities, .block_bytes = bytes, .block_width = 1, .block_height = 1, .swizzle = AS_IT_IS, ##__VA_ARGS__}
#define BLOCKS(f, bytes, width, height, is_srgb) \
    {.pipe = PIPE_FORMAT_##f, .can = MALI_CAN_SAMPLE | MALI_CAN_FILTER, .block_bytes = bytes, .block_width = width, .block_height = height, .swizzle = AS_IT_IS, \
     .srgb = is_srgb, .compressed = true}

static const struct mali_format_info formats[] = {
    [1] = PLAIN(A8_UNORM, R8_UINT, 1, TARGETS | BLENDS), /* A8Unorm */
    [10] = PLAIN(R8_UNORM, R8_UINT, 1, ALL), /* R8Unorm */
    [11] = PLAIN(R8_SRGB, R8_UINT, 1, TARGETS | BLENDS | MALI_CAN_WRITE, .srgb = true), /* R8Unorm_sRGB */
    [12] = PLAIN(R8_SNORM, R8_UINT, 1, ALL), /* R8Snorm */
    [13] = PLAIN(R8_UINT, R8_UINT, 1, WHOLE), /* R8Uint */
    [14] = PLAIN(R8_SINT, R8_UINT, 1, WHOLE), /* R8Sint */
    [20] = PLAIN(R16_UNORM, R16_UINT, 2, ALL), /* R16Unorm */
    [22] = PLAIN(R16_SNORM, R16_UINT, 2, ALL), /* R16Snorm */
    [23] = PLAIN(R16_UINT, R16_UINT, 2, WHOLE), /* R16Uint */
    [24] = PLAIN(R16_SINT, R16_UINT, 2, WHOLE), /* R16Sint */
    [25] = PLAIN(R16_FLOAT, R16_UINT, 2, ALL), /* R16Float */
    [30] = PLAIN(R8G8_UNORM, R16_UINT, 2, ALL), /* RG8Unorm */
    [31] = PLAIN(R8G8_SRGB, R16_UINT, 2, TARGETS | BLENDS | MALI_CAN_WRITE, .srgb = true), /* RG8Unorm_sRGB */
    [32] = PLAIN(R8G8_SNORM, R16_UINT, 2, ALL), /* RG8Snorm */
    [33] = PLAIN(R8G8_UINT, R16_UINT, 2, WHOLE), /* RG8Uint */
    [34] = PLAIN(R8G8_SINT, R16_UINT, 2, WHOLE), /* RG8Sint */
    [40] = PLAIN(B5G6R5_UNORM, R16_UINT, 2, TARGETS | BLENDS), /* B5G6R5Unorm */
    [42] = PLAIN(A4B4G4R4_UNORM, R16_UINT, 2, TARGETS | BLENDS), /* ABGR4Unorm */
    [43] = PLAIN(B5G5R5A1_UNORM, R16_UINT, 2, TARGETS | BLENDS), /* BGR5A1Unorm */
    [53] = PLAIN(R32_UINT, R32_UINT, 4, WHOLE | MALI_CAN_READ_WRITE), /* R32Uint */
    [54] = PLAIN(R32_SINT, R32_UINT, 4, WHOLE | MALI_CAN_READ_WRITE), /* R32Sint */
    [55] = PLAIN(R32_FLOAT, R32_UINT, 4, (ALL & ~MALI_CAN_RESOLVE) | MALI_CAN_READ_WRITE), /* R32Float */
    [60] = PLAIN(R16G16_UNORM, R32_UINT, 4, ALL), /* RG16Unorm */
    [62] = PLAIN(R16G16_SNORM, R32_UINT, 4, ALL), /* RG16Snorm */
    [63] = PLAIN(R16G16_UINT, R32_UINT, 4, WHOLE), /* RG16Uint */
    [64] = PLAIN(R16G16_SINT, R32_UINT, 4, WHOLE), /* RG16Sint */
    [65] = PLAIN(R16G16_FLOAT, R32_UINT, 4, ALL), /* RG16Float */
    [70] = PLAIN(R8G8B8A8_UNORM, R32_UINT, 4, ALL), /* RGBA8Unorm */
    [71] = PLAIN(R8G8B8A8_SRGB, R32_UINT, 4, TARGETS | BLENDS | MALI_CAN_WRITE, .srgb = true), /* RGBA8Unorm_sRGB */
    [72] = PLAIN(R8G8B8A8_SNORM, R32_UINT, 4, ALL), /* RGBA8Snorm */
    [73] = PLAIN(R8G8B8A8_UINT, R32_UINT, 4, WHOLE), /* RGBA8Uint */
    [74] = PLAIN(R8G8B8A8_SINT, R32_UINT, 4, WHOLE), /* RGBA8Sint */
    [80] = PLAIN(B8G8R8A8_UNORM, R32_UINT, 4, ALL), /* BGRA8Unorm */
    [81] = PLAIN(B8G8R8A8_SRGB, R32_UINT, 4, TARGETS | BLENDS | MALI_CAN_WRITE, .srgb = true), /* BGRA8Unorm_sRGB */
    [90] = PLAIN(R10G10B10A2_UNORM, R32_UINT, 4, ALL), /* RGB10A2Unorm */
    [91] = PLAIN(R10G10B10A2_UINT, R32_UINT, 4, WHOLE), /* RGB10A2Uint */
    [92] = PLAIN(R11G11B10_FLOAT, R32_UINT, 4, ALL), /* RG11B10Float */
    [93] = PLAIN(R9G9B9E5_FLOAT, R32_UINT, 4, MALI_CAN_SAMPLE | MALI_CAN_FILTER | MALI_CAN_TARGET), /* RGB9E5Float */
    [94] = PLAIN(B10G10R10A2_UNORM, R32_UINT, 4, ALL), /* BGR10A2Unorm */
    [103] = PLAIN(R32G32_UINT, R32G32_UINT, 8, WHOLE & ~MALI_CAN_SAMPLES), /* RG32Uint */
    [104] = PLAIN(R32G32_SINT, R32G32_UINT, 8, WHOLE & ~MALI_CAN_SAMPLES), /* RG32Sint */
    [105] = PLAIN(R32G32_FLOAT, R32G32_UINT, 8, ALL & ~MANY), /* RG32Float */
    [110] = PLAIN(R16G16B16A16_UNORM, R32G32_UINT, 8, ALL), /* RGBA16Unorm */
    [112] = PLAIN(R16G16B16A16_SNORM, R32G32_UINT, 8, ALL), /* RGBA16Snorm */
    [113] = PLAIN(R16G16B16A16_UINT, R32G32_UINT, 8, WHOLE), /* RGBA16Uint */
    [114] = PLAIN(R16G16B16A16_SINT, R32G32_UINT, 8, WHOLE), /* RGBA16Sint */
    [115] = PLAIN(R16G16B16A16_FLOAT, R32G32_UINT, 8, ALL), /* RGBA16Float */
    [123] = PLAIN(R32G32B32A32_UINT, R32G32B32A32_UINT, 16, WHOLE & ~MALI_CAN_SAMPLES), /* RGBA32Uint */
    [124] = PLAIN(R32G32B32A32_SINT, R32G32B32A32_UINT, 16, WHOLE & ~MALI_CAN_SAMPLES), /* RGBA32Sint */
    [125] = PLAIN(R32G32B32A32_FLOAT, R32G32B32A32_UINT, 16, ALL & ~MANY), /* RGBA32Float */
    [170] = BLOCKS(ETC2_R11_UNORM, 8, 4, 4, false), /* EAC_R11Unorm */
    [172] = BLOCKS(ETC2_R11_SNORM, 8, 4, 4, false), /* EAC_R11Snorm */
    [174] = BLOCKS(ETC2_RG11_UNORM, 16, 4, 4, false), /* EAC_RG11Unorm */
    [176] = BLOCKS(ETC2_RG11_SNORM, 16, 4, 4, false), /* EAC_RG11Snorm */
    [178] = BLOCKS(ETC2_RGBA8, 16, 4, 4, false), /* EAC_RGBA8 */
    [179] = BLOCKS(ETC2_SRGBA8, 16, 4, 4, true), /* EAC_RGBA8_sRGB */
    [180] = BLOCKS(ETC2_RGB8, 8, 4, 4, false), /* ETC2_RGB8 */
    [181] = BLOCKS(ETC2_SRGB8, 8, 4, 4, true), /* ETC2_RGB8_sRGB */
    [182] = BLOCKS(ETC2_RGB8A1, 8, 4, 4, false), /* ETC2_RGB8A1 */
    [183] = BLOCKS(ETC2_SRGB8A1, 8, 4, 4, true), /* ETC2_RGB8A1_sRGB */
    [186] = BLOCKS(ASTC_4x4_SRGB, 16, 4, 4, true), /* ASTC_4x4_sRGB */
    [187] = BLOCKS(ASTC_5x4_SRGB, 16, 5, 4, true), /* ASTC_5x4_sRGB */
    [188] = BLOCKS(ASTC_5x5_SRGB, 16, 5, 5, true), /* ASTC_5x5_sRGB */
    [189] = BLOCKS(ASTC_6x5_SRGB, 16, 6, 5, true), /* ASTC_6x5_sRGB */
    [190] = BLOCKS(ASTC_6x6_SRGB, 16, 6, 6, true), /* ASTC_6x6_sRGB */
    [192] = BLOCKS(ASTC_8x5_SRGB, 16, 8, 5, true), /* ASTC_8x5_sRGB */
    [193] = BLOCKS(ASTC_8x6_SRGB, 16, 8, 6, true), /* ASTC_8x6_sRGB */
    [194] = BLOCKS(ASTC_8x8_SRGB, 16, 8, 8, true), /* ASTC_8x8_sRGB */
    [195] = BLOCKS(ASTC_10x5_SRGB, 16, 10, 5, true), /* ASTC_10x5_sRGB */
    [196] = BLOCKS(ASTC_10x6_SRGB, 16, 10, 6, true), /* ASTC_10x6_sRGB */
    [197] = BLOCKS(ASTC_10x8_SRGB, 16, 10, 8, true), /* ASTC_10x8_sRGB */
    [198] = BLOCKS(ASTC_10x10_SRGB, 16, 10, 10, true), /* ASTC_10x10_sRGB */
    [199] = BLOCKS(ASTC_12x10_SRGB, 16, 12, 10, true), /* ASTC_12x10_sRGB */
    [200] = BLOCKS(ASTC_12x12_SRGB, 16, 12, 12, true), /* ASTC_12x12_sRGB */
    [204] = BLOCKS(ASTC_4x4, 16, 4, 4, false), /* ASTC_4x4_LDR */
    [205] = BLOCKS(ASTC_5x4, 16, 5, 4, false), /* ASTC_5x4_LDR */
    [206] = BLOCKS(ASTC_5x5, 16, 5, 5, false), /* ASTC_5x5_LDR */
    [207] = BLOCKS(ASTC_6x5, 16, 6, 5, false), /* ASTC_6x5_LDR */
    [208] = BLOCKS(ASTC_6x6, 16, 6, 6, false), /* ASTC_6x6_LDR */
    [210] = BLOCKS(ASTC_8x5, 16, 8, 5, false), /* ASTC_8x5_LDR */
    [211] = BLOCKS(ASTC_8x6, 16, 8, 6, false), /* ASTC_8x6_LDR */
    [212] = BLOCKS(ASTC_8x8, 16, 8, 8, false), /* ASTC_8x8_LDR */
    [213] = BLOCKS(ASTC_10x5, 16, 10, 5, false), /* ASTC_10x5_LDR */
    [214] = BLOCKS(ASTC_10x6, 16, 10, 6, false), /* ASTC_10x6_LDR */
    [215] = BLOCKS(ASTC_10x8, 16, 10, 8, false), /* ASTC_10x8_LDR */
    [216] = BLOCKS(ASTC_10x10, 16, 10, 10, false), /* ASTC_10x10_LDR */
    [217] = BLOCKS(ASTC_12x10, 16, 12, 10, false), /* ASTC_12x10_LDR */
    [218] = BLOCKS(ASTC_12x12, 16, 12, 12, false), /* ASTC_12x12_LDR */
    [250] = PLAIN(Z16_UNORM, R16_UINT, 2, DEPTHS, .depth = true), /* Depth16Unorm */
    [252] = PLAIN(Z32_FLOAT, R32_UINT, 4, DEPTHS, .depth = true), /* Depth32Float */
    [253] = PLAIN(S8_UINT, R8_UINT, 1, STENCILS), /* Stencil8 */
    [260] = PLAIN(Z32_FLOAT, R32_UINT, 4, DEPTHS, .depth = true, .stencil = PIPE_FORMAT_S8_UINT), /* Depth32Float_Stencil8 */
    [261] = PLAIN(S8_UINT, R8_UINT, 1, MALI_CAN_SAMPLE), /* X32_Stencil8 */
};
const struct mali_format_info *mali_format_of(uint32_t metal) {
    return metal < sizeof(formats) / sizeof(*formats) && formats[metal].pipe ? &formats[metal] : NULL;
}

/* FloatRGB9E5 is left out until it is shown */
#define V(f) PIPE_FORMAT_##f
static const uint16_t vertex_formats[] = {
    [1] = V(R8G8_UINT), [2] = V(R8G8B8_UINT), [3] = V(R8G8B8A8_UINT), [4] = V(R8G8_SINT), [5] = V(R8G8B8_SINT), [6] = V(R8G8B8A8_SINT),
    [7] = V(R8G8_UNORM), [8] = V(R8G8B8_UNORM), [9] = V(R8G8B8A8_UNORM), [10] = V(R8G8_SNORM), [11] = V(R8G8B8_SNORM), [12] = V(R8G8B8A8_SNORM),
    [13] = V(R16G16_UINT), [14] = V(R16G16B16_UINT), [15] = V(R16G16B16A16_UINT), [16] = V(R16G16_SINT), [17] = V(R16G16B16_SINT),
    [18] = V(R16G16B16A16_SINT), [19] = V(R16G16_UNORM), [20] = V(R16G16B16_UNORM), [21] = V(R16G16B16A16_UNORM), [22] = V(R16G16_SNORM),
    [23] = V(R16G16B16_SNORM), [24] = V(R16G16B16A16_SNORM), [25] = V(R16G16_FLOAT), [26] = V(R16G16B16_FLOAT), [27] = V(R16G16B16A16_FLOAT),
    [28] = V(R32_FLOAT), [29] = V(R32G32_FLOAT), [30] = V(R32G32B32_FLOAT), [31] = V(R32G32B32A32_FLOAT), [32] = V(R32_SINT), [33] = V(R32G32_SINT),
    [34] = V(R32G32B32_SINT), [35] = V(R32G32B32A32_SINT), [36] = V(R32_UINT), [37] = V(R32G32_UINT), [38] = V(R32G32B32_UINT),
    [39] = V(R32G32B32A32_UINT), [40] = V(R10G10B10A2_SNORM), [41] = V(R10G10B10A2_UNORM), [42] = V(B8G8R8A8_UNORM), [45] = V(R8_UINT),
    [46] = V(R8_SINT), [47] = V(R8_UNORM), [48] = V(R8_SNORM), [49] = V(R16_UINT), [50] = V(R16_SINT), [51] = V(R16_UNORM), [52] = V(R16_SNORM),
    [53] = V(R16_FLOAT), [54] = V(R11G11B10_FLOAT),
};
uint32_t mali_vertex_format(uint32_t metal) { return metal < sizeof(vertex_formats) / sizeof(*vertex_formats) ? vertex_formats[metal] : 0; }
