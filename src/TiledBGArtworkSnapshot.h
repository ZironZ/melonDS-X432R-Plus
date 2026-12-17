// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "BGArtworkDependencies.h"
#include "GPU_ColorOp.h"
#include "NativeArtworkColor.h"

namespace melonDS
{
// Immutable decoded artwork. Reuse OpenGL's exact tile/map/used-palette proof;
// memory epochs skip that proof on rows with no source observation changes.
class TiledBGArtworkSnapshot
{
public:
    bool Matches(const TiledBGSourceLayout& layout, const VRAMUploadSnapshot& memory,
                 const u16* palette, u32 colors, u64 paletteEpoch) const
    {
        if (!Valid || !(layout == Layout) || memory.UploadedBytes().size() != ByteSize || colors != PaletteSize) return false;
        if (MemoryEpoch != memory.GetEpoch() || PaletteEpoch != paletteEpoch)
        {
            if (!Dependencies.MatchesUploaded(layout,memory,palette,colors)) return false;
            MemoryEpoch = memory.GetEpoch(); PaletteEpoch = paletteEpoch;
        }
        return true;
    }
    bool Decode(const TiledBGSourceLayout& layout, const VRAMUploadSnapshot& memory,
                const u16* palette, u32 colors, u64 paletteEpoch, u32* encodedUpload = nullptr)
    {
        Valid = false;
        if (!palette || !layout.Supported()) return false;
        Dependencies.Reset();
        Dependencies.Update(layout,memory,palette,colors);
        if (!Dependencies.MatchesUploaded(layout,memory,palette,colors)) return false;
        const auto& bytes = memory.UploadedBytes();
        const u32 mask = u32(bytes.size()-1);
        // Every map entry describes an entire 8x8 tile. Convert its palette
        // once, including the RGB carried by transparent index zero.
        std::array<u32,4096> packed;
        const u32 base = layout.PalOffset * 256;
        const bool fourBit = layout.Type == 0;
        const u32 bankSize = fourBit ? 16 : 256;
        const u32 count = std::min(colors - base, !fourBit && layout.PalOffset && layout.Type != 2 ? 4096u : 256u);
        for (u32 i = 0; i < count; ++i)
        {
            const u32 color = PackBGOBJColor(palette[base+i],0) | (i % bankSize ? 0xFF000000u : 0u);
            packed[i] = encodedUpload ? EncodeNativeArtworkColor(color) : color;
        }
        if (!encodedUpload) Pixels.resize(layout.Width * layout.Height);
        const bool trackBounds = encodedUpload && layout.Type <= 2;
        Bounds = trackBounds ? AffineTileBounds{int(layout.Width), int(layout.Height), 0, 0}
                             : AffineTileBounds{0, 0, int(layout.Width), int(layout.Height)};
        std::array<u8, 1024> occupancy {}; // 0 unknown, 1 transparent, 2 occupied
        auto* output = encodedUpload ? encodedUpload : Pixels.data();
        for (u32 y = 0; y < layout.Height; y += 8)
        for (u32 x = 0; x < layout.Width; x += 8)
        {
            const u32 address = layout.MapAddress(x,y);
            u32 map = bytes[address & mask];
            if (layout.Type != 2) map |= u32(bytes[(address+1) & mask]) << 8;
            const u32 tileIndex = layout.TileIndex(map);
            const u32 tileBytes = fourBit ? 32 : 64;
            const u32 tile = layout.TileOffset + tileIndex * tileBytes;
            if (trackBounds)
            {
                auto& state = occupancy[tileIndex];
                if (!state)
                {
                    state = 1;
                    for (u32 i = 0; i < tileBytes; ++i)
                        if (bytes[(tile + i) & mask]) { state = 2; break; }
                }
                if (state == 2)
                {
                    Bounds.Left = std::min(Bounds.Left, int(x));
                    Bounds.Top = std::min(Bounds.Top, int(y));
                    Bounds.Right = std::max(Bounds.Right, int(x + 8));
                    Bounds.Bottom = std::max(Bounds.Bottom, int(y + 8));
                }
            }
            const auto* bank = packed.data() + layout.PaletteBank(map) * bankSize;
            const u32 flipX = layout.Type != 2 && (map & 0x400) ? 7 : 0;
            const u32 flipY = layout.Type != 2 && (map & 0x800) ? 7 : 0;
            for (u32 row = 0; row < 8; ++row)
            {
                const u32 src = tile + (row ^ flipY) * (fourBit ? 4 : 8);
                auto* dst = output + (y+row) * layout.Width + x;
                if (fourBit)
                {
                    for (u32 col = 0; col < 8; col += 2)
                    {
                        const auto pair = bytes[(src + col/2) & mask];
                        dst[col ^ flipX] = bank[pair & 15];
                        dst[(col+1) ^ flipX] = bank[pair >> 4];
                    }
                }
                else
                {
                    for (u32 col = 0; col < 8; ++col)
                        dst[col ^ flipX] = bank[bytes[(src + col) & mask]];
                }
            }
        }
        Layout = layout; ByteSize = u32(bytes.size()); PaletteSize = colors;
        MemoryEpoch = memory.GetEpoch(); PaletteEpoch = paletteEpoch; Valid = true;
        return true;
    }
    const AffineTileBounds* SparseAffineBounds() const
    {
        return Valid && Layout.Type == 2 &&
            (Bounds.Left || Bounds.Top || Bounds.Right != int(Layout.Width) || Bounds.Bottom != int(Layout.Height))
            ? &Bounds : nullptr;
    }
    const AffineTileBounds& OccupiedBounds() const { return Bounds; }
    const std::vector<u32>& GetPixels() const { return Pixels; }
private:
    TiledBGSourceLayout Layout {};
    AffineTileBounds Bounds {};
    BGArtworkDependencies Dependencies;
    std::vector<u32> Pixels;
    u32 ByteSize = 0, PaletteSize = 0;
    mutable u64 MemoryEpoch = 0, PaletteEpoch = 0;
    bool Valid = false;
};
}
