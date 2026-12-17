// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "ArtworkReconstructionVariants.h"
#include <array>
#include <vector>
using namespace melonDS;
POLICY_TEST(PreparedArtworkVariantsKeepRawIdentitiesAndReuseExactPolicies)
{
    ArtworkReconstructionVariants<3,4> variants;std::array<bool,10> pins{};
    const auto pinned=[&](u32 id){return pins[id];};
    for(u32 source=0;source<3;++source)for(bool clamp:{false,true})
        CHECK(variants.Resolve(source,clamp,~0u,1,pinned).Id==source*2+u32(clamp));
    auto a=variants.Resolve(0,false,0x123456,2,pinned);CHECK(a.Replaced);pins[a.Id]=true;
    CHECK(variants.Find(0,false,0x123456)==a.Id);CHECK(variants.Find(0,false,0x654321)==~0u);
    auto same=variants.Resolve(0,false,0x123456,3,pinned);CHECK(same.Id==a.Id);CHECK(!same.Replaced);
    auto b=variants.Resolve(0,false,0x654321,4,pinned);CHECK(b.Id!=a.Id);pins[b.Id]=true;
    auto c=variants.Resolve(0,true,0x123456,5,pinned);CHECK(c.Id!=a.Id&&c.Id!=b.Id);pins[c.Id]=true;
    auto d=variants.Resolve(1,false,0x123456,6,pinned);CHECK(d.Id!=a.Id&&d.Id!=c.Id);pins[d.Id]=true;
    CHECK(variants.Resolve(2,false,0,7,pinned).Id==~0u);
    pins[b.Id]=false;auto replaced=variants.Resolve(2,false,0,8,pinned);CHECK(replaced.Id==b.Id&&replaced.Replaced);
    CHECK(variants.Get(a.Id).Source==0&&variants.Get(a.Id).Policy==0x123456);
    CHECK(variants.Resolve(3,false,0,9,pinned).Id==~0u);
    CHECK(variants.Get(3).Source==1&&variants.Get(3).Policy==~0u&&variants.Get(3).Clamp);
    CHECK(variants.Get(~0u).Source==~0u);
}
POLICY_TEST(PreparedArtworkInvalidationFollowsTheNativeRevisionOwner)
{
    ArtworkReconstructionVariants<2,3> variants;const auto unpinned=[](u32){return false;};
    auto a=variants.Resolve(0,false,1,1,unpinned),b=variants.Resolve(0,true,2,2,unpinned),c=variants.Resolve(1,true,3,3,unpinned);
    std::vector<u32> invalidated;variants.InvalidateSource(0,[&](u32 id){invalidated.push_back(id);});
    CHECK(invalidated==std::vector<u32>({0,1,a.Id,b.Id}));CHECK(variants.Get(c.Id).Source==1);
    auto again=variants.Resolve(0,false,1,4,unpinned);CHECK(again.Replaced);
    variants.Reset();CHECK(variants.Resolve(1,true,3,5,unpinned).Replaced);
}
POLICY_TEST(PreparedArtworkPrefersFreeSlotsEvenWhenRevisionAgeIsZero)
{
    ArtworkReconstructionVariants<1,2> variants;const auto unpinned=[](u32){return false;};
    auto a=variants.Resolve(0,false,0,0,unpinned),b=variants.Resolve(0,false,1,0,unpinned);
    CHECK(a.Id!=b.Id);u32 invalidations=0;variants.InvalidateSource(1,[&](u32){++invalidations;});CHECK(!invalidations);
}
POLICY_TEST(ArtworkRGBRolesKeepTheCompleteBackdropPolicyAndSharePinnedCapacity)
{
    ArtworkReconstructionVariants<1,2> variants;std::array<bool,4> pins{};
    const auto pinned=[&](u32 id){return pins[id];};
    constexpr u64 model=1ull<<32;
    CHECK(variants.Resolve(0,false,~0u,1,pinned).Id==0);
    const auto rawModel=variants.Resolve(0,false,model|~0u,2,pinned);
    const auto backdropModel=variants.Resolve(0,false,model|0x123456u,3,pinned);
    CHECK(rawModel.Id!=0&&rawModel.Id!=backdropModel.Id);
    pins[rawModel.Id]=pins[backdropModel.Id]=true;
    CHECK(variants.Get(rawModel.Id).Policy==(model|~0u));
    CHECK(variants.Find(0,false,model|~0u)==rawModel.Id);
    CHECK(variants.Find(0,false,0x123456u)==~0u);
    CHECK(variants.Resolve(0,false,0x123456u,4,pinned).Id==~0u);
    std::vector<u32> invalidated;variants.InvalidateSource(0,[&](u32 id){invalidated.push_back(id);});
    CHECK(invalidated==std::vector<u32>({0,1,rawModel.Id,backdropModel.Id}));
}
