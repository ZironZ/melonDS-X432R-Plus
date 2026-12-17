// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "ArtworkReconstructionPool.h"
using namespace melonDS;
POLICY_TEST(ReconstructionPoolNeverEvictsPinnedSourceOrPartialProducts)
{
    ArtworkReconstructionPool<8,16> pool(8);
    std::array<bool,8> pinned{};
    const auto pins=[&](u32 i){return pinned[i];};
    CHECK(pool.Allocate(0,4,1,pins));pinned[0]=true;
    CHECK(pool.Allocate(1,4,2,pins));pinned[1]=true;
    CHECK(!pool.Allocate(2,1,3,pins));
    CHECK(pool.Get(0).First==0&&pool.Get(0).Count==4);
    CHECK(pool.Get(1).First==4&&pool.Get(1).Count==4);
    pinned[1]=false;CHECK(pool.Allocate(2,2,3,pins));
    CHECK(pool.Get(1).Count==0&&pool.Get(2).First==4);
    CHECK(pool.Allocate(3,2,4,pins));CHECK(pool.Get(3).First==6);
    CHECK(!pool.Allocate(4,5,5,pins));
    pinned[0]=false;CHECK(pool.Allocate(4,5,5,pins));
    CHECK(pool.Get(0).Count==0&&pool.Get(2).Count==0);
    CHECK(pool.Get(3).Count==2);
}
POLICY_TEST(ReconstructionPoolReusesExactAllocationAndRetiresWrapVariantsSeparately)
{
    ArtworkReconstructionPool<8,16> pool(8);const auto none=[](u32){return false;};
    CHECK(!pool.Allocate(0,0,1,none));CHECK(!pool.Allocate(0,9,1,none));
    CHECK(pool.Allocate(0,2,1,none));CHECK(pool.Allocate(1,2,2,none));
    CHECK(pool.Allocate(0,2,3,none));CHECK(pool.Get(0).First==0&&pool.Get(0).Used==3);
    pool.Invalidate(0);CHECK(pool.Get(0).Count==0&&pool.Get(1).Count==2);
    pool.Reset();CHECK(pool.Get(1).Count==0);
    CHECK(pool.Allocate(2,8,4,none));CHECK(pool.Get(2).First==0);
    CHECK(!pool.Allocate(99,1,5,none));
}
