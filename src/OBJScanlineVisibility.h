// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstring>
#include "OBJGeometry.h"
#include "NonStupidBitfield.h"

namespace melonDS
{
// Geometry-only OAM admission, independent of source memory or rendering API.
// Exact snapshot comparison also catches direct OAM writes in replay/tests.
class OBJScanlineVisibility
{
public:
    NonStupidBitField<128> Find(const u16* oam, u32 line, bool includeWindows = false)
    {
        if (!Valid || IncludeWindows != includeWindows || std::memcmp(Snapshot.data(), oam, sizeof(Snapshot)))
        {
            IncludeWindows = includeWindows;
            std::memcpy(Snapshot.data(), oam, sizeof(Snapshot));
            Valid = true;
            Ready = false;
            // Do not build 256 rows for OAM that changes every scanline.
            NonStupidBitField<128> visible;
            visible.Clear();
            WindowOnLCD = false;
            for (u32 i = 0; i < 128; ++i)
            {
                u32 first, height;
                if (!Bounds(i, first, height)) continue;
                if (((line - first) & 255) < height) visible[i] = true;
                if (((Snapshot[i*4] >> 10) & 3) == 2 && (first < 192 || first + height > 256))
                    WindowOnLCD = true;
            }
            return visible;
        }
        if (!Ready)
        {
            for (auto& row : Rows) row.Clear();
            for (u32 i = 0; i < 128; ++i)
            {
                u32 first, height;
                if (!Bounds(i, first, height)) continue;
                for (u32 y = 0; y < height; ++y) Rows[(first + y) & 255][i] = true;
            }
            Ready = true;
        }
        return Rows[line & 255];
    }

    // Full visible OAM range, including sprites wrapping through scanline zero.
    bool HasWindowOnLCD() const { return WindowOnLCD; }

private:
    bool Bounds(u32 index, u32& first, u32& height) const
    {
        const auto* oam = Snapshot.data() + index * 4;
        const u32 mode = (oam[0] >> 10) & 3;
        if (((oam[0] >> 8) & 3) == 2 || (mode == 2 && !IncludeWindows) || (mode == 3 && !(oam[2] >> 12))) return false;
        const auto geometry = OBJGeometry::Decode(oam[0], oam[1]);
        const s32 x = s32(oam[1] << 23) >> 23;
        if (x <= -geometry.BoundWidth) return false;
        first = oam[0] & 255;
        height = geometry.BoundHeight;
        return true;
    }

    std::array<u16, 512> Snapshot {};
    std::array<NonStupidBitField<128>, 256> Rows;
    bool Valid = false;
    bool Ready = false;
    bool IncludeWindows = false;
    bool WindowOnLCD = false;
};
}
