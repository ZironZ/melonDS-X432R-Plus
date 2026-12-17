// SPDX-License-Identifier: GPL-3.0-or-later
#include "widescreen/Registry.h"
#include "NDS_Header.h"
#include "CRC32.h"
#include "sha1/sha1.hpp"
#include <algorithm>

namespace melonDS::WideGamePatches
{
// The SDK's backward LZ stream can leave an uncompressed prefix. The ARM9
// binary may also have an autoload suffix after the compressed static code.
bool Module::Load(Bytes rom, u32 offset, u32 size, u32 base, u32 packedEnd)
{
    if (!size || base < MainRAM || base - MainRAM >= MainRAMSize ||
        size > MainRAMSize - (base - MainRAM) || !rom.Contains(offset, size)) return false;
    Base = base;
    Data.assign(rom.Data + offset, rom.Data + offset + size);
    if (!packedEnd) return true;
    if (packedEnd < 8 || packedEnd > size) return false;
    const u32 footer = View().Word(packedEnd - 8);
    const u32 extra = View().Word(packedEnd - 4);
    const u32 headerSize = footer >> 24, packedSize = footer & 0xFFFFFF;
    if (headerSize < 8 || headerSize > packedSize || packedSize > packedEnd ||
        extra > MainRAMSize - (base - MainRAM) - size) return false;
    Data.insert(Data.begin() + packedEnd, extra, 0);
    const u32 prefix = packedEnd - packedSize;
    u32 in = packedEnd - headerSize, out = packedEnd + extra;
    while (out > prefix && in > prefix)
    {
        const u8 flags = Data[--in];
        for (unsigned bit = 0; bit < 8 && out > prefix; ++bit)
        {
            if (in <= prefix) return false;
            if (!(flags & (0x80 >> bit)))
            {
                --out;
                --in;
                if (out < in) return false;
                Data[out] = Data[in];
                continue;
            }
            if (in - prefix < 2) return false;
            in -= 2;
            const u32 distance = 3 + Data[in] + ((Data[in+1] & 15) << 8);
            const u32 count = 3 + (Data[in+1] >> 4);
            if (count > out - prefix || out - count < in || distance > packedEnd + extra - out)
                return false;
            for (unsigned i = 0; i < count; ++i)
            {
                --out;
                Data[out] = Data[out + distance];
            }
        }
    }
    return in == prefix && out == prefix;
}

bool LoadARM9(Bytes rom, const NDSHeader& header, Module& module)
{
    const u32 base = header.ARM9RAMAddress, size = header.ARM9Size, file = header.ARM9ROMOffset;
    if (!rom.Contains(file, size) || size < 0x800 || size > MainRAMSize ||
        header.ARM9EntryAddress != base + 0x800) return false;
    // Nitro module parameters contain the end of compressed static code
    // eight bytes before the SDK signature, in the uncompressed startup stub.
    for (u32 i = 0x808; i + 8 <= std::min(size, 0x4000u); i += 4)
    {
        if (rom.Word(file+i) != 0xDEC00621 || rom.Word(file+i+4) != 0x2106C0DE) continue;
        const u32 end = rom.Word(file+i-8);
        if (end && (end <= base || end - base < i+8 || end - base > size)) return false;
        return module.Load(rom, file, size, base, end ? end - base : 0);
    }
    return false;
}

bool LoadOverlay(Bytes rom, const NDSHeader& h, u32 id, Module& module)
{
    if (!rom.Contains(h.ARM9OverlayOffset, h.ARM9OverlaySize) || h.ARM9OverlaySize % 32 ||
        id >= h.ARM9OverlaySize / 32 || !rom.Contains(h.FATOffset, h.FATSize)) return false;
    const u32 record = h.ARM9OverlayOffset + id*32;
    const u32 index = rom.Word(record+24);
    if (rom.Word(record) != id || index >= h.FATSize/8) return false;
    const u32 file = h.FATOffset + index*8;
    const u32 start = rom.Word(file), end = rom.Word(file+4), flags = rom.Word(record+28);
    if (end <= start || !rom.Contains(start, end-start)) return false;
    const bool compressed = (flags & 0x01000000) != 0;
    const u32 size = compressed ? flags & 0xFFFFFF : rom.Word(record+8);
    return size && size <= end-start &&
           module.Load(rom, start, size, rom.Word(record+4), compressed ? size : 0) &&
           module.Data.size() == rom.Word(record+8);
}

static bool MatchesFix(Bytes rom, const NDSHeader& header, const WordPatchSet& profile)
{
    // 64-byte ARM9 windows start four instructions before each culling site.
    Module main;
    if (!LoadARM9(rom, header, main)) return false;
    for (unsigned i = 0; i < profile.Count; ++i)
    {
        const auto& patch = profile.Patches[i];
        if (main.Read(patch.Address) != patch.Original ||
            !main.Matches(patch.Address-16, 64, patch.ContextCRC)) return false;
    }
    return profile.Count != 0;
}

bool VisibilityProfile::MatchesROM(const NDSHeader& header, const u8* data, u32 length) const
{
    if (std::visit([&](const auto& fix) { return MatchesFix({data, length}, header, fix); }, Fix))
        return true;

    // A known whole cartridge still qualifies if a regional build differs
    // from the shared signatures. A partial payload hash cannot establish this.
    if (!KnownROMSize || length != KnownROMSize) return false;
    SHA1_CTX hash;
    RomSHA1 digest;
    SHA1Init(&hash);
    SHA1Update(&hash, data, length);
    SHA1Final(digest.data(), &hash);
    return MatchesSHA1(digest);
}

const VisibilityProfile* FindVisibilityCandidate(const char* gameCode, u8 revision)
{
    for (const auto& group : ProfileGroups)
        for (const auto& profile : group)
            if (std::memcmp(gameCode, profile.GameCode, 4) == 0 && revision == profile.Revision)
                return &profile;
    return nullptr;
}

const VisibilityProfile* MatchVisibilityROM(const NDSHeader& header, const u8* data, u32 length)
{
    const auto* profile = FindVisibilityCandidate(header.GameCode, header.ROMVersion);
    return profile && profile->MatchesROM(header, data, length) ? profile : nullptr;
}
}
