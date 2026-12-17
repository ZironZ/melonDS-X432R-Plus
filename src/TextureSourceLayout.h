// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "GPU3D_TextureTypes.h"

namespace melonDS
{
struct TextureSourceRange
{
    u32 Address = 0;
    u32 Bytes = 0;
};

struct CompressedTextureBlockLayout
{
    u32 PaletteAddress, PaletteBytes, Mode;
    static constexpr CompressedTextureBlockLayout Decode(u32 paletteBase, u16 descriptor)
    {
        const u32 mode=descriptor>>14;
        return {paletteBase+(descriptor&0x3FFF)*4,mode==0?6u:mode==2?8u:4u,mode};
    }
};

// Encoded source dependencies, before reconstruction, filtering or API storage.
// Ranges wrap in their caller's texture/palette address space.
struct TextureSourceLayout
{
    u32 Format, Width, Height, NormalizedParam;
    TextureSourceRange Texture[2];
    TextureSourceRange Palette;

    static u32 AuxiliaryAddress(u32 address)
    {
        return 0x20000 + ((address & 0x1FFFC) >> 1) + (address >= 0x40000 ? 0x10000 : 0);
    }

    static TextureSourceLayout Decode(u32 parameter, u32 palette)
    {
        const u32 format = (parameter >> 26) & 7;
        TextureSourceLayout out {format, TextureWidth(parameter), TextureHeight(parameter), parameter & ~0xC00F0000u};
        const u32 texels = out.Width * out.Height;
        out.Texture[0].Address = (parameter & 0xFFFF) * 8;
        out.Palette.Address = !format || format == 7 ? 0 : (palette * (format == 2 ? 8 : 16)) & 0x1FFFF;
        switch (format)
        {
        case 1: out.Texture[0].Bytes = texels; out.Palette.Bytes = 64; break;
        case 2: out.Texture[0].Bytes = texels / 4; out.Palette.Bytes = 8; break;
        case 3: out.Texture[0].Bytes = texels / 2; out.Palette.Bytes = 32; break;
        case 4: out.Texture[0].Bytes = texels; out.Palette.Bytes = 512; break;
        case 5:
            out.Texture[0].Bytes = texels / 4;
            out.Texture[1] = {AuxiliaryAddress(out.Texture[0].Address), texels / 8};
            // Conservative palette domain. Descriptor-aware snapshots refine
            // this summary to the blocks that can affect decoded texels.
            out.Palette.Bytes = 128 * 1024;
            break;
        case 6: out.Texture[0].Bytes = texels; out.Palette.Bytes = 16; break;
        case 7: out.Texture[0].Bytes = texels * 2; break;
        }
        return out;
    }
};
}
