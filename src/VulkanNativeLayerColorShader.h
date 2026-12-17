// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
namespace melonDS {
// GL native palette/OBJ inputs are normalized RGB6/A5 in RGBA8. Keep this
// conversion identical for ordinary-stack and Hybrid contributor products.
inline constexpr const char* VulkanNativeLayerColorShader=R"(
uint NativeRGBA8(uint color) {
    uint tag=color>>24u;
    uint alpha=tag==0u?0u:LayerTagSpecial(tag)==3u?((tag&31u)*255u+15u)/31u:255u;
    uvec3 rgb=(uvec3(color)>>uvec3(0,8,16))&63u;
    rgb=(rgb*255u+31u)/63u;
    return rgb.r|(rgb.g<<8u)|(rgb.b<<16u)|(alpha<<24u);
}
uint NativeForegroundRGBA(uint color, uint topTag) {
    return LayerTagMask(topTag)==32u ? 0u : ((color&0x003f3f3fu)<<2u)|0xff000000u;
}
)";
}
