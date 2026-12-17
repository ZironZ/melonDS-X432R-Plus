// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../types.h"
#include <cstddef>

namespace melonDS { class NDS; }

namespace melonDS::WideGamePatches
{
struct VisibilityProfile;

// Cartridge-selected ARM9 Thumb hooks. The RAM mask is latched by the console at boot.
struct ThumbHooks
{
    const u32* Addresses = nullptr;
    std::size_t Count = 0;
    u32 RAMMask = 0;
    bool (*EnabledAtBoot)() = nullptr;
    void (*OnEntry)(NDS&, const VisibilityProfile&, u32) = nullptr;

    bool Contains(u32 address) const
    {
        for (std::size_t i = 0; i < Count; ++i)
            if (Addresses[i] == address) return true;
        return false;
    }
};

constexpr u32 RetailDSRAMMask = 0x3FFFFF;
constexpr u32 ExpandedDSRAMMask = 0x7FFFFF;

struct RendererRules
{
    bool PaddedBoxTest = false;
    bool DistantScenery = false;
};

ThumbHooks GetBootHooks(const VisibilityProfile* profile);
RendererRules FindRendererRules(const char* gameCode);
bool HasFramePatch(const VisibilityProfile* profile);
}
