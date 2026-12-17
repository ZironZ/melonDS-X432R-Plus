// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"

namespace melonDS::TexturePromotion
{
// Reconstruction scheduling, independent of cache storage or graphics API.
// Source invalidation must restart the age/use counters. Readiness is queued
// on a use; the following frame promotes at most Budget entries.
constexpr u32 MinimumUses = 2;
constexpr u64 StableFrames = 8;
constexpr u32 Budget = 1;

constexpr bool Ready(u32 uses, u64 firstSeen, u64 frame)
{
    return uses >= MinimumUses && frame >= firstSeen && frame - firstSeen >= StableFrames;
}
}
