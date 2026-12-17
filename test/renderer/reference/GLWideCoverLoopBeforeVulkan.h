// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Frozen loop from GLRenderer2D::BuildWideCoverPolicies at c576f665.
namespace OriginalWideCover
{
using namespace melonDS;
template<typename Row,typename SpriteOverlap>
void BuildWideTextCoverPolicies(const WideTextCoverSource& source,const Row* rows,int layer,u32 color,
    int ystart,int yend,u32 (&policies)[192][2],u32 (*verticalPolicies)[2],SpriteOverlap spriteOverlaps)
{
    auto policyAt = [&](int x, int y, u32 verticalOBJProof = 0) -> u32
    {
        const auto& row = rows[y];
        if (row.BGMosaicEnable[layer] || row.BGPrio[layer] == 0xFFFFFFFFu) return 0;
        const u32 permissions = WideWindowPermissions(row, x, row.OBJWindowEnabled != 0, verticalOBJProof);
        if (permissions == 0x100 || !(permissions & (1u << layer))) return 0;
        for (int other = 0; other < 4; ++other)
            if (other != layer && (permissions & (1u << other)) &&
                (row.BGPrio[other] < row.BGPrio[layer] ||
                 (row.BGPrio[other] == row.BGPrio[layer] && other < layer))) return 0;
        // Sprite bounds are conservative, including transparent texels.
        if (row.EnableOBJ && (permissions & (1u << 4)))
            if (spriteOverlaps(x,y)) return 0;
        return MakeWideWindowPolicy(row, 0, x, row.OBJWindowEnabled != 0, false, layer, color,
            verticalOBJProof ? static_cast<int>(permissions) : -1);
    };
    for (int y = ystart; y < yend; ++y)
    {
        const auto& row = rows[y];
        if (row.BGMosaicEnable[layer] || row.BGPrio[layer] == 0xFFFFFFFFu) continue;
        // Require opaque coverage at both native edges on this row;
        // a one-sided panel is insufficient. Interior holes are allowed.
        if (!source.OpaqueAt(row.BGOffset[layer][0], row.BGOffset[layer][1]) ||
            !source.OpaqueAt(row.BGOffset[layer][0] + 255, row.BGOffset[layer][1])) continue;
        for (int side = 0; side < 2; ++side)
        {
            if (const u32 policy = policyAt(side ? 255 : 0, y)) policies[y][side] = policy;
        }
    }
    if (!verticalPolicies) return;
    for (int x = 0; x < 256; ++x)
    {
        const auto& top = rows[0];
        const auto& bottom = rows[191];
        // A uniform source can contain transparent holes. Prove this
        // column at both ends independently of the left/right row proof.
        if (!source.OpaqueAt(top.BGOffset[layer][0] + x, top.BGOffset[layer][1]) ||
            !source.OpaqueAt(bottom.BGOffset[layer][0] + x, bottom.BGOffset[layer][1])) continue;
        for (int side = 0; side < 2; ++side)
        {
            const int y = side ? 191 : 0;
            if (y < ystart || y >= yend) continue;
            if (const u32 policy = policyAt(x, y, side ? WideOBJClearBottom : WideOBJClearTop))
                verticalPolicies[x][side] = policy;
        }
    }

}
}
