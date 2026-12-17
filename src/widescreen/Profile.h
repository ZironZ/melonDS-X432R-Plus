// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "WordPatch.h"
#include <array>
#include <variant>

namespace melonDS
{
class NDS;
struct NDSHeader;
namespace PokemonWideMap { struct Layout; }
}

namespace melonDS::WideGamePatches
{
struct PhantomCamera;
struct SpiritTracksCamera;

struct FrameUpdate
{
    u32 Sites;
    const char* Message = nullptr;
};

struct WordPatchSet
{
    const WordPatch* Patches;
    unsigned Count;
    bool PredicateEntry;

    template<std::size_t N>
    constexpr WordPatchSet(const WordPatch (&patches)[N], bool predicateEntry = false)
        : Patches(patches), Count(N), PredicateEntry(predicateEntry)
    {
        static_assert(N > 0 && N <= 32, "Each patch site needs one result bit");
    }
};

using RomSHA1 = std::array<u8,20>;

// A zero ROM size uses only the verified code and data ranges.
struct VisibilityProfile
{
    const char* Name;
    const char* GameCode;
    u8 Revision;
    u32 KnownROMSize;
    RomSHA1 DecryptedSHA1;
    RomSHA1 EncryptedSHA1;
    using FixType = std::variant<WordPatchSet, const PhantomCamera*, const SpiritTracksCamera*,
                                 const PokemonWideMap::Layout*>;
    FixType Fix;
    const RomSHA1* AlternateHashes = nullptr;
    unsigned AlternateHashCount = 0;

    template<class T>
    const T* Layout() const
    {
        const auto* layout = std::get_if<const T*>(&Fix);
        return layout ? *layout : nullptr;
    }

    bool MatchesROM(const NDSHeader& header, const u8* data, u32 length) const;

    bool MatchesSHA1(const RomSHA1& digest) const
    {
        if (!KnownROMSize) return false;
        if (digest == DecryptedSHA1 || digest == EncryptedSHA1) return true;
        for (unsigned i = 0; i < AlternateHashCount; ++i)
            if (digest == AlternateHashes[i]) return true;
        return false;
    }
};

FrameUpdate UpdateVisibility(const VisibilityProfile& profile, NDS& nds, bool enabled, int width, int height);
const VisibilityProfile* FindVisibilityCandidate(const char* gameCode, u8 revision);
const VisibilityProfile* MatchVisibilityROM(const NDSHeader& header, const u8* data, u32 length);

inline bool SupportsVisibilityView(int width, int height)
{
    // These bypasses do not contain aspect/FOV constants. All profiles are
    // available for expanded views; a native view does not need the bypass.
    return width > 256 || height > 192;
}

template<typename Read, typename Write>
u32 ApplyWordPatches(const WordPatchSet& profile, u32 arm9PC, Read read, Write write)
{
    if (profile.PredicateEntry)
    {
        const u32 entry = profile.Patches[0].Address;
        // Do not replace an entry while its original prologue may be in flight.
        // R15 includes the ARM pipeline offset. Retry on the next regular IRQ.
        if (arm9PC >= entry && arm9PC < entry + 16) return 0;
        // A return stub is one unit: never leave a modified/partial prologue
        // paired with our BX LR, or repair over another cheat's instructions.
        for (unsigned i = 0; i < profile.Count; ++i)
            if (read(profile.Patches[i].Address) != profile.Patches[i].Original) return 0;
    }
    u32 mask = 0;
    for (unsigned i = 0; i < profile.Count; ++i)
    {
        const auto& p = profile.Patches[i];
        if (read(p.Address) != p.Original) continue;
        write(p.Address, p.Replacement);
        mask |= 1u << i;
    }
    return mask;
}
}
