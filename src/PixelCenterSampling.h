// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef MELONDS_PIXEL_CENTER_SAMPLING
#define MELONDS_PIXEL_CENTER_SAMPLING
#ifdef __cplusplus
#include "types.h"
namespace melonDS
{
#define SAMPLE_INT s32
#define SAMPLE_FN static constexpr
#else
#define SAMPLE_INT int
#define SAMPLE_FN
#endif
// Signed 8.8 affine coordinates at an output pixel center. Keep the numerator
// until the caller knows the source/output grids, avoiding interpolated-float
// errors at exact source-texel boundaries. Inputs are bounded OAM coordinates.
SAMPLE_FN SAMPLE_INT AffinePixelCenterNumerator(SAMPLE_INT origin, SAMPLE_INT a, SAMPLE_INT b,
    SAMPLE_INT x, SAMPLE_INT subX, SAMPLE_INT subY, SAMPLE_INT scale)
{
    return (origin + a * x) * (scale * 2) + a * (subX * 2 + 1) + b * (subY * 2 + 1);
}
// Native screen X is nonnegative. The register stores group width minus one.
SAMPLE_FN SAMPLE_INT HorizontalMosaicPhase(SAMPLE_INT x, SAMPLE_INT size)
{
    return x % (size + 1);
}
// OpenGL's sprite presentation adjusts the pre-transform Y coordinate, with
// a lower-bound clamp only when the original coordinate was inside that bound.
SAMPLE_FN float SpriteMosaicCoordinate(float original,float minimum,SAMPLE_INT delta)
{
    float shifted=original-float(delta);
    return original>=minimum?(shifted<minimum?minimum:shifted):original;
}
// The same rule in the exact pixel-center grid. originalY/minimumY use units
// of 1/(2*scale); derivative is signed 8.8, as in the source transform.
SAMPLE_FN SAMPLE_INT SpriteMosaicNumerator(SAMPLE_INT transformed,SAMPLE_INT derivative,
    SAMPLE_INT originalY,SAMPLE_INT minimumY,SAMPLE_INT delta,SAMPLE_INT scale)
{
    SAMPLE_INT shifted=originalY-delta*2*scale;
    SAMPLE_INT sampled=originalY>=minimumY?(shifted<minimumY?minimumY:shifted):originalY;
    return transformed+derivative*(sampled-originalY);
}
SAMPLE_FN SAMPLE_INT FloorAffineSample(SAMPLE_INT value, SAMPLE_INT divisor)
{
    return value >= 0 ? value / divisor : -1 - ((-1 - value) / divisor);
}
// GLSL leaves remainder with negative operands undefined. Keep the operand
// nonnegative, including INT_MIN, before wrapping a signed source coordinate.
SAMPLE_FN SAMPLE_INT WrapAffineSample(SAMPLE_INT value, SAMPLE_INT extent)
{
    return value >= 0 ? value % extent : extent - 1 - ((-1 - value) % extent);
}
#undef SAMPLE_INT
#undef SAMPLE_FN
#ifdef __cplusplus
}
#endif
#endif
