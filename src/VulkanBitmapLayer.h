// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "GPU2D.h"
#include "BitmapRowSampling.h"
#include "TiledBGSourceLayout.h"
#include <optional>

namespace melonDS
{
struct BitmapLayer
{
    u32 Background;
    u32 Control;
    ExtendedBitmapLayout Layout;
    std::optional<TiledBGSourceLayout> Tiled;
    bool Text = false;
};

inline std::optional<BitmapLayer> DescribeBitmapLayer(const GPU2D& engine, u32 bg)
{
    const u32 mode = engine.DispCnt & 7;
    if (!engine.Enabled || engine.ForcedBlank || !(engine.LayerEnable & (1u << bg))) return {};
    const bool text = bg < 2 ? mode != 6 : bg == 2 ? mode == 0 || mode == 1 || mode == 3 : mode == 0;
    if (text)
    {
        if ((bg == 0 && !engine.Num && (engine.DispCnt & 8)) || ((engine.BGCnt[bg] & 0x40) && engine.BGMosaicSize[0])) return {};
        const u32 raw = engine.BGCnt[bg];
        const u32 width = (raw & 0x4000) ? 512 : 256, height = (raw & 0x8000) ? 512 : 256;
        const u32 map = (engine.Num ? 0 : ((engine.DispCnt >> 27) & 7) << 16) + ((raw >> 8) & 31) * 2048;
        const u32 tiles = (engine.Num ? 0 : ((engine.DispCnt >> 24) & 7) << 16) + ((raw >> 2) & 15) * 16384;
        const u32 type = (raw >> 7) & 1, slot = bg < 2 ? bg + ((raw & 0x2000) ? 2 : 0) : bg;
        const u32 palette = type && (engine.DispCnt & (1u << 30)) ? 1 + 16 * slot : 0;
        return BitmapLayer {bg, (raw | 0x80u) & ~(4u | 0x40u), {width, height, width == 512 ? 9u : 8u, map},
            TiledBGSourceLayout {width, height, type, palette, tiles, map, 0}, true};
    }
    const bool affineTile = bg==2 ? mode==2||mode==4 : mode==1||mode==2;
    const bool extended = bg==2 ? mode==5 : mode>=3&&mode<=5;
    const bool tiled = affineTile || (extended && !(engine.BGCnt[bg]&0x80));
    if (!tiled && !(bg==2 ? mode==5||mode==6 : mode>=3&&mode<=5)) return {};
    const bool large = mode == 6;
    // Normalize only the source-format decision: mode 6 ignores the extended
    // direct/indexed selector and bitmap base. Native registers stay untouched.
    const u32 control = large || tiled ? (engine.BGCnt[bg] | 0x80u) & ~4u : engine.BGCnt[bg];
    const u32 affine = bg - 2;
    // Retained direct-color captures use OpenGL's enhanced affine-mosaic
    // convention. Ordinary artwork keeps the proven native-equivalent guard;
    // neither choice changes the software renderer's guest-visible samples.
    if ((control & 0x80) && ((control & 4) || CaptureBitmapMosaicEligible(control & 0x40, engine.BGMosaicSize[0],
        engine.BGXRefInternal[affine], engine.BGYRefInternal[affine], engine.BGRotA[affine],
        engine.BGRotB[affine], engine.BGRotC[affine], engine.BGRotD[affine])))
    {
        if (tiled)
        {
            const u32 raw = engine.BGCnt[bg], shift = 7+((raw>>14)&3), width = 1u<<shift;
            const u32 map = (engine.Num ? 0 : ((engine.DispCnt>>27)&7)<<16) + ((raw>>8)&31)*2048;
            const u32 tiles = (engine.Num ? 0 : ((engine.DispCnt>>24)&7)<<16) + ((raw>>2)&15)*16384;
            const u32 palette = !affineTile && (engine.DispCnt&(1u<<30)) ? 1+16*bg : 0;
            return BitmapLayer {bg,control,{width,width,shift,map},
                TiledBGSourceLayout {width,width,affineTile?2u:3u,palette,tiles,map,(raw&0x2000)?0u:1u}};
        }
        return BitmapLayer {bg, control, large ? ExtendedBitmapLayout::DecodeLarge(control) : ExtendedBitmapLayout::Decode(control), {}};
    }
    return {};
}

}
