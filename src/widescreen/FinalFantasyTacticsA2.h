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
inline constexpr WordPatch FFTA2Cull[] = {
    {0x0208B0BC,0xE92D4008,0xE3A00001,0x467781FF}, {0x0208B0C0,0xE1D0E0F0,0xE12FFF1E,0x686A9120}};

inline constexpr WordPatch FFTA2CullEUR[] = {
    FFTA2Cull[0].At(0x0208B0C4, 0x467781FF),
    FFTA2Cull[1].At(0x0208B0C8, 0x686A9120)
};
inline constexpr WordPatch FFTA2CullJPN[] = {
    FFTA2Cull[0].At(0x0208A2B8, 0x467781FF),
    FFTA2Cull[1].At(0x0208A2BC, 0x686A9120)
};

inline constexpr VisibilityProfile FinalFantasyTacticsA2Profiles[] = {
    {"Final Fantasy Tactics A2", "A6FE", 0, 0, {}, {},
        WordPatchSet{FFTA2Cull, true}},
    {"Final Fantasy Tactics A2", "A6FP", 0, 0, {}, {},
        WordPatchSet{FFTA2CullEUR, true}},
    {"Final Fantasy Tactics A2", "A6FJ", 0, 0, {}, {},
        WordPatchSet{FFTA2CullJPN, true}}
};
}
