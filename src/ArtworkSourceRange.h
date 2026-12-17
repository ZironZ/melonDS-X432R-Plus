// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <limits>
#include "types.h"
namespace melonDS
{
// Select contiguous native-source blocks using the revision owner's age and
// pins. The caller retires whole overlapping revisions before reusing storage.
// This contains no GPU allocation, submission or independent lifetime policy.
template<typename Entry,size_t Capacity,typename Pinned>
u32 SelectArtworkSourceRange(const std::array<Entry,Capacity>& entries,u32 blocks,Pinned pinned)
{
    if(!blocks||blocks>Capacity)return ~0u;
    std::array<u64,Capacity> ages{};
    for(u32 i=0;i<Capacity;++i)if(entries[i].Valid)
        for(u32 b=0;b<entries[i].Blocks;++b)ages[i+b]=entries[i].Used;
    u32 selected=~0u;u64 oldest=std::numeric_limits<u64>::max();
    for(u32 i=0;i+blocks<=Capacity;++i){
        bool blocked=false;u64 newest=0;
        for(u32 b=0;b<blocks;++b){blocked|=pinned(i+b);newest=std::max(newest,ages[i+b]);}
        if(blocked)continue;
        if(!newest)return i;
        if(selected==~0u||newest<oldest){selected=i;oldest=newest;}
    }
    return selected;
}
}
