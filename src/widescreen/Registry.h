// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "MarioKartDS.h"
#include "PhantomHourglass.h"
#include "DragonQuestJoker.h"
#include "FinalFantasyTacticsA2.h"
#include "PokemonGen5.h"
#include "SpiritTracks.h"

namespace melonDS::WideGamePatches
{
struct ProfileGroup
{
    const VisibilityProfile* Profiles;
    std::size_t Count;

    template<std::size_t N>
    constexpr ProfileGroup(const VisibilityProfile (&profiles)[N]) : Profiles(profiles), Count(N) {}

    constexpr const VisibilityProfile* begin() const { return Profiles; }
    constexpr const VisibilityProfile* end() const { return Profiles + Count; }
};

inline constexpr ProfileGroup ProfileGroups[] = {
    MarioKartDSProfiles, DragonQuestJokerProfiles, FinalFantasyTacticsA2Profiles,
    PokemonGen5Profiles, PhantomHourglassProfiles, SpiritTracksProfiles
};

template<class Read, class Write>
FrameUpdate ApplyFrame(const WordPatchSet& words, bool enabled, int, int, u32 pc, Read read, Write write)
{
    return {enabled ? ApplyWordPatches(words, pc, read, write) : 0};
}

template<class Read, class Write>
FrameUpdate ApplyFrame(const VisibilityProfile& profile, bool enabled, int width, int height, u32 pc, Read read, Write write)
{
    return std::visit([&](const auto& fix) {
        return ApplyFrame(fix, enabled, width, height, pc, read, write);
    }, profile.Fix);
}
}
