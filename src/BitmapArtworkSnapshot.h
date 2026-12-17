// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "DirectBitmapColor.h"
#include "BitmapRowSampling.h"
#include "TextureSourceSnapshot.h"
#include <array>
#include <bitset>

namespace melonDS
{
// A decoded, native-resolution bitmap revision. Windowing, affine
// sampling, priority and effects are deliberately outside source ownership.
class BitmapArtworkSnapshot
{
public:
    static bool Supports(const ExtendedBitmapLayout& layout, bool direct)
    {
        return (layout.Width == 128 && layout.Height == 128) ||
            (layout.Width == 256 && layout.Height == 256) ||
            (layout.Width == 512 && (layout.Height == 256 || layout.Height == 512)) ||
            (!direct && ((layout.Width == 512 && layout.Height == 1024) ||
                         (layout.Width == 1024 && layout.Height == 512)));
    }
    bool Matches(const ExtendedBitmapLayout& layout, const VRAMUploadSnapshot& memory,
                 bool direct = true, const u16* palette = nullptr, u64 paletteEpoch = 0) const
    {
        if (!(Valid && Direct == direct && Layout.Width == layout.Width && Layout.Height == layout.Height &&
            Layout.MapOffset == layout.MapOffset && ByteSize == memory.UploadedBytes().size() &&
            Dependencies.Matches(memory, NoPalette))) return false;
        // Epochs avoid repeated comparisons; only colors actually read by this
        // source authorize reuse after a palette change, including index zero.
        if (!direct && PaletteEpoch != paletteEpoch)
        {
            if (!palette) return false;
            for (u32 i = 0; i < UsedColors.size(); ++i) if (UsedColors[i] && Colors[i] != palette[i]) return false;
            PaletteEpoch = paletteEpoch;
        }
        return true;
    }
    bool Decode(const ExtendedBitmapLayout& layout, const VRAMUploadSnapshot& memory,
                bool direct = true, const u16* palette = nullptr, u64 paletteEpoch = 0)
    {
        Valid = false;
        if (!Supports(layout, direct)) return false;
        if (!direct && !palette) return false;
        TextureSourceLayout source {};
        source.Format = direct ? 7 : 4;
        source.Texture[0] = {layout.MapOffset, layout.Width * layout.Height * (direct ? 2u : 1u)};
        if (!Dependencies.Capture(source, memory, NoPalette)) return false;
        Layout = layout;
        ByteSize = u32(memory.UploadedBytes().size());
        Direct = direct;
        UsedColors.reset();
        Pixels.resize(layout.Width * layout.Height);
        for (u32 i = 0; i < Pixels.size(); ++i)
        {
            if (direct) Pixels[i] = ReadDirectBitmapColor(memory.UploadedBytes().data(), layout.MapOffset + i * 2, ByteSize - 1);
            else
            {
                const u32 index = memory.UploadedBytes()[(layout.MapOffset + i) & (ByteSize - 1)];
                UsedColors.set(index);
                Colors[index] = palette[index];
                Pixels[i] = PackBGOBJColor(palette[index], 0) | (index ? 0xFF000000u : 0u);
            }
        }
        PaletteEpoch = paletteEpoch;
        Valid = true;
        return true;
    }
    const std::vector<u32>& GetPixels() const { return Pixels; }
private:
    ExtendedBitmapLayout Layout {};
    u32 ByteSize = 0;
    bool Valid = false;
    bool Direct = true;
    mutable u64 PaletteEpoch = 0;
    std::bitset<256> UsedColors;
    std::array<u16, 256> Colors {};
    TextureSourceSnapshot Dependencies;
    inline static const VRAMUploadSnapshot NoPalette;
    std::vector<u32> Pixels;
};
}
