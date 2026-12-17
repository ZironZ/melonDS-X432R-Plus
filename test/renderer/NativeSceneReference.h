// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "DisplayCaptureLayers.h"
#include "VulkanNative3DResolve.h"
#include "GPU_ColorOp.h"
#include "LayerCompositionRules.h"
#include <algorithm>
#include <array>
#include <cmath>
namespace melonDS::TestScenes
{
constexpr u32 Pixels = 256 * 192;
struct SceneRow
{
    u32 EnhancedMask, Priorities, Blend, Factors, Backdrop;
};
template<class Row>
struct SceneInputs
{
    std::array<Row,384> Rows;
    std::array<DisplayCaptureLayerPixel,Pixels*2> PixelsData;
};
using SceneUpload=SceneInputs<SceneRow>;
struct Controls
{
    std::array<std::array<u32,4>,384> Rows;
    std::array<u32,Pixels*2> Fallback;
};
template<class Row>
inline u32 Expected(const SceneInputs<Row>& upload, const Controls& controls, const std::vector<VulkanNative3DProducts>& raster,
             u32 x, u32 row, bool split, bool sharpen)
{
    const auto& control = controls.Rows[row];
    if (!(control[1] & (1u << 26))) return controls.Fallback[row*256+x] & 0xFFFCFCFCu;
    const auto& state = upload.Rows[row]; const auto& pixel = upload.PixelsData[row*256+x];
    u32 first = state.Backdrop|0x20000000u, second = 0; float coverage = 1.0f;
    // Independent GL back-to-front walk, including native OAM ties.
    for (int priority = 3; priority >= 0; --priority)
    {
        for (int bg = 3; bg >= 0; --bg)
        {
            if (!(pixel.WindowPriority & (1u << bg)) || ((state.Priorities >> (bg*2)) & 3u) != u32(priority)) continue;
            u32 color = pixel.BG[bg];
            if (bg == 0 && (state.EnhancedMask & 1))
            {
                const int sx = int(x) + s32(control[2]); color = 0;
                if (sx >= 0 && sx < 256)
                {
                    const auto& sample = raster[(row%192)*256+sx];
                    coverage = float(sample.Visual>>24)/255.0f;
                    if (sample.Compositor>>24) color = ((sample.Compositor>>2)&0x003F3F3Fu)|
                        ((64u|(sample.Compositor>>27))<<24);
                }
            }
            else if (LayerTagSpecial(color>>24) == 1) continue;
            if (color>>24) { second=first; first=color; }
        }
        if ((pixel.WindowPriority&16) && ((pixel.WindowPriority>>8)&3)==u32(priority) && (pixel.OBJ>>24))
        { second=first; first=pixel.OBJ; }
    }
    const u32 mask=LayerTagMask(first>>24), secondMask=LayerTagMask(second>>24), special=LayerTagSpecial(first>>24);
    const u32 effect=LayerColorEffect(mask,secondMask,special,(first>>24)&31,state.Blend,(state.Blend>>6)&3,
        state.Factors&31,(state.Factors>>8)&31,(state.Factors>>16)&31,pixel.WindowPriority&32);
    u32 result=Apply2DColorEffect(first,second,effect&7,(effect>>8)&31,(effect>>16)&31);
    const bool top=mask==1 && (effect&7)!=2 && (effect&7)!=3;
    const bool below=secondMask==1 && (effect&7)!=0;
    if (split && (top||below))
    {
        if (sharpen) { coverage=std::clamp((coverage-0.2f)/0.3f,0.0f,1.0f); coverage=coverage*coverage*(3-2*coverage); }
        const u32 base=top?second:first;
        u32 mixed=0;
        for (u32 c=0;c<3;++c)
        {
            const float a=(base>>(c*8))&63,b=(result>>(c*8))&63;
            mixed|=u32(std::clamp(a*(1-coverage)+b*coverage+0.5f,0.0f,63.0f))<<(c*8);
        }
        result=mixed;
    }
    return ((result<<18)&0xFC0000)|((result<<2)&0xFC00)|((result>>14)&0xFC)|0xFF000000u;
}
}
