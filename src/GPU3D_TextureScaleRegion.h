// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef GPU3D_TEXTURESCALEREGION_H
#define GPU3D_TEXTURESCALEREGION_H

#include <algorithm>
#include "GPU3D_TextureTypes.h"
#include "GPU3D_TextureMipPolicy.h"
#include "RendererSettings.h"

namespace melonDS
{

// Whole-row views keep the DS format and row stride. An ordinary texture-cache
// entry then tracks the bytes of the smaller view, including the filter halo.
inline bool CanScaleTextureRowBand(bool enabled, RendererSettings::GLScaleAlgorithm algorithm,
                                   int scale)
{
    if (!enabled || scale <= 1)
        return false;
    // The final resize is local at every output scale: Spline36 has six taps, xBRZ
    // examines neighbouring edges, ArtCNN and CuNNy use bounded convolutions,
    // and NNEDI3's four passes plus its phase correction reach <16 native rows.
    using Algorithm = RendererSettings::GLScaleAlgorithm;
    switch (algorithm)
    {
    case Algorithm::Spline36: case Algorithm::XBRZ: case Algorithm::ArtCNN:
    case Algorithm::ArtCNNDN: case Algorithm::NNEDI3: case Algorithm::CuNNy4x32:
        return true;
    default:
        return false;
    }
}

// Conservative bounds for a one-pixel step, in DS 12.4 texture coordinates.
struct TextureRowBandFilter
{
    u32 StepUV, StepV, Scale, MinMipDimension;
};

inline constexpr u32 TextureRowBandScalerRadius = 16;

inline bool FilteredTextureRowBandFits(u32 width, u32 height, u32 rows,
                                       u32 first, u32 last, const TextureRowBandFilter& filter)
{
    // Deferred entries can start native. Check both the native and scaled mip
    // grids; a crop may reach the minimum dimension sooner than the sheet.
    for (u32 scale : {1u, filter.Scale})
    {
        const u32 levels = TextureMipmapLevelCount(width * scale, height * scale, filter.MinMipDimension);
        const u32 bandLevels = TextureMipmapLevelCount(width * scale, rows * scale, filter.MinMipDimension);
        u32 spacing = 1;
        for (u32 level = 1; level < levels && spacing * 16 < filter.StepUV * scale; ++level)
        {
            spacing *= 2;
            if (level >= bandLevels || (rows * scale) % spacing)
                return false;
        }
        // Allow for the half-pixel center adjustment, anisotropic taps along
        // either derivative and both source blocks mixed by bilinear filtering at the coarsest mip.
        const u32 reach = (2 * filter.StepV + 15) / 16 + (2 * spacing + scale - 1) / scale + 1;
        const u32 start = first & ~(rows - 1);
        // At the real repeat seam the sampler can wrap to the opposite edge
        // of the original sheet. The scaler itself clamps at that edge.
        if (first - start < reach + (start ? TextureRowBandScalerRadius : 0u) ||
            start + rows - 1 - last < reach + (start + rows < height ? TextureRowBandScalerRadius : 0u))
            return false;
    }
    return true;
}

inline u32 TextureRowBandParam(u32 param, s32 lowV, s32 highV,
                               const TextureRowBandFilter* filter = nullptr)
{
    const u32 width = TextureWidth(param), height = TextureHeight(param);
    // Unmodified T coordinates repeat in each aligned band. Mirroring, clamp
    // and polygons crossing an outer wrap boundary need the original extent.
    if (((param >> 26) & 7) != 7 || (param & 0x000a0000) != 0x00020000 ||
        lowV < 0 || highV < lowV || highV >= s32(height * 16) ||
        (param & 0xffff) * 8 + width * height * 2 > 0x80000)
        return param;

    constexpr u32 guard = TextureRowBandScalerRadius;
    const u32 first = u32(lowV) / 16, last = u32(highV) / 16;
    for (u32 exp = 0, rows = 8; rows < height; ++exp, rows *= 2)
    {
        const u32 start = first & ~(rows - 1);
        if (last >= start + rows || (start && first - start < guard) ||
            (start + rows < height && start + rows - 1 - last < guard))
            continue;
        if (filter && !FilteredTextureRowBandFits(width, height, rows, first, last, *filter))
            continue;
        const u32 address = (param & 0xffff) + start * width / 4;
        return (param & ~0x0380ffffu) | (exp << 23) | address;
    }
    return param;
}

struct TextureScaleDispatch
{
    int X, Y, GroupsX, GroupsY;
};

// A work region, not a cropped texture or a change to its sampling coordinates.
// Only the bounds-keyed, unfiltered edge-extension variant may use partial work.
struct TextureScaleRegion
{
    int Width, Height;
    int X0, Y0, X1, Y1;

    bool Restricted() const
    {
        return X0 != 0 || Y0 != 0 || X1 != Width || Y1 != Height;
    }

    TextureScaleDispatch Dispatch(int width, int height) const
    {
        // Keep the original 8x8 workgroup grid, including in NNEDI3's 2x/4x
        // intermediate planes. CuNNy's packed feature planes dispatch in
        // native pixel coordinates, not in packed texture coordinates.
        const int x0 = (X0 * width / Width) / 8 * 8;
        const int y0 = (Y0 * height / Height) / 8 * 8;
        const int x1 = (X1 * width + Width - 1) / Width;
        const int y1 = (Y1 * height + Height - 1) / Height;
        return {x0, y0, (x1 - x0 + 7) / 8, (y1 - y0 + 7) / 8};
    }
};

inline TextureScaleRegion MakeTextureScaleRegion(int width, int height,
                                                 const TextureSamplingBounds* bounds)
{
    TextureScaleRegion result {width, height, 0, 0, width, height};
    if (!bounds || !bounds->Valid || !bounds->EdgeExtendMargins ||
        bounds->X0 >= bounds->X1 || bounds->Y0 >= bounds->Y1 ||
        bounds->X1 > width || bounds->Y1 > height)
        return result;

    // NNEDI3's four passes have at most 4/2-tap source offsets per axis,
    // with later offsets measured at 2x or 4x. Including the final spline
    // phase correction, their native dependency radius is below 16 pixels.
    // CuNNy4x32 has six radius-one stages followed by spline resampling.
    // 32 leaves an additional guard around the requested sampling bounds;
    // do not enable this for other models or filtered/mipmap consumers on
    // the assumption that they have the same dependency footprint.
    constexpr int halo = 32;
    result.X0 = std::max(0, int(bounds->X0) - halo);
    result.Y0 = std::max(0, int(bounds->Y0) - halo);
    result.X1 = std::min(width, int(bounds->X1) + halo);
    result.Y1 = std::min(height, int(bounds->Y1) + halo);
    return result;
}

}
#endif
