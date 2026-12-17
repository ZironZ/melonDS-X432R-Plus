// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"
#include <string>

namespace melonDS
{
// A frame can use a distinct material/bounds variant for every input polygon.
// Cropping an atlas must not reduce the supported DS polygon count. Keep CPU
// tables and generated shader buffer layouts on the same bounded capacity.
inline constexpr u32 RasterMaterialVariantLimit=2048;

struct RasterBinResultHeader
{
    u32 VariantWorkCount[RasterMaterialVariantLimit*4];
    u32 SortedWorkOffset[RasterMaterialVariantLimit];
    u32 VariantWorkRealCount[RasterMaterialVariantLimit];

    u32 SortWorkWorkCount[4];
};

inline std::string RasterVariantShaderDeclaration()
{
    return "const int MaxVariants = "+std::to_string(RasterMaterialVariantLimit)+";\n";
}
}
