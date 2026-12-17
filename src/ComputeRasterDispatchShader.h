// Copyright 2016-2026 melonDS team
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace melonDS::ComputeRasterDispatch
{
// The backend supplies the storage buffer binding. Keep the layout in sync
// with RasterBinResultHeader, which precedes the variable-length tile data.
inline constexpr char BinResultBlock[] = R"(
{
    uvec4 VariantWorkCount[MaxVariants];
    uint SortedWorkOffset[MaxVariants];
    uint VariantWorkRealCount[MaxVariants];

    uvec4 SortWorkWorkCount;

    uint BinningMaskAndOffset[];
    //uint BinnedMaskCoarse[TilesPerLine*TileLines*CoarseBinStride];
    //uint BinnedMask[TilesPerLine*TileLines*BinStride];
    //uint WorkOffsets[TilesPerLine*TileLines*BinStride];
};

// OpenGL and Vulkan both guarantee at least 65535 workgroups per axis.
// Balance oversized batches across Y/Z, with fewer than Y unused tail groups.
bool GetRasteriseWorkIndex(uint variant, out uint index)
{
    index = gl_WorkGroupID.y * gl_NumWorkGroups.z + gl_WorkGroupID.z;
    return index < VariantWorkRealCount[variant];
}

const int BinningCoarseMaskStart = 0;
const int BinningMaskStart = BinningCoarseMaskStart+TilesPerLine*TileLines*CoarseBinStride;
const int BinningWorkOffsetsStart = BinningMaskStart+TilesPerLine*TileLines*BinStride;

)";

inline constexpr char CalcOffsets[] = R"(

layout (local_size_x = 32) in;

void main()
{
    if (gl_GlobalInvocationID.x < NumVariants)
    {
        if (gl_GlobalInvocationID.x == 0)
        {
            // Prepare the separate indirect dispatch that sorts all variants.
            SortWorkWorkCount = uvec4((VariantWorkCount[0].w + 31) / 32, 1, 1, 0);
        }
        uint variant = gl_GlobalInvocationID.x;
        uint count = VariantWorkCount[variant].z;
        SortedWorkOffset[variant] = atomicAdd(VariantWorkCount[1].w, count);
        VariantWorkRealCount[variant] = count;
        uint rows = max(1U, (count + 65534U) / 65535U);
        VariantWorkCount[variant].y = rows;
        VariantWorkCount[variant].z = (count + rows - 1U) / rows;
    }
}


)";
}
