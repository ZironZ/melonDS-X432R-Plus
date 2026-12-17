// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "Profile.h"

namespace melonDS::WideGamePatches
{
// These return-visible entry replacements reproduce the isolated October 24
// interpreter probes. They bypass the entire selected predicate, including
// non-drawing callers; they are opt-in experiments, not selective FOV bounds.
// Original entry words were checked in the saved-RAM disassemblies.
inline constexpr WordPatch JokerCull[] = {
    {0x02036608,0xE92D41F0,0xE3A00001,0x6526B71E}, {0x0203660C,0xE1A07000,0xE12FFF1E,0x32C23FD9}};
inline constexpr WordPatch JokerCullEUR[] = {
    JokerCull[0].At(0x020365DC, 0xAA43FA9C),
    JokerCull[1].At(0x020365E0, 0x1E811F39)
};
inline constexpr WordPatch JokerCullJPN[] = {
    JokerCull[0].At(0x02039024, 0xD3A3A384),
    JokerCull[1].At(0x02039028, 0x9C41506C)
};

inline constexpr VisibilityProfile DragonQuestJokerProfiles[] = {
    {"Dragon Quest Monsters: Joker", "AJRE", 0, 0, {}, {},
        WordPatchSet{JokerCull, true}},
    {"Dragon Quest Monsters: Joker", "AJRP", 0, 0, {}, {},
        WordPatchSet{JokerCullEUR, true}},
    {"Dragon Quest Monsters: Joker", "AJRJ", 0, 0, {}, {},
        WordPatchSet{JokerCullJPN, true}}
};
}
