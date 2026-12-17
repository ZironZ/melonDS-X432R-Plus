// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"
#include <array>
#include <cstring>
#include <vector>

namespace melonDS::WideGamePatches
{
// Bundled payloads are from DS-Homebrew/TWiLightMenu resources/widescreen at
// b9e9861b573178931e605a53099e6a584b1631ad. Original authors include
// gamemasterplc and the widescreen cheat collection contributors:
// https://gbatemp.net/threads/widescreen-cheats-for-ds-games-on-3ds.543212/
// https://gist.github.com/vaguerant/62210d3a091b062e59950a73f1f44d8e
// Collection provenance is not local emulator validation. Experimental matching
// deliberately uses its published game-code/header-CRC convention, not a claim
// that a translated or modified ROM has a verified executable fingerprint.
struct CommunityProfile
{
    const char* ID;
    u16 HeaderCRC;
    u16 Offset, Words;
    bool CustomAspect;
};
}
#include "WidePatchData.h"

namespace melonDS::WideGamePatches
{
inline const CommunityProfile* FindCommunity(const char* gameCode, u16 crc)
{
    const CommunityProfile* wildcard = nullptr;
    for (const auto& profile : CommunityProfiles)
    {
        if (std::memcmp(gameCode, profile.ID, 4)) continue;
        if (profile.HeaderCRC == crc) return &profile;
        if (profile.HeaderCRC == 0xFFFF) wildcard = &profile;
    }
    return wildcard;
}

constexpr bool ValidAspect(int width, int height)
{
    return width >= 1 && width <= 32 && height >= 1 && height <= 32 &&
        width * 3 >= height * 4 && width * 9 <= height * 32;
}
constexpr u32 AspectQ12(int width, int height)
{
    return ValidAspect(width, height) ? (4096u * width + height / 2) / height : 0;
}
inline bool SupportsAspect(const CommunityProfile& profile, int width, int height)
{
    return profile.CustomAspect ? ValidAspect(width, height) :
        width > 0 && height > 0 && width <= 32 && height <= 32 && width * 10 == height * 16;
}

// Bound inline payload reads before passing a bundled stream to the existing
// interpreter. Do not interpret inline ARM words as Action Replay operations.
inline bool ValidProgram(const std::vector<u32>& words)
{
    if (words.empty() || words.size() % 2) return false;
    for (size_t i = 0; i < words.size(); )
    {
        const u32 opcode = words[i], value = words[i + 1];
        i += 2;
        const unsigned operation = opcode >> 24;
        if ((operation >= 0xC0 && operation <= 0xCF && operation != 0xC0 && operation != 0xC5 && operation != 0xC6) ||
            (operation >= 0xDD && operation <= 0xDF) ||
            (operation == 0xD4 && (opcode & 0xFF) > 8)) return false;
        if (opcode >> 28 == 0xE)
        {
            const u64 payloadWords = ((u64(value) + 7) / 8) * 2;
            if (payloadWords > words.size() - i) return false;
            i += payloadWords;
        }
    }
    return true;
}

inline std::vector<u32> BuildCommunityCode(const CommunityProfile& profile, int width, int height)
{
    if (!SupportsAspect(profile, width, height) ||
        size_t(profile.Offset) + profile.Words > std::size(CommunityWords)) return {};
    std::vector<u32> code(CommunityWords + profile.Offset, CommunityWords + profile.Offset + profile.Words);
    if (profile.CustomAspect)
    {
        if (code.size() % 6) return {};
        for (size_t i = 0; i < code.size(); i += 6)
        {
            if ((code[i] >> 28) != 9 || (code[i+2] >> 28) != 1 ||
                (code[i] & 0x0FFFFFFF) != (code[i+2] & 0x0FFFFFFF) ||
                code[i+1] != 0x1555 || code[i+3] != 0x199A ||
                code[i+4] != 0xD2000000 || code[i+5] != 0) return {};
            code[i+3] = AspectQ12(width, height);
        }
    }
    return ValidProgram(code) ? code : std::vector<u32>{};
}

}
