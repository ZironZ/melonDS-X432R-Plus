// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <vector>
#include "types.h"

namespace melonDS
{
// Explicit copy provenance, not image recognition. RAM writes need no extra
// write barrier: every consumed row must still equal the retained source bytes.
class CaptureCopyTracker
{
public:
    static constexpr u32 RowBytes = 512, ImageBytes = RowBytes * 192;
    static constexpr size_t Capacity = 4;
    struct Record
    {
        u32 Address = 0;
        u64 Generation = 0;
        std::vector<u8> Bytes;
    };
    struct Row
    {
        size_t Slot;
        u64 Generation;
        u32 Y;
    };
    void Reset()
    {
        for (auto& record : Records) record.Generation = 0;
        Links = {};
        // Never reuse a generation held by an in-flight frame proof.
    }
    // Track DMA writes and identify RAM destinations that could hold a full capture.
    std::optional<u32> ObserveDMA(u32 source, u32 destination, u32 bytes, u32 ramMask)
    {
        if ((destination >> 24) == 6 && destination < 0x06400000)
        {
            NoteCopy((source >> 24) == 2 ? source & ramMask : 0xFFFFFFFFu, destination, bytes);
            return {};
        }
        if ((destination >> 24) != 2)
            return {};
        const u32 address = destination & ramMask;
        InvalidateRAMRange(address, bytes);
        // A contiguous bus transfer can wrap through the main RAM mirror.
        const u32 remaining = ramMask - address + 1;
        if (bytes > remaining) InvalidateRAMRange(0, bytes - remaining);
        if ((address & 1) || bytes != ImageBytes || static_cast<u64>(address) + bytes > static_cast<u64>(ramMask) + 1)
            return {};
        return address;
    }

    // The core supplies the allocation proof. At the end of a long DMA
    // the bank may already have changed. Do not attach the newer GPU image
    // to an older RAM copy. Call only for a verified full LCDC source.
    static bool MatchesBank(const u8* ram, const u8* bank)
    {
        return std::memcmp(ram, bank, ImageBytes) == 0;
    }

    static bool IsOpaque(const u8* bytes)
    {
        for (u32 i = 1; i < ImageBytes; i += 2)
            if (!(bytes[i] & 0x80))
                return false;
        return true;
    }

    void InvalidateVRAMLinks() { Links = {}; }
    bool HasVRAMLinks() const
    {
        return std::any_of(Links.begin(), Links.end(), [](const auto& link) { return link.Generation != 0; });
    }

    size_t Store(u32 address, const u8* bytes)
    {
        size_t slot = 0;
        for (size_t i = 0; i < Capacity; ++i)
        {
            if (Records[i].Generation && Records[i].Address == address) { slot = i; break; }
            if (Records[i].Generation < Records[slot].Generation) slot = i;
        }
        auto& record = Records[slot];
        record.Address = address;
        record.Generation = ++Generation;
        record.Bytes.assign(bytes, bytes + ImageBytes);
        return slot;
    }
    void Invalidate(size_t slot) { Records[slot].Generation = 0; }
    void InvalidateRAMRange(u32 address, u32 bytes)
    {
        for (auto& record : Records)
            if (record.Generation && static_cast<u64>(address) < static_cast<u64>(record.Address) + ImageBytes &&
                static_cast<u64>(record.Address) < static_cast<u64>(address) + bytes)
                record.Generation = 0;
    }
    const Record& Get(size_t slot) const { return Records[slot]; }
    void NoteCopy(u32 source, u32 destination, u32 bytes)
    {
        for (auto& link : Links)
            if (link.Generation && static_cast<u64>(destination) < static_cast<u64>(link.Destination) + link.Bytes &&
                static_cast<u64>(link.Destination) < static_cast<u64>(destination) + bytes)
                link.Generation = 0;
        // Only the two proven layouts. A whole bitmap needs one link,
        // not one link for each of 192 rows. Recheck every row on use.
        if (bytes != RowBytes && bytes != ImageBytes) return;
        if (bytes == ImageBytes && ((destination & (RowBytes-1)) ||
            (destination & 0x1ffffu) + bytes > 0x20000u)) return;
        for (size_t slot = 0; slot < Capacity; ++slot)
        {
            const auto& record = Records[slot];
            if (!record.Generation || source < record.Address ||
                static_cast<u64>(source) + bytes > static_cast<u64>(record.Address) + ImageBytes ||
                (source - record.Address) % RowBytes) continue;
            auto* link = &Links[0];
            for (auto& candidate : Links)
                if (candidate.Generation < link->Generation) link = &candidate;
            *link = {destination, slot, record.Generation, (source - record.Address) / RowBytes, bytes};
            return;
        }
    }
    std::optional<Row> Match(u32 destination, const u8* bytes) const
    {
        for (const auto& link : Links)
        {
            const u32 offset = destination - link.Destination;
            if (!link.Generation || offset >= link.Bytes || offset % RowBytes) continue;
            const auto& record = Records[link.Slot];
            const u32 y = link.Y + offset / RowBytes;
            if (record.Generation == link.Generation &&
                !std::memcmp(bytes, record.Bytes.data() + y * RowBytes, RowBytes))
                return Row{link.Slot, link.Generation, y};
        }
        return {};
    }
    // Read the exact logical bitmap row without forcing a flattened VRAM copy.
    // DS mappings OR aliased banks; small banks wrap within their own mask.
    std::optional<Row> MatchMapped(u32 destination,u32 address,u32 mapping,
        const u8* const* banks,const u32* masks) const
    {
        if(!mapping||(mapping&~0x1FFu)||!HasVRAMLinks())return {};
        if(!(mapping&(mapping-1)))
        {
            const u32 bank=__builtin_ctz(mapping),offset=address&masks[bank];
            if(offset+RowBytes<=masks[bank]+1)return Match(destination,banks[bank]+offset);
        }
        std::array<u8,RowBytes> row{};
        for(u32 bank=0;bank<9;++bank)if(mapping&(1u<<bank))
            for(u32 x=0;x<RowBytes;++x)row[x]|=banks[bank][(address+x)&masks[bank]];
        return Match(destination,row.data());
    }
private:
    struct Link
    {
        u32 Destination = 0;
        size_t Slot = 0;
        u64 Generation = 0;
        u32 Y = 0;
        u32 Bytes = 0;
    };
    std::array<Record, Capacity> Records;
    std::array<Link, 8> Links {};
    u64 Generation = 0;
};

struct CopiedCaptureFrameProof
{
    int Rows = 0;
    size_t Slot = 0;
    u64 Generation = 0;
    bool Rejected = false, Consumed = false;
    void Observe(int line, const std::optional<CaptureCopyTracker::Row>& row)
    {
        if (Consumed) { Rejected = true; return; }
        if (Rejected) return;
        if (!row || line < 0 || line >= 192 || row->Y != static_cast<u32>(line) ||
            (Rows && (row->Slot != Slot || row->Generation != Generation)) ||
            (line != Rows && line != Rows - 1))
        { Rejected = true; return; }
        Slot = row->Slot;
        Generation = row->Generation;
        if (line == Rows) ++Rows;
    }
    bool Complete() const { return !Consumed && !Rejected && Rows == 192; }
    bool Consume()
    {
        const bool complete = Complete();
        Consumed = true;
        return complete;
    }
};
}
