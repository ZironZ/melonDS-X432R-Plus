// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "OBJSourceLayout.h"
#include "GPU_ColorOp.h"
#include "DirectBitmapColor.h"

namespace melonDS
{
// Decode native artwork before any screen transform, priority, window or color
// effect. RGB6/opacity is also the retained-capture source representation.
// The caller owns coherent VRAM, source lifetime and cache invalidation.
inline void DecodeOBJSource(const OBJSourceLayout& source, const u8* bytes, u32 mask,
    const u16* palette, const u16* extended, u32* output, u32 stride)
{
    for (u32 y=0;y<source.Height;++y)for(u32 x=0;x<source.Width;++x)
    {
        const u32 address=OBJSourceAddress(source.Format,source.Base,source.Stride,x,y)&mask;
        u32 color=0;
        if(source.Valid && source.Format==2)
        {
            color=ReadDirectBitmapColor(bytes,address,mask);
        }
        else if(source.Valid)
        {
            const u32 index=OBJSourceIndex(source.Format,bytes[address],x);
            const auto* colors=source.ExtendedPalette?extended:palette;
            color=PackBGOBJColor(colors?colors[source.PaletteBase+index]:0,0)|(index?0xFF000000u:0u);
        }
        output[y*stride+x]=color;
    }
}
}
