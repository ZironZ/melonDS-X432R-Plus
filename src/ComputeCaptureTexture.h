// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "DisplayCaptureLayout.h"
namespace melonDS
{
struct ComputeCaptureRoute
{
    u32 Blocks = 0, Publish = 0;
    bool Enhanced = false, NeedsNative = false;
};

struct ComputeCaptureMap
{
    u32 Blocks[16] {};
    u32 Packed = 0, Full = 0;

    // Low nibble identifies the physical page. Zero selects ordinary VRAM.
    u32 Descriptor(u32 page) const
    {
        const u32 mask = Blocks[page];
        const u32 bit = 1u << page;
        if (!mask || (mask & (mask-1)) || !((Packed ^ Full) & bit)) return 0;
        u32 physical = 0;
        while ((1u << physical) != mask) ++physical;
        return physical | ((Packed & bit) ? 0x10u : 0x20u);
    }

    ComputeCaptureRoute Resolve(u32 address, u32 width, u32 height) const
    {
        constexpr u32 page = DisplayCaptureLayout::BlockBytes;
        const u32 first = address / page;
        const u32 count = ((address % page) + width * height * 2 + page - 1) / page;
        ComputeCaptureRoute result;
        // A texture may span the entire aperture more than once.
        for (u32 i=0; i<count && i<16; ++i)
        {
            const u32 slot = (first+i)&15;
            result.Blocks |= Blocks[slot];
            if (Descriptor(slot))
                result.Enhanced = true;
            else
            {
                result.Publish |= Blocks[slot];
                result.NeedsNative = true;
            }
        }
        return result;
    }
};
}
