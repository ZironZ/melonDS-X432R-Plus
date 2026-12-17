// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
namespace melonDS {
// Preserve direct F32-to-RGBA16F stores observed in the GL reference. Values
// already rounded by a half-arithmetic model use packHalf2x16 instead.
inline std::string VulkanHalfStoreFunctions(){return R"(
// Direct F32 stores contain finite source colors or coverage within [0,1].
// Pack their truncated mantissas directly, independently of the rounding
// used by packHalf2x16 after explicitly rounded half-arithmetic stages.
// Match the reference RGBA8 attachment conversion, including zero and the
// hard-cutout midpoint. The color unit truncates to twelve fractional bits
// before rounding to the destination precision, with midpoint ties down.
uint FragmentUNorm8(float value)
{
    uint fixedPoint = uint(clamp(value, 0.0, 1.0) * 4096.0);
    return (fixedPoint * 255u + 2047u) >> 12u;
}
uint PackFragmentUNorm4x8(vec4 color)
{
    return FragmentUNorm8(color.r) | (FragmentUNorm8(color.g) << 8) |
           (FragmentUNorm8(color.b) << 16) | (FragmentUNorm8(color.a) << 24);
}
uint FragmentHalf(float color)
{
    uint value = floatBitsToUint(color);
    uint sign = (value >> 16) & 0x8000u;
    uint magnitude = value & 0x7FFFFFFFu;
    if (magnitude < 0x33800000u) return sign;
    if (magnitude < 0x38800000u)
        return sign | (((magnitude & 0x7FFFFFu) | 0x800000u) >> (126u - (magnitude >> 23)));
    return sign | ((magnitude - 0x38000000u) >> 13);
}
uint PackFragmentHalf(vec2 color)
{
    return FragmentHalf(color.x) | (FragmentHalf(color.y) << 16);
}
)";}
}
