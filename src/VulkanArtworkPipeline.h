// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "RendererSettings.h"
#include <tuple>

namespace melonDS::Vulkan
{
// The program fixes the layout. Source extents, addresses and current
// contents are descriptor or push-constant data, never pipeline identity.
struct ArtworkPipelineKey
{
    enum class Program { RGB, Coverage, Merge, NativeMerge, BilinearMerge, MapCopy, ContourCopy, OrdinaryOBJ };
    Program Shader;
    bool Background;
    u32 ScaleOrRadius;

    static ArtworkPipelineKey Padding(bool background, bool coverage, u32 radius = 1)
    {
        return {coverage ? Program::Coverage : Program::RGB, background, radius};
    }
    static ArtworkPipelineKey Mask(bool background, u32 scale, RendererSettings::AffineAlphaReconstruction alpha)
    {
        using Alpha = RendererSettings::AffineAlphaReconstruction;
        const auto program = alpha == Alpha::NativeMask ? Program::NativeMerge :
                             alpha == Alpha::Bilinear ? Program::BilinearMerge : Program::Merge;
        return {program, background, scale};
    }
    static ArtworkPipelineKey MapCopy(u32 scale, bool contour)
    {
        return {contour ? Program::ContourCopy : Program::MapCopy, true, scale};
    }
    static ArtworkPipelineKey OrdinaryOBJ(u32 scale) { return {Program::OrdinaryOBJ, false, scale}; }

    bool UsesReconstructedMask() const { return Shader == Program::Merge; }
    bool IsMerge() const { return UsesReconstructedMask() || Shader == Program::NativeMerge || Shader == Program::BilinearMerge; }
    auto Identity() const { return std::tie(Shader, Background, ScaleOrRadius); }
    bool operator<(const ArtworkPipelineKey& other) const { return Identity() < other.Identity(); }
    bool operator==(const ArtworkPipelineKey& other) const { return Identity() == other.Identity(); }
};
}
