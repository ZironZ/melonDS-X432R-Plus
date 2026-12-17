// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "types.h"
#include <optional>

namespace melonDS
{
struct AffineScanlineTransform
{
    s32 X, Y, DX, DY, StepYX, StepYY;
};

// Reuse the vertical step words in the presentation upload only. A
// sign-extended 16-bit guest step cannot have 01 as its top two bits.
// The interpolation form stores the signed origin delta in the low
// 16 bits and the signed horizontal-slope delta in bits 16-20.
constexpr u32 AffineScanlineInterpolationTag = 0x40000000u;
struct AffineScanlinePresentationSteps { s32 X, Y; };

inline std::optional<AffineScanlinePresentationSteps> ChooseAffineScanlinePresentation(
    const AffineScanlineTransform& current, const AffineScanlineTransform& next)
{
    const s64 x=s64(next.X)-current.X, y=s64(next.Y)-current.Y;
    const s64 dx=s64(next.DX)-current.DX, dy=s64(next.DY)-current.DY;
    if (!dx && !dy && x==current.StepYX && y==current.StepYY) return {};

    // Screen-wide continuity matters when PA/PC also change. Bound the
    // two ends of the row so a small origin delta can't hide a large cut.
    const auto continuous=[](s64 a,s64 da) {
        return a>=-512 && a<=512 && da>=-8 && da<=8 &&
            a+256*da>=-512 && a+256*da<=512;
    };
    if (!continuous(x,dx) || !continuous(y,dy)) return {};
    const auto pack=[](s64 origin,s64 slope) {
        return s32(AffineScanlineInterpolationTag|((u32(slope)&31u)<<16u)|u16(origin));
    };
    return AffineScanlinePresentationSteps{pack(x,dx),pack(y,dy)};
}
}
