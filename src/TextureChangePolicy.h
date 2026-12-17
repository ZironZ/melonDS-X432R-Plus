// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"

namespace melonDS
{
// Source history, independent of cache storage, reconstruction scheduling and API.
// Call once per invalidated source per frame, not once per cached variant.
struct TextureChangeHistory
{
    static constexpr u64 WindowFrames = 6;
    static constexpr u32 Threshold = 3;
    static constexpr u64 CooldownFrames = 12;
    static constexpr u32 PromotionBudget = 2;
    static constexpr u64 PromotionTexels = 32 * 1024;
    u32 BurstCount = 0;
    u64 LastInvalidationFrame = 0;
    bool Hot = false;
    bool SecondaryCacheReuseSeen = false;

    bool Expired(u64 frame) const
    { return LastInvalidationFrame && frame >= LastInvalidationFrame && frame - LastInvalidationFrame > CooldownFrames; }
    bool IsHot(u64 frame) const { return Hot && !Expired(frame); }
    bool UseFallback(u64 frame) const { return IsHot(frame) && !SecondaryCacheReuseSeen; }
    void RecordInvalidation(u64 frame)
    {
        if (Expired(frame)) *this = {};
        if (LastInvalidationFrame && frame >= LastInvalidationFrame && frame - LastInvalidationFrame <= WindowFrames)
            ++BurstCount;
        else BurstCount = 1;
        LastInvalidationFrame = frame;
        if (BurstCount >= Threshold) Hot = true;
    }
};
}
