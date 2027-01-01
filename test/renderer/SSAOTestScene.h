// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <vector>
#include "VulkanTestScene.h"
#include "WideMelon.h"

namespace melonDS::TestScenes
{
struct SSAOScene
{
    Vertex BackVertices[3]{}, FrontVertices[3]{};
    Polygon Back{}, Front{};

    explicit SSAOScene(GPU3D& gpu)
    {
        SetTriangle(gpu, Back, BackVertices);
        SetTriangle(gpu, Front, FrontVertices);
        // Angle the contact edge across the left boundary of the DS screen.
        for (int i = 0; i < 3; ++i)
        {
            const int offset = WideMelon::Enabled() && i == 0 ? 3 : 20;
            FrontVertices[i].FinalPosition[0] += offset;
            FrontVertices[i].HiresPosition[0] += offset * 16;
            Front.FinalZ[i] -= 0x50000;
        }
        gpu.RenderPolygonRAM[0] = &Back;
        gpu.RenderPolygonRAM[1] = &Front;
        gpu.RenderNumPolygons = 2;
    }

    void SetWBuffer(bool w) { Back.WBuffer = Front.WBuffer = w; }

    // Compare total RGB loss to allow for rounding in individual DS channels.
    static bool HalfStrength(const std::vector<u32>& raw, const std::vector<u32>& half,
                             const std::vector<u32>& full)
    {
        if (half.size() != raw.size() || full.size() != raw.size()) return false;
        s64 halfLoss = 0, fullLoss = 0;
        for (size_t i = 0; i < raw.size(); ++i)
        {
            for (int shift : {0, 8, 16})
            {
                const int original = (raw[i] >> shift) & 255;
                halfLoss += original - int((half[i] >> shift) & 255);
                fullLoss += original - int((full[i] >> shift) & 255);
            }
        }
        return fullLoss > 0 && 4 * fullLoss < 10 * halfLoss && 10 * halfLoss < 6 * fullLoss;
    }

    // GL returns both screens, Vulkan just the top.
    static bool HasContactShadow(const std::vector<u32>& raw, const std::vector<u32>& lcd, int scale)
    {
        if (raw.size() != lcd.size()) return false;
        const int width = WideMelon::Width() * scale;
        const int margin = (width - 256 * scale) / 2;
        bool left = !margin, center = false;
        for (size_t i = 0; i < raw.size(); ++i)
        {
            if (raw[i] == lcd[i]) continue;
            const int x = i % width;
            if (x < margin) left = true;
            else if (x < margin + 256 * scale) center = true;
            if (left && center) return true;
        }
        return false;
    }
};
}
