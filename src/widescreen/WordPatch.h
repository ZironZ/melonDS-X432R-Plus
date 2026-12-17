// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../types.h"

namespace melonDS::WideGamePatches
{
struct WordPatch
{
    u32 Address, Original, Replacement;
    u32 ContextCRC = 0;

    constexpr WordPatch At(u32 address, u32 contextCRC) const
    {
        return {address, Original, Replacement, contextCRC};
    }
};
}
