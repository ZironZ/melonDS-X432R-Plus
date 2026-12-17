// Copyright 2016-2026 melonDS team
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "types.h"

namespace melonDS
{

// Hybrid presentation temporarily keeps the current source when the LCD
// route changes. Count observed scanlines so both renderers classify the
// same short screen-swap excursion, including transitions within a frame.
class PresentationRouteGuard
{
public:
    void BeginFrame() { if (HoldFrames) --HoldFrames; }
    bool Active() const { return HoldFrames != 0; }

    void Observe(bool swap, u32 modeA, u32 modeB, u16 brightnessA, u16 brightnessB)
    {
        const Route route {swap, modeA, modeB};
        if (StableLines)
        {
            const bool modesChanged = route.ModeA != Last.ModeA || route.ModeB != Last.ModeB;
            const bool swapOnly = !modesChanged && route.Swap != Last.Swap;
            const bool direct = modeA == 1 && modeB == 1;
            const u32 brightnessMode = brightnessA >> 14;
            const bool directFade = direct && brightnessA == brightnessB &&
                (brightnessMode == 1 || brightnessMode == 2) && (brightnessA & 31);
            if (modesChanged)
            {
                ExcursionLines = 0;
                HoldFrames = 2;
            }
            else if (swapOnly && !ExcursionLines && !directFade &&
                     StableLines >= (direct ? 48u : 6u) * 192)
            {
                BaselineSwap = Last.Swap;
                ExcursionLines = 1;
            }
            if (swapOnly || modesChanged) StableLines = 0;
        }
        if (ExcursionLines)
        {
            HoldFrames = 2;
            if (route.Swap == BaselineSwap || ExcursionLines == 32 * 192)
                ExcursionLines = 0;
            else
                ++ExcursionLines;
        }
        Last = route;
        if (StableLines != ~0u) ++StableLines;
    }

private:
    struct Route { bool Swap; u32 ModeA, ModeB; };
    Route Last {};
    u32 StableLines = 0, ExcursionLines = 0, HoldFrames = 0;
    bool BaselineSwap = false;
};

}
