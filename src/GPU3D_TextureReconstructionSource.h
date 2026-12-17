// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "GPU3D_TextureReconstruction.h"
#include "GPU3D_TexcacheScale.h"

namespace melonDS
{
struct TextureReconstructionRetentionLimits
{
    static constexpr size_t Entries=64;
    static constexpr u64 Texels=4*1024*1024;

    // A retained image counts against the frame budget on its first use in that frame.
    static constexpr bool CanUseThisFrame(bool alreadyUsed, size_t usedEntries, u64 usedTexels, u64 cost)
    {
        return alreadyUsed || (usedEntries < Entries && usedTexels + cost <= Texels);
    }

    static constexpr bool NeedsEviction(size_t retainedEntries, u64 retainedTexels, u64 cost)
    {
        return retainedEntries >= 4 * Entries || retainedTexels + cost > 4 * Texels;
    }
};
// CPU-native source preparation, independent of texture storage and command
// submission. The decoded atlas is reusable only within one immutable frame.
class TextureReconstructionSourceWorkspace
{
public:
    void BeginFrame() { AtlasValid=false; }
    void Reset() { AtlasValid=false; std::vector<u32>().swap(Atlas); }
    void Assemble(const TextureReconstructionGroup& group,const TextureVRAMView& vram,std::vector<u32>& source)
    {
        const u32 format=(group.TexParam>>26)&7;
        source.assign(group.Width*group.Height, 0);
        const u32 palette = format == 2 ? ((group.Palette*16) >> 1) & 0x1FFFF : (group.Palette*16) & 0x1FFFF;
        // Members do not overlap. Process them by source address to decode
        // each atlas once per group without retaining multiple large atlases.
        for (int member : group.SourceOrder)
        {
            const auto& piece = group.Pieces[member];
            const u32 memberWidth = TextureWidth(piece.TexParam), memberHeight = TextureHeight(piece.TexParam);
            if (!AtlasValid || AtlasParam != piece.TexParam || AtlasPalette != palette)
            {
                Atlas.resize(memberWidth*memberHeight);
                TextureScaleDecodeSourceRGBA8(format, memberWidth, memberHeight, Atlas.data(),
                    (piece.TexParam & 0xFFFF)*8, 0, palette, (piece.TexParam & (1u<<29)) != 0, vram);
                AtlasValid = true;
                AtlasParam = piece.TexParam;
                AtlasPalette = palette;
            }
            CopyTextureReconstructionPiece(group, piece, memberWidth, Atlas.data(), source.data(), nullptr);
        }

        for (const auto& span : group.ContextSpans)
        {
            const auto& piece = group.ContextPieces[span.Donor];
            if (!AtlasValid || AtlasParam != piece.TexParam || AtlasPalette != palette)
            {
                const u32 width = TextureWidth(piece.TexParam), height = TextureHeight(piece.TexParam);
                Atlas.resize(width*height);
                TextureScaleDecodeSourceRGBA8(format, width, height, Atlas.data(),
                    (piece.TexParam & 0xFFFF)*8, 0, palette, (piece.TexParam & (1u<<29)) != 0, vram);
                AtlasValid = true;
                AtlasParam = piece.TexParam;
                AtlasPalette = palette;
            }
            const auto* row = Atlas.data()+span.Source;
            if (piece.FlipX) std::reverse_copy(row-span.Count+1, row+1, source.data()+span.Destination);
            else std::copy_n(row, span.Count, source.data()+span.Destination);
        }
    }
private:
    std::vector<u32> Atlas;
    bool AtlasValid=false;
    u32 AtlasParam=0,AtlasPalette=0;
};

// Retained products depend on exact assembled authored bytes and their domain,
// not unrelated atlas writes. Extending/padding happens after this snapshot.
struct TextureReconstructionSourceIdentity
{
    int Width=0,Height=0;
    bool FractionalAlpha=false;
    std::vector<u32> Source;
    std::vector<u8> Domain;
    bool Matches(const TextureReconstructionGroup& group,const std::vector<u32>& source)const
    {
        return FractionalAlpha==group.HasFractionalAlpha()&&Width==group.Width&&Height==group.Height&&
            Source==source&&Domain==group.Domain;
    }
};
}
