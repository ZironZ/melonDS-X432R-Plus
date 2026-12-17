// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "TiledBGSourceLayout.h"
#include "VRAMUploadSnapshot.h"
#include <cstring>

namespace melonDS::MovieCoverage
{
// Only a complete, untransformed direct bitmap can replace the LCD.
// Test the bytes the compositor sees, not the detector's previous picture.
inline bool OpaqueRow(const u8* memory, u32 bytes, u32 address)
{
    if (bytes < 512 || address > bytes - 512) return false;
    u32 bits = ~0u;
    for (u32 x = 0; x < 512; x += 4)
    {
        u32 pair;
        std::memcpy(&pair, memory + address + x, sizeof(pair));
        bits &= pair;
    }
    return (bits & 0x80008000u) == 0x80008000u;
}

// A subtitle layer can stay enabled between lines of dialogue. Check the
// complete tile row so horizontal scroll and flips cannot reveal a missed dot.
inline bool EmptyTextRow(const u8* memory, u32 bytes, const TiledBGSourceLayout& layout, u32 y,
                         const VRAMUploadSnapshot* snapshot = nullptr)
{
    if ((bytes != 128*1024 && bytes != 512*1024) || layout.Type > 1 || layout.Clamp ||
        (layout.Width != 256 && layout.Width != 512) || (layout.Height != 256 && layout.Height != 512) ||
        (layout.MapOffset & 1) || (layout.TileOffset & 63)) return false;
    y &= layout.Height - 1;
    const u32 pitch = layout.Type ? 8 : 4;
    for (u32 x = 0; x < layout.Width; x += 8)
    {
        const u32 address = layout.MapAddress(x, y) & (bytes - 1);
        if (snapshot && !snapshot->IsUploaded(address)) return false;
        const u32 entry = memory[address] | (u32(memory[address+1]) << 8);
        const u32 row = (y & 7) ^ ((entry & 0x800) ? 7 : 0);
        const u32 tile = (layout.TileOffset + pitch * (8 * layout.TileIndex(entry) + row)) & (bytes - 1);
        if (snapshot && !snapshot->IsUploaded(tile)) return false;
        u64 pixels = 0;
        std::memcpy(&pixels, memory + tile, pitch);
        if (pixels) return false;
    }
    return true;
}
}
