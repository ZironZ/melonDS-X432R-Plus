// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "Profile.h"

namespace melonDS::WideGamePatches
{
// The first six writes are the locally tested renderer-compatible subset from
// gamemasterplc's Mario Kart USA code. These are broad bypasses, not parameterized
// frustum corrections.
inline constexpr WordPatch MarioKartCull[] = {
    {0x020D4D10,0x1A000005,0xE1A00000,0x0E477422}, {0x020D4D1C,0x0A000002,0xE1A00000,0xB2D67D76},
    {0x020D4C84,0x1A000013,0xE1A00000,0x69E989DF}, {0x020D4C90,0x0A000010,0xE1A00000,0x7DCA4A2A},
    {0x020E1E6C,0x1A000004,0xE1A00000,0x55B7B12C}, {0x020ED80C,0x1A000056,0xE1A00000,0xE48F534C},
    // Locally traced racer camera loop (2026-11-01): ignore its side-plane
    // rejection result. Retain the earlier behind-camera test and subsequent
    // distance/LOD checks, plus their normal model/shadow visibility updates.
    // The object-only six-write subset above does not cover this racer path.
    {0x02086C50,0xE59D0000,0xE3A00000,0x9EFD0C59}};
inline constexpr WordPatch MarioKartCullJPN[] = {
    MarioKartCull[0].At(0x020D4CEC, 0x0E477422),
    MarioKartCull[1].At(0x020D4CF8, 0xB2D67D76),
    MarioKartCull[2].At(0x020D4C60, 0x69E989DF),
    MarioKartCull[3].At(0x020D4C6C, 0x7DCA4A2A),
    MarioKartCull[4].At(0x020E1E48, 0x55B7B12C),
    MarioKartCull[5].At(0x020ED7E8, 0x2FE90DA7),
    MarioKartCull[6].At(0x02086D90, 0x9EFD0C59)
};
inline constexpr WordPatch MarioKartCullKOR[] = {
    MarioKartCull[0].At(0x020D1554, 0xB9F82C93),
    MarioKartCull[1].At(0x020D1560, 0x04878E56),
    MarioKartCull[2].At(0x020D14D0, 0x4FF9472E),
    MarioKartCull[3].At(0x020D14DC, 0x7DCA4A2A),
    MarioKartCull[4].At(0x020DE180, 0x067B0BD9),
    MarioKartCull[5].At(0x020E96A4, 0x7115F212),
    MarioKartCull[6].At(0x0208524C, 0x9EFD0C59)
};

inline constexpr VisibilityProfile MarioKartDSProfiles[] = {
    {"Mario Kart DS", "AMCE", 0, 0, {}, {},
        WordPatchSet{MarioKartCull}},
    {"Mario Kart DS", "AMCP", 0, 0, {}, {},
        WordPatchSet{MarioKartCull}},
    {"Mario Kart DS", "AMCJ", 0, 0, {}, {},
        WordPatchSet{MarioKartCullJPN}},
    {"Mario Kart DS", "AMCK", 0, 0, {}, {},
        WordPatchSet{MarioKartCullKOR}}
};
}
