// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "ArtworkSourceRange.h"
using namespace melonDS;
POLICY_TEST(ArtworkSourceRangesRespectWholeRevisionAgesAndEveryBlockPin)
{
    struct Entry {bool Valid=false;u32 Blocks=0;u64 Used=0;};
    std::array<Entry,8> entries{};entries[0]={true,3,11};entries[3]={true,1,4};entries[6]={true,2,9};
    // Independent enumeration intersects revision intervals, not an age map.
    for(u32 pins=0;pins<256;++pins)for(u32 count=0;count<=9;++count){
        u32 expected=~0u;u64 oldest=~0ull;
        if(count&&count<=8)for(u32 first=0;first+count<=8;++first){
            bool blocked=false;for(u32 p=first;p<first+count;++p)blocked|=bool(pins&(1u<<p));
            if(blocked)continue;
            u64 age=0;for(u32 i=0;i<8;++i)if(entries[i].Valid&&first<i+entries[i].Blocks&&i<first+count)
                age=std::max(age,entries[i].Used);
            if(expected==~0u||age<oldest){expected=first;oldest=age;}
        }
        CHECK(SelectArtworkSourceRange(entries,count,[&](u32 p){return pins&(1u<<p);})==expected);
    }
    entries={};entries[0]={true,8,~0ull};
    CHECK(SelectArtworkSourceRange(entries,8,[](u32){return false;})==0);
    CHECK(SelectArtworkSourceRange(entries,8,[](u32 p){return p==7;})==~0u);
}
