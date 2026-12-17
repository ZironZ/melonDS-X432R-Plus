// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>

#include "VulkanSupport.h"

namespace melonDS
{

// Retained physical capture texels viewed through the current texture mapping.
// Each page stores a native-texel offset into the device product buffer.
// The producer owns Pixels through completion of the raster submission.
struct VulkanCaptureTextureSource
{
    static constexpr u32 NoSource = ~0u;
    static constexpr u32 TextureBytes = 0x80000;
    static constexpr u32 PageBytes = 0x4000;
    static constexpr u32 PagePixels = PageBytes / sizeof(u16);
    static constexpr u32 PageCount = TextureBytes / PageBytes;
    static constexpr u32 WrapShift = 0;
    static constexpr u32 BaseShift = 4;

    VkDescriptorBufferInfo Pixels {};
    u32 Scale = 1;
    std::array<u32, PageCount> Pages;

    VulkanCaptureTextureSource() { Pages.fill(NoSource); }

    bool Intersects(u32 address, u32 bytes) const
    {
        if (!Pixels.buffer || !bytes)
            return false;
        const u64 count = (u64(address % PageBytes) + bytes + PageBytes - 1) / PageBytes;
        const u32 first = address / PageBytes;
        for (u32 page = 0; page < std::min<u64>(count, Pages.size()); ++page)
            if (Pages[(first + page) % Pages.size()] != NoSource)
                return true;
        return false;
    }
};

}
