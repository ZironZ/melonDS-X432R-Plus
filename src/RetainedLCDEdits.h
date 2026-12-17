// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "types.h"
#include <algorithm>
#include <array>
#include <bitset>

namespace melonDS
{
// Valid denotes complete half-rows. An edited half can retain the pixels
// outside [begin,end) until its producer replaces the underlying image.
// This is LCD history only, never a validity test for guest feedback.
struct RetainedLCDEdits
{
    std::bitset<384> Valid;
    std::array<u16,384> Edits {};
    std::bitset<192> DirtyRows, FilterRows;
    u32 CachedRadius = ~0u;

    void Reset(bool complete = false)
    {
        if (complete) Valid.set();
        else Valid.reset();
        if (DirtyRows.any()) Edits.fill(0);
        DirtyRows.reset();
        CachedRadius = ~0u;
    }

    void Discard(u32 chunk)
    {
        Valid.reset(chunk);
        if (Edits[chunk])
        {
            Edits[chunk] = 0;
            if (!Edits[chunk^1u])
            {
                DirtyRows.reset(chunk/2);
                CachedRadius = ~0u;
            }
        }
    }

    void Write(u32 offset, u32 bytes)
    {
        if (!bytes || offset >= 256*192*2) return;
        const u32 end = (offset + std::min(bytes, 256*192*2 - offset) + 1) / 2;
        for (u32 x = offset/2; x < end;)
        {
            const u32 chunk = x/128, stop = std::min(end, (chunk+1)*128);
            auto& edit = Edits[chunk];
            if (Valid[chunk] || edit)
            {
                const u32 left = std::min(x%128, edit ? u32(edit >> 8) : 128u);
                const u32 right = std::max(stop - chunk*128, edit & 255u);
                edit = u16((left << 8) | right);
                if (Valid[chunk])
                {
                    Valid.reset(chunk);
                    DirtyRows.set(chunk/2);
                    CachedRadius = ~0u;
                }
            }
            x = stop;
        }
    }

    // Snapshot both halves at scanout. Keep the existing complete-half
    // bits, and encode partial halves as 7-bit clean prefix/suffix lengths.
    // A fully dirty or unavailable half contributes zero.
    u32 Latch(u32 y, u32 radius)
    {
        const u32 valid = u32(Valid[2*y]) | (u32(Valid[2*y+1]) << 1);
        if (DirtyRows.none()) return valid;
        if (CachedRadius != radius)
        {
            CachedRadius = radius;
            FilterRows = DirtyRows;
            for (u32 distance = 1; distance <= radius; ++distance)
                FilterRows |= (DirtyRows << distance) | (DirtyRows >> distance);
            // Limit extra transfer regions per bank. Decide before latching
            // so the dense fallback retains untouched rows, even inside the
            // filter margin. Already scanned rows keep their own decision.
            if (FilterRows.count() > 64) FilterRows.reset();
        }
        if (!FilterRows[y]) return valid;
        u32 result = 0;
        for (u32 half = 0; half < 2; ++half)
        {
            if (!(valid & (1u << half)) && !Edits[2*y+half]) continue;
            const int origin = int(half)*128;
            int left = 128, right = 0;
            const u32 first = y > radius ? y-radius : 0;
            const u32 last = std::min(191u, y+radius);
            for (u32 i = first*2; i < (last+1)*2; ++i)
            {
                const u16 edit = Edits[i];
                if (!edit) continue;
                const int dx = int(i&1)*128 - origin;
                const int begin = dx + (edit >> 8) - int(radius);
                const int end = dx + (edit & 255) + int(radius);
                if (begin >= 128 || end <= 0) continue;
                left = std::min(left, begin);
                right = std::max(right, end);
            }
            if (!right) result |= 1u << half;
            else
            {
                const u32 span = u32(std::max(0,left)) | (u32(std::max(0,128-right)) << 7);
                result |= span << (3 + 14*half);
            }
        }
        return result;
    }
};
}
