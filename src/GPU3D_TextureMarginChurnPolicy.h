// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"
#include <algorithm>

namespace melonDS
{
struct TextureMarginChurnEntry
{
    u64 WindowStartFrame = 0;
    u64 SuppressedUntilFrame = 0;
    u64 LastSeenFrame = 0;
    u32 NewVariantCount = 0;
    static constexpr u32 WindowFrames=30, CooldownFrames=180;
    static constexpr u32 UnfilteredLimit=4, FilteredLimit=2;
    static constexpr u32 NewVariantsPerFrame=2, VariantsPerBase=16;
    bool ShouldSuppress(u64 frame,u32 limit)
    {
        LastSeenFrame = frame;

        if (SuppressedUntilFrame > frame)
            return true;

        if (SuppressedUntilFrame != 0 && SuppressedUntilFrame <= frame)
        {
            WindowStartFrame = frame;
            SuppressedUntilFrame = 0;
            NewVariantCount = 0;
            return false;
        }

        if (WindowStartFrame == 0 ||
            frame - WindowStartFrame > WindowFrames)
        {
            WindowStartFrame = frame;
            NewVariantCount = 0;
            return false;
        }

        return NewVariantCount >= limit;
    }
    void RecordMiss(u64 frame,u32 limit)
    {
        LastSeenFrame = frame;

        if (WindowStartFrame == 0 ||
            frame - WindowStartFrame > WindowFrames ||
            (SuppressedUntilFrame != 0 && SuppressedUntilFrame <= frame))
        {
            WindowStartFrame = frame;
            SuppressedUntilFrame = 0;
            NewVariantCount = 0;
        }

        NewVariantCount++;
        if (NewVariantCount >= limit)
            SuppressedUntilFrame = frame + CooldownFrames;
    }
    bool Expired(u64 frame)const
    {
        return std::max(LastSeenFrame+CooldownFrames,SuppressedUntilFrame)<frame;
    }
};
}
