// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"
namespace melonDS
{
// Fixed square model products share the source's pinned 64-square allocations.
// 192 fits the existing byte-sized joined-region ABI without a sentinel change.
constexpr u32 OBJReconstructionExtent(u32 width,u32 height)
{
    const u32 extent=width>height?width:height;
    return !width||!height||extent>192?0u:extent>128?192u:extent>64?128u:64u;
}
constexpr u32 OBJReconstructionBlocks(u32 width,u32 height)
{
    const u32 extent=OBJReconstructionExtent(width,height);
    return extent*extent/(64*64);
}
}
