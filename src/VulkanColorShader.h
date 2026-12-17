// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace melonDS
{

// Packed RGB6 color and native DS effect rounding, shared by capture and LCD output.
inline constexpr const char* VulkanColorShader = R"(
const uvec3 RGB6Shift = uvec3(0u, 8u, 16u);

uint packed(uvec3 rgb, uvec3 shifts)
{
    rgb <<= shifts;
    return rgb.r | rgb.g | rgb.b;
}

uvec3 rgb6(uint color)
{
    return (uvec3(color) >> RGB6Shift) & 63u;
}

const uvec3 RGB555Shift = uvec3(0u,5u,10u);

uint unpack555(uint color)
{
    return packed(((uvec3(color) >> RGB555Shift) & 31u) * 2u, RGB6Shift)
        | ((color & 0x8000u) != 0u ? 0xFF000000u : 0u);
}

uint blend555(uint a, uint b, uint eva, uint evb)
{
    // Same RGB555 rounding and opacity as BlendCaptureColor in GPU_ColorOp.h.
    uint weightA = (a >> 24u) != 0u ? eva : 0u;
    uint weightB = (b >> 24u) != 0u ? evb : 0u;
    uvec3 rgb = min(((rgb6(a) >> 1u) * weightA + (rgb6(b) >> 1u) * weightB + 8u) >> 4u, uvec3(31u));
    return packed(rgb * 2u, RGB6Shift) | ((weightA | weightB) != 0u ? 0xFF000000u : 0u);
}

uint applyEffect(uint first, uint second, uint effect)
{
    uint mode = effect & 7u;
    uint eva = (effect >> 8u) & 31u;
    uint evb = (effect >> 16u) & 31u;
    if (mode == 0u)
        return first;
    uvec3 rgb = rgb6(first);
    if (mode == 1u)
        rgb = min((rgb * eva + rgb6(second) * evb + 8u) >> 4u, uvec3(63u));
    else if (mode == 2u)
        rgb += ((63u - rgb) * eva + 8u) >> 4u;
    else if (mode == 3u)
        rgb -= (rgb * eva + 7u) >> 4u;
    else
    {
        eva = ((first >> 24u) & 31u) + 1u;
        rgb = (rgb * eva + rgb6(second) * (32u - eva) + 16u) >> 5u;
    }
    return packed(rgb, RGB6Shift) | 0xFF000000u;
}

uint brightnessBGRA(uint color, uint control)
{
    uvec3 rgb = rgb6(color);
    uint factor = min(control & 31u, 16u);
    uint mode = (control >> 14u) & 3u;
    if (mode == 1u)
        rgb += ((63u - rgb) * factor) >> 4u;
    if (mode == 2u)
        rgb -= (rgb * factor + 15u) >> 4u;
    return packed(((rgb << 2u) | (rgb >> 4u)).bgr, RGB6Shift) | 0xFF000000u;
}

struct CompositionPixel
{
    uint withoutLayer;
    uint other;
    uint effect;
};

uint composeLayer(uint color, uint nativeColor, CompositionPixel pixel)
{
    if ((pixel.effect & 16u) == 0u)
        return nativeColor;
    if ((color >> 24u) == 0u)
        return pixel.withoutLayer;
    bool top = (pixel.effect & 8u) != 0u;
    return applyEffect(top ? color : pixel.other, top ? pixel.other : color, pixel.effect);
}

)";

}
