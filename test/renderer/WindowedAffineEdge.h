// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "types.h"
#include <vector>

namespace melonDS::WindowedAffineEdge
{
// Repeat this pair of rows in a single tile, with index zero transparent.
// At x + 0.375 and y = 33 (source y = 16.75), the four taps visit a 2x2
// square rooted at the native sample. The even columns have 3, 2, 1 and
// 2 visible taps. Odd columns must keep their backdrop colour.
constexpr u8 TileRows[16] = {1,0,1,0,1,0,1,0, 2,2,2,0,0,0,0,2};

inline bool Check(const std::vector<u32>& exact, const std::vector<u32>& filtered)
{
    constexpr u32 start = 33 * 256 + 32;
    const auto rgb6 = [](u32 pixel) { return (pixel >> 2) & 0x003f3f3fu; };
    const u32 first = rgb6(exact[start]);
    const u32 second = rgb6(exact[start + 256]);
    const u32 backdrop = rgb6(exact[start - 1]);
    if (first == second || first == backdrop || second == backdrop) return false;
    for (u32 x = 0; x < 8; ++x)
    {
        if (rgb6(exact[start + x]) != (x % 2 ? backdrop : first)) return false;
        if ((x % 2 || x == 4) && filtered[start + x] != exact[start + x]) return false;
    }
    for (u32 shift : {0u, 8u, 16u})
    {
        const auto channel = [shift](u32 c) { return (c >> shift) & 63u; };
        const u32 a = channel(first), b = channel(second);
        if (channel(rgb6(filtered[start])) != (a + b + b + 1) / 3 ||
            channel(rgb6(filtered[start + 2])) != (a + b + 1) / 2 ||
            channel(rgb6(filtered[start + 6])) != (a + b + 1) / 2) return false;
    }
    return true;
}
}
