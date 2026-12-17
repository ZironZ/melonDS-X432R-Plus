// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "LayerCompositionRules.h"

namespace melonDS::CapturePresentation
{
// These are consumer decisions. They never authorize a replacement for a
// guest capture, or remove a source from native composition.
constexpr bool MasterActive(u32 value)
{
    const u32 mode = (value >> 14) & 3;
    return (mode == 1 || mode == 2) && (value & 31);
}

constexpr bool MosaicActive(bool enabled, u32 horizontal, u32 vertical)
{
    return enabled && (horizontal || vertical); // sizes are stored minus one
}

enum class Effect { None, Brightness, Blend };

// The caller proves which layers may be behind this one. This also handles
// implicit alpha (3D and OBJ) when the ordinary first target is disabled.
constexpr Effect ClassifyEffect(u32 tag, u32 behind, u32 blend, u32 eva, u32 evb, u32 evy)
{
    const auto effect = ResolveLayerColorEffect(LayerTagMask(tag), behind, LayerTagSpecial(tag),
        tag & 31u, blend, (blend >> 6) & 3u, eva, evb, evy, true);
    if (effect.Mode == 4 || (effect.Mode == 1 && (effect.EVA != 16 || effect.EVB)))
        return Effect::Blend;
    if (effect.Mode >= 2 && effect.EVA)
        return Effect::Brightness;
    return Effect::None;
}

constexpr bool IdentityMatrix(s32 a, s32 b, s32 c, s32 d)
{
    return a == 256 && !b && !c && d == 256;
}

// Source coordinates are 8.8 fixed point. A vertical scroll may still
// identify a copied source row, but it cannot replace an entire LCD.
constexpr bool IdentityBitmapRow(u32 y, s32 x, s32 sourceY, s32 a, s32 b, s32 c, s32 d, bool mosaic)
{
    return y < 192 && !mosaic && !x && sourceY == s32(y * 256) && IdentityMatrix(a,b,c,d);
}

// A DS bitmap OBJ source begins on an eight-pixel boundary. For an
// identity copy its screen X must agree. Union masks ignore OAM ordering
// and duplication. A bounding box or sum of areas cannot prove coverage.
constexpr u32 IdentityOBJSpan(s32 x, u32 y, u32 width, u32 address)
{
    if (x < 0 || x >= 256 || y >= 192 || !width || width > 256u - u32(x) ||
        ((x | width) & 7u) || address != y * 512 + u32(x) * 2)
        return 0;
    return (~0u >> (32u - width / 8)) << (x / 8);
}

// Choose what may supply the captured plane once mapping, geometry and
// lifetime have been proved. The backend still has to own that product.
// A finished image has no consumer-side compositor to apply a new effect.
enum class Product { Native, Complete, BackgroundWithUI, Endpoints };

constexpr Product Select(bool currentUI, Effect background, Effect foreground,
                         bool windowed, bool endpointsAvailable)
{
    if (windowed || background == Effect::Blend || foreground == Effect::Blend)
        return endpointsAvailable ? Product::Endpoints : Product::Native;
    if (currentUI) return Product::BackgroundWithUI;
    return background == Effect::None ? Product::Complete : Product::Native;
}

constexpr bool AboveBitmap(u32 layer, u32 priority, u32 bitmap, u32 bitmapPriority)
{
    return LayerOrderKey(layer, priority) < LayerOrderKey(bitmap, bitmapPriority);
}

constexpr u32 PackedMaster(u32 value)
{
    const u32 factor = value & 31;
    return (((value >> 14) & 3) << 8) | (factor > 16 ? 16 : factor);
}
}
