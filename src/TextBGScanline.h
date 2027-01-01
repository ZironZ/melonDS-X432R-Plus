// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include "WholeSceneScalePolicy.h"
#include "VRAMUploadSnapshot.h"

namespace melonDS
{
// Conservative vertical reach in native rows. The colour model sees padded
// RGB, while the independent coverage filter sees the original mask. Allow
// one more row for sampling the resulting artwork at the output position.
constexpr int TextBGFilterMargin(RendererSettings::GLScaleAlgorithm algorithm,
                                 RendererSettings::AffineAlphaReconstruction alpha, int sourceScale)
{
    using Algorithm = RendererSettings::GLScaleAlgorithm;
    using Alpha = RendererSettings::AffineAlphaReconstruction;
    if (sourceScale != 2 && sourceScale != 4) return 0;

    // A pair of NNEDI3 predictors reaches four rows at its input scale.
    // The second pair works at 2x. Reserve two rows for the final resolve.
    const int nnedi = 4 + (sourceScale == 4 ? 2 : 0) + 2;
    int mask = 0;
    switch (RendererSettings::ResolveAffineAlphaReconstruction(alpha, algorithm))
    {
    case Alpha::NativeMask: mask = 0; break;
    case Alpha::Bilinear: mask = 1; break;
    case Alpha::XBRZ: mask = 2; break;
    case Alpha::Spline36: mask = 3; break;
    case Alpha::NNEDI3: mask = nnedi; break;
    default: return 0;
    }
    int rgb = 0;
    switch (algorithm)
    {
    case Algorithm::Spline36: rgb = 3; break; // six taps
    case Algorithm::XBRZ: rgb = 2; break; // 5x5 neighbourhood
    case Algorithm::NNEDI3: rgb = nnedi; break;
    case Algorithm::ArtCNNDN:
    case Algorithm::ArtCNN:
        // Bound the convolution chain and the optional 2x-to-4x resolve.
        rgb = 10 + (sourceScale == 4 ? 2 : 0);
        break;
    case Algorithm::CuNNy4x32:
        // The existing patch halo already includes RGB padding and lookup.
        return std::max(16, mask + 1);
    default: return 0;
    }
    return 1 + std::max(rgb + CachedArtworkPaddingRadius(algorithm, true), mask);
}

// A packed reconstruction retains the full width of each map. Only the
// centre row of each strip is consumed, so even the last filter tap must
// stay in that strip. The output grid can differ from the cached scale.
struct TextBGHistory
{
    static constexpr int Size = 256;
    static constexpr int Strip = 32;
    static constexpr int Half = Strip / 2;
    static constexpr int Capacity = Size / Strip;

    static constexpr bool Fits(int margin) { return margin > 0 && margin < Half; }
    static constexpr bool Contains(int y) { return y >= Half && y < Size - Half; }
    static constexpr int Centre(int index) { return index * Strip + Half; }
};

// Compare the full width so scrolling and horizontal filtering need no extra
// proof. This only authorizes the current scanline, never an entire texture reuse.
inline bool TextBGScanlineUnchanged(const TiledBGSourceLayout& layout, u32 sourceY,
                                    const u8* previous, const u8* current, u32 bytes, int margin,
                                    const VRAMUploadSnapshot* uploaded = nullptr)
{
    if (margin <= 0 || margin >= int(layout.Height / 2) || !previous || !current || (bytes != 128*1024 && bytes != 512*1024) ||
        layout.Type > 1 || (layout.Width != 256 && layout.Width != 512) ||
        (layout.Height != 256 && layout.Height != 512) || (layout.MapOffset & 1) ||
        (layout.TileOffset & 63) || layout.Clamp)
        return false;

    const u32 mask = bytes - 1;
    const u32 pitch = layout.Type == 0 ? 4 : 8;
    const int center = int(sourceY & (layout.Height - 1));
    for (int start = center - margin; start <= center + margin;)
    {
        const u32 y = u32(start) & (layout.Height - 1);
        const u32 first = y & 7;
        const u32 rows = std::min(8 - first, u32(center + margin - start + 1));
        for (u32 x = 0; x < layout.Width; x += 8)
        {
            // Aligned entries and tiles cannot straddle a VRAM or upload
            // block boundary. Never read a slot that GL has not uploaded.
            const u32 addr = layout.MapAddress(x, y) & mask;
            if ((uploaded && !uploaded->IsUploaded(addr)) ||
                previous[addr] != current[addr] || previous[addr+1] != current[addr+1])
                return false;
            const u32 map = previous[addr] | (u32(previous[addr+1]) << 8);
            const u32 tileY = (map & 0x800) ? 8 - first - rows : first;
            const u32 row = (layout.TileOffset + pitch * (8 * layout.TileIndex(map) + tileY)) & mask;
            if ((uploaded && !uploaded->IsUploaded(row)) ||
                std::memcmp(previous + row, current + row, rows * pitch))
                return false;
        }
        start += int(rows);
    }
    return true;
}
}
