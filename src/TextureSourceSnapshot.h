// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <bitset>
#include <vector>
#include "TextureSourceLayout.h"
#include "VRAMUploadSnapshot.h"

namespace melonDS
{
// Exact encoded-memory dependency stamps. Version changes can conservatively
// invalidate a texture, but hashes never authorize reuse of different bytes.
class TextureSourceSnapshot
{
public:
    bool Capture(const TextureSourceLayout& layout, const VRAMUploadSnapshot& texture,
                 const VRAMUploadSnapshot& palette)
    {
        Valid = false;
        Texture.clear();
        Palette.clear();
        if (!layout.Format) return false;
        std::bitset<1024> blocks;
        if (!AddRange(layout.Texture[0], texture, blocks) || !AddRange(layout.Texture[1], texture, blocks) ||
            !CaptureBlocks(texture, blocks, Texture)) return false;
        blocks.reset();
        if (layout.Format==5)
        {
            if(!AddCompressedPalette(layout,texture,palette,blocks))return false;
        }
        else if(!AddRange(layout.Palette,palette,blocks))return false;
        if(!CaptureBlocks(palette,blocks,Palette))return false;
        TextureEpoch = texture.GetEpoch();
        PaletteEpoch = palette.GetEpoch();
        Valid = true;
        return true;
    }

    bool MatchesTexture(const VRAMUploadSnapshot& texture) const
    {
        if (!Valid) return false;
        if (TextureEpoch != texture.GetEpoch())
        {
            if (!MatchBlocks(texture, Texture)) return false;
            TextureEpoch = texture.GetEpoch();
        }
        return true;
    }

    bool Matches(const VRAMUploadSnapshot& texture, const VRAMUploadSnapshot& palette) const
    {
        if (!MatchesTexture(texture)) return false;
        if (PaletteEpoch != palette.GetEpoch())
        {
            if (!MatchBlocks(palette, Palette)) return false;
            PaletteEpoch = palette.GetEpoch();
        }
        return true;
    }

private:
    struct Block { u32 Index; u64 Version; };

    static bool AddCompressedPalette(const TextureSourceLayout& layout,const VRAMUploadSnapshot& texture,
                                     const VRAMUploadSnapshot& palette,std::bitset<1024>& blocks)
    {
        const auto& bytes=texture.UploadedBytes();
        if(bytes.size()!=512*1024||palette.UploadedBytes().size()!=128*1024)return false;
        for(u32 offset=0;offset<layout.Texture[1].Bytes;offset+=2)
        {
            const u32 address=(layout.Texture[1].Address+offset)&0x7FFFF;
            const u16 descriptor=bytes[address]|(u16(bytes[(address+1)&0x7FFFF])<<8);
            const auto block=CompressedTextureBlockLayout::Decode(layout.Palette.Address,descriptor);
            if(!AddRange({block.PaletteAddress,block.PaletteBytes},palette,blocks))return false;
        }
        return true;
    }

    static bool AddRange(TextureSourceRange range, const VRAMUploadSnapshot& memory, std::bitset<1024>& blocks)
    {
        if (!range.Bytes) return true;
        const u32 size = u32(memory.UploadedBytes().size());
        if (!size || size > 512 * 1024 || (size & (size - 1))) return false;
        if (range.Bytes >= size)
        {
            for (u32 block = 0; block < size / memory.BlockSize; ++block) blocks.set(block);
            return true;
        }
        u32 address = range.Address & (size - 1);
        while (range.Bytes)
        {
            blocks.set(address / memory.BlockSize);
            const u32 bytes = std::min(range.Bytes, memory.BlockSize - address % memory.BlockSize);
            range.Bytes -= bytes;
            address = (address + bytes) & (size - 1);
        }
        return true;
    }

    static bool CaptureBlocks(const VRAMUploadSnapshot& memory, const std::bitset<1024>& blocks,
                              std::vector<Block>& target)
    {
        for (u32 block = 0; block < blocks.size(); ++block) if (blocks[block])
        {
            if (!memory.IsUploaded(block * memory.BlockSize)) return false;
            target.push_back({block, memory.BlockVersion(block)});
        }
        return true;
    }

    static bool MatchBlocks(const VRAMUploadSnapshot& memory, const std::vector<Block>& blocks)
    {
        for (const auto& block : blocks)
            if (!memory.IsUploaded(block.Index * memory.BlockSize) || memory.BlockVersion(block.Index) != block.Version)
                return false;
        return true;
    }

    std::vector<Block> Texture, Palette;
    mutable u64 TextureEpoch = 0, PaletteEpoch = 0;
    bool Valid = false;
};
}
