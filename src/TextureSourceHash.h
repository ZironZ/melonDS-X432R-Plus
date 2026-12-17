// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "TextureSourceLayout.h"
#include "xxhash/xxhash.h"
#include <algorithm>
#include <array>
#include <bitset>
#include <cassert>

namespace melonDS
{
// Preserve the existing GL range hash, including repeated address-space wraps.
inline u64 HashTextureSourceRange(const u8* memory,u32 size,u32 address,u32 bytes)
{
    assert(size && !(size&(size-1)));
    u64 hash=0;address&=size-1;
    while(bytes)
    {
        const u32 count=std::min(bytes,size-address);
        hash=XXH64(memory+address,count,hash);
        address=(address+count)&(size-1);bytes-=count;
    }
    return hash;
}

// A source-change policy fact, never permission to reuse GPU resources. The
// resource owner's exact stamps remain authoritative for image invalidation.
inline std::array<u64,3> HashTextureSourceContent(const TextureSourceLayout& layout,
    const u8* texture,const u8* palette)
{
    std::array<u64,3> result {
        HashTextureSourceRange(texture,512*1024,layout.Texture[0].Address,layout.Texture[0].Bytes),
        HashTextureSourceRange(texture,512*1024,layout.Texture[1].Address,layout.Texture[1].Bytes),0};
    if(layout.Format!=5)
        result[2]=HashTextureSourceRange(palette,128*1024,layout.Palette.Address,layout.Palette.Bytes);
    else
    {
        // Compression descriptors select palette words, not an entire palette
        // page/domain. Unused words must not demote unchanged artwork.
        std::bitset<65536> used;
        u32 first=65536,last=0;
        for(u32 offset=0;offset<layout.Texture[1].Bytes;offset+=2)
        {
            const u32 address=(layout.Texture[1].Address+offset)&0x7FFFF;
            const u16 descriptor=texture[address]|(u16(texture[(address+1)&0x7FFFF])<<8);
            const auto block=CompressedTextureBlockLayout::Decode(layout.Palette.Address,descriptor);
            for(u32 byte=0;byte<block.PaletteBytes;byte+=2)
            {
                const u32 word=((block.PaletteAddress+byte)&0x1FFFF)/2;
                used.set(word);first=std::min(first,word);last=std::max(last,word);
            }
        }
        for(u32 word=first;word<=last;)
        {
            if(!used[word]){++word;continue;}
            const u32 start=word;
            while(word<=last&&used[word])++word;
            result[2]=XXH64(palette+start*2,(word-start)*2,result[2]);
        }
    }
    return result;
}
}
