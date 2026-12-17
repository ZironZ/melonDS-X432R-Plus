// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "ArtworkSourceRevisionIndex.h"
using namespace melonDS;
POLICY_TEST(ArtworkRevisionCandidatesKeepCurrentFirstAndRetireOnlyTheirOwner)
{
    struct CollisionHash {size_t operator()(u32)const{return 0;}};
    ArtworkSourceRevisionIndex<u32,CollisionHash> index;
    CHECK(index.FindCurrent(3)==~0u);CHECK(!index.FindOlder(3));
    index.Touch(3,8);CHECK(index.FindCurrent(3)==8);CHECK(!index.FindOlder(3));
    index.Touch(3,4);index.Touch(3,7);index.Touch(9,2);
    CHECK(index.FindCurrent(3)==7);CHECK(*index.FindOlder(3)==std::vector<u32>({4,8}));CHECK(index.FindCurrent(9)==2);CHECK(!index.FindOlder(9));
    index.Touch(3,4);CHECK(index.FindCurrent(3)==4);CHECK(*index.FindOlder(3)==std::vector<u32>({7,8}));
    index.Touch(3,4);CHECK(index.FindCurrent(3)==4);CHECK(*index.FindOlder(3)==std::vector<u32>({7,8}));
    index.Remove(3,7);CHECK(index.FindCurrent(3)==4);CHECK(*index.FindOlder(3)==std::vector<u32>({8}));
    index.Remove(3,4);CHECK(index.FindCurrent(3)==8);CHECK(!index.FindOlder(3));
    index.Remove(3,8);CHECK(index.FindCurrent(3)==~0u);CHECK(index.FindCurrent(9)==2);
    index.Remove(3,2);index.Reset();CHECK(index.FindCurrent(9)==~0u);CHECK(!index.FindOlder(9));
}

POLICY_TEST(ArtworkRevisionIndexMatchesIndependentTouchAgesAcrossMixedRetirement)
{
    struct CollisionHash {size_t operator()(u32)const{return 0;}};
    ArtworkSourceRevisionIndex<u32,CollisionHash> index;u64 ages[5][16]{},clock=0;u32 random=0x73419;
    for(u32 step=0;step<2048;++step){
        random=random*1664525u+1013904223u;const u32 key=(random>>8)%5,slot=(random>>16)%16,operation=random&15;
        if(operation==0){index.Reset();for(auto& row:ages)for(auto& age:row)age=0;}
        else if(operation<6){index.Remove(key,slot);ages[key][slot]=0;}
        else{index.Touch(key,slot);ages[key][slot]=++clock;}
        for(u32 k=0;k<5;++k){
            std::vector<u32> expected;for(u32 i=0;i<16;++i)if(ages[k][i])expected.push_back(i);
            std::sort(expected.begin(),expected.end(),[&](u32 a,u32 b){return ages[k][a]>ages[k][b];});
            CHECK(index.FindCurrent(k)==(expected.empty()?~0u:expected.front()));
            const auto* older=index.FindOlder(k);
            if(expected.size()<2)CHECK(!older);
            else{expected.erase(expected.begin());CHECK(older&&*older==expected);}
        }
    }
}
