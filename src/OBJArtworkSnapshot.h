// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <bitset>
#include <vector>
#include "OBJSourceDecoder.h"
#include "TiledBGSourceLayout.h"
#include "VRAMUploadSnapshot.h"

namespace melonDS
{
// API-independent decoded artwork and exact dependencies. A source revision is
// immutable while a queued scene refers to it; the backend owns slot retirement.
class OBJArtworkSnapshot
{
public:
    bool Matches(const OBJSourceLayout& layout,const VRAMUploadSnapshot& memory,
        const u16* palette,u64 paletteEpoch) const
    {
        if(!Valid || !(layout==Layout) || memory.UploadedBytes().size()!=ByteSize) return false;
        if(MemoryEpoch!=memory.GetEpoch())
        {
            for(const auto& d:Blocks)
                if(!memory.IsUploaded(d.Index*memory.BlockSize)||memory.BlockVersion(d.Index)!=d.Version)return false;
            MemoryEpoch=memory.GetEpoch();
        }
        if(PaletteEpoch!=paletteEpoch)
        {
            for(const auto& d:Colors)if((palette?palette[d.Index]:0)!=d.Value)return false;
            PaletteEpoch=paletteEpoch;
        }
        return true;
    }

    bool Decode(const OBJSourceLayout& layout,const VRAMUploadSnapshot& memory,const u16* palette,u64 paletteEpoch,u32 maximumExtent=64)
    {
        Valid=false;Layout=layout;ByteSize=memory.UploadedBytes().size();
        Blocks.clear();Colors.clear();
        if(!layout.Valid || layout.Format>2 || layout.Width<8 || layout.Width>maximumExtent || layout.Height<8 || layout.Height>maximumExtent || (maximumExtent>128&&maximumExtent!=192) ||
            (layout.Width&7) || (layout.Height&7) || layout.PaletteBase>3840 ||
            (layout.ExtendedPalette&&layout.Format!=1) ||
            (layout.Format<2&&layout.PaletteBase+(layout.Format?256:16)>(layout.ExtendedPalette?4096:256)) ||
            ByteSize<512 || ByteSize>512*1024 || (ByteSize&(ByteSize-1)))return false;
        const auto& bytes=memory.UploadedBytes();const u32 mask=ByteSize-1;
        Occupied={int(layout.Width),int(layout.Height),0,0};
        std::bitset<1024> usedBlocks;std::bitset<4096> usedColors;
        for(u32 y=0;y<layout.Height;++y)for(u32 x=0;x<layout.Width;++x)
        {
            const u32 address=OBJSourceAddress(layout.Format,layout.Base,layout.Stride,x,y)&mask;
            usedBlocks.set(address/memory.BlockSize);
            bool opaque;
            if(layout.Format==2)
            {
                usedBlocks.set(((address+1)&mask)/memory.BlockSize);
                opaque=(bytes[(address+1)&mask]&128u)!=0;
            }
            else
            {
                const u32 index=OBJSourceIndex(layout.Format,bytes[address],x);
                usedColors.set(layout.PaletteBase+index);
                opaque=index!=0;
            }
            if (opaque)
            {
                Occupied.Left=std::min(Occupied.Left,int(x));
                Occupied.Top=std::min(Occupied.Top,int(y));
                Occupied.Right=std::max(Occupied.Right,int(x)+1);
                Occupied.Bottom=std::max(Occupied.Bottom,int(y)+1);
            }
        }
        for(u32 i=0;i<usedBlocks.size();++i)if(usedBlocks[i])
        {
            if(!memory.IsUploaded(i*memory.BlockSize))return false;
            Blocks.push_back({i,memory.BlockVersion(i)});
        }
        for(u32 i=0;i<usedColors.size();++i)if(usedColors[i])Colors.push_back({i,palette?palette[i]:u16(0)});
        Pixels.resize(layout.Width*layout.Height);
        DecodeOBJSource(layout,bytes.data(),mask,layout.ExtendedPalette?nullptr:palette,
            layout.ExtendedPalette?palette:nullptr,Pixels.data(),layout.Width);
        MemoryEpoch=memory.GetEpoch();PaletteEpoch=paletteEpoch;Valid=true;return true;
    }
    const std::vector<u32>& GetPixels() const { return Pixels; }
    const AffineTileBounds& OccupiedBounds() const { return Occupied; }
    // Dependency-only use by composed snapshots; validity and exact matches
    // remain available without retaining each member's decoded pixel storage.
    void ReleasePixels() { std::vector<u32>().swap(Pixels); }

private:
    struct Block { u32 Index;u64 Version; };
    struct Color { u32 Index;u16 Value; };
    OBJSourceLayout Layout {};
    AffineTileBounds Occupied {};
    u32 ByteSize=0;
    mutable u64 MemoryEpoch=0,PaletteEpoch=0;
    bool Valid=false;
    std::vector<Block> Blocks;
    std::vector<Color> Colors;
    std::vector<u32> Pixels;
};
}
