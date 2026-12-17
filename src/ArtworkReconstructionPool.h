// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <limits>
#include "types.h"
namespace melonDS
{
// GPU-independent contiguous product allocation. The owner supplies revision
// ages and pin state; this does not introduce a competing source lifetime/LRU.
template<size_t Entries,size_t MaximumBlocks>
class ArtworkReconstructionPool
{
public:
    struct Allocation {u32 First=0,Count=0;u64 Used=0;};
    explicit ArtworkReconstructionPool(u32 blocks):Blocks(std::min<u32>(blocks,MaximumBlocks)){}
    void Reset(){Allocations={};}
    void Invalidate(u32 id){Allocations[id]={};}
    const Allocation& Get(u32 id)const{return Allocations[id];}
    void Touch(u32 id,u64 age){Allocations[id].Used=age;}
    template<typename Pinned>
    bool Allocate(u32 id,u32 count,u64 age,Pinned pinned)
    {
        if(!count||count>Blocks||id>=Entries)return false;
        if(Allocations[id].Count){Touch(id,age);return Allocations[id].Count==count;}
        u32 selected=Blocks;u64 oldest=std::numeric_limits<u64>::max();
        for(u32 first=0;first+count<=Blocks;++first)
        {
            bool blocked=false;u64 newest=0;
            for(u32 i=0;i<Entries;++i)
            {
                const auto& a=Allocations[i];
                if(!a.Count||first>=a.First+a.Count||a.First>=first+count)continue;
                if(pinned(i)){blocked=true;break;}
                newest=std::max(newest,a.Used);
            }
            if(blocked)continue;
            if(selected==Blocks||newest<oldest){selected=first;oldest=newest;if(!newest)break;}
        }
        if(selected==Blocks)return false;
        for(auto& a:Allocations)if(a.Count&&selected<a.First+a.Count&&a.First<selected+count)a={};
        Allocations[id]={selected,count,age};return true;
    }
private:
    const u32 Blocks;
    std::array<Allocation,Entries> Allocations {};
};
}
