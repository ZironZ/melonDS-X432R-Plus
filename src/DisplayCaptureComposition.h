// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "types.h"

namespace melonDS
{

// The 2D compositor resolves window masks, layer order and effect ownership at
// native resolution. A backend may then evaluate a selected layer per subpixel.
struct DisplayCaptureCompositionPixel
{
    u32 WithoutLayer;
    u32 Other;
    // Bits 0-2 are the 2D color effect, bit 3 marks the selected layer on top,
    // and bit 4 marks an active substitution. Bits 8-12 and 16-20 hold weights.
    u32 Effect;
};

// A bitmap OBJ texel selected by the native sprite priority pass.
struct DisplayCaptureSpritePixel
{
    static constexpr u32 Valid = 1u << 31;
    static constexpr u32 FlipX = 1u << 30;
    static constexpr u32 FlipY = 1u << 29;
    static constexpr u32 Transpose = 1u << 28;
    static constexpr u32 TransformMask = FlipX | FlipY | Transpose;
    static constexpr u32 AddressMask = ~(Valid | TransformMask);

    static constexpr u32 ExactAffineTransform(s32 a, s32 b, s32 c, s32 d)
    {
        const auto unit = [](s32 value) { return value == 256 || value == -256; };
        if (unit(a) && b == 0 && c == 0 && unit(d))
            return Valid | (a < 0 ? FlipX : 0) | (d < 0 ? FlipY : 0);
        if (a == 0 && unit(b) && unit(c) && d == 0)
            return Valid | Transpose | (b < 0 ? FlipX : 0) | (c < 0 ? FlipY : 0);
        return 0;
    }
    // Window permission for the backdrop effect when a scaled texel is clear.
    static constexpr u32 BackdropEffects = 1u << 24;
    u32 Address;
    u32 Effect;
};

}
