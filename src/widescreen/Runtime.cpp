// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "Registry.h"
#include "../NDS.h"

namespace melonDS::WideGamePatches
{
FrameUpdate UpdateVisibility(const VisibilityProfile& profile, NDS& nds, bool enabled, int width, int height)
{
    auto read = [&nds](u32 address) { return nds.ARM7Read32(address); };
    auto write = [&nds](u32 address, u32 value) { nds.ARM7Write32(address, value); };
    return ApplyFrame(profile, enabled, width, height, nds.ARM9.R[15], read, write);
}

ThumbHooks GetBootHooks(const VisibilityProfile* profile)
{
    if (const auto* map = profile ? profile->Layout<PokemonWideMap::Layout>() : nullptr)
        return PokemonMapHooks(*map);
    return {};
}

bool HasFramePatch(const VisibilityProfile* profile)
{
    return profile && !profile->Layout<PokemonWideMap::Layout>();
}

RendererRules FindRendererRules(const char* gameCode)
{
    if (SupportsB2W2RendererFixes(gameCode)) return {true, true};
    return {};
}
}
