// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "WholeSceneConnectedOBJPolicy.h"
#include "OBJSourceLayout.h"
#include "WholeSceneOpaqueAssemblyPolicy.h"
#include "OBJAssemblyArtworkSnapshot.h"

namespace melonDS
{
// A joined rectangle supplies filter context only. Original OAM entries still
// decide ownership, bounds, priority and effects. Native VRAM is never changed.
struct ConnectedOBJSource
{
    OBJSourceLayout Layout {}; // meaningful only when Region is nonzero
    // Four unsigned bytes: member origin x/y and joined width/height (<=192).
    // Zero selects an isolated source. Kept compact in queued scanline recipes.
    u32 Region = 0;
};

class ConnectedOBJSourcePlan
{
public:
    struct NestedAssembly { int Root; std::vector<int> Members; OBJAssemblyLayout Layout; };
    void Update(const u16* oam, u32 control, bool extended = false, bool nested = false, u32 maximumExtent = 64)
    {
        maximumExtent=std::min(maximumExtent,192u);
        // Only tiled OBJ addressing and palette selection affect a joined
        // source. BG/window/display changes must not rebuild its OAM plan.
        control &= (1u << 31) | (3u << 20) | 16u;
        if (Valid && Control == control && Extended == extended && Nested == nested && MaximumExtent == maximumExtent && std::equal(OAM.begin(), OAM.end(), oam)) return;
        Valid = true;
        Extended = extended;
        MaximumExtent = maximumExtent;
        Nested = nested;
        NestedSources.clear();
        Control = control;
        std::copy_n(oam, OAM.size(), OAM.begin());
        for (auto& source : Sources) source.Region = 0;
        const auto eligible = [&](int i) {
            const u16 a0 = oam[i*4];
            return extended ? !(a0 & 0x1C00) && (a0 & 0x300) != 0x200 : (a0 & 0x1D00) == 0x100;
        };
        const auto sameTransform = [&](int a, int b) {
            if ((oam[a*4] ^ oam[b*4]) & 0x100) return false;
            return !((oam[a*4+1] ^ oam[b*4+1]) & ((oam[a*4] & 0x100) ? 0x3E00 : 0x3000));
        };
        bool candidate = false;
        for (int i = 0; i < 127 && !candidate; ++i)
            candidate = eligible(i) && eligible(i + 1) && sameTransform(i, i + 1);
        // Most ordinary sprite batches contain no pair of affine neighbors.
        // Avoid decoding every unrelated OAM source on each animation update.
        int eligibleCount=0;
        if (nested && !candidate) for(int i=0;i<128;++i) eligibleCount+=eligible(i);
        if (!candidate && (!nested || eligibleCount<2)) return;
        std::array<ConnectedOBJSourceInput,128> inputs;
        for (int i = 0; i < 128; ++i)
        {
            const auto a0 = oam[i*4], a1 = oam[i*4+1], a2 = oam[i*4+2];
            auto& s = inputs[i];s.OAM=i;
            if (((a0>>8)&3)==2) continue;
            const auto geometry = OBJGeometry::Decode(a0, a1);
            s.X = s32(a1 << 23) >> 23; s.Y = a0 & 255;
            s.Width = geometry.Width; s.Height = geometry.Height;
            s.BoundWidth = geometry.BoundWidth; s.BoundHeight = geometry.BoundHeight;
            // Ineligible sprites still block unsafe moves in OAM order.
            if (!eligible(i)) continue;
            const auto layout = OBJSourceLayout::Decode(a0, a1, a2, control);
            Sources[i].Layout = layout;
            RawLayouts[i] = layout;
            s.MatrixIndex = !layout.Valid ? -1 : (a0 & 0x100) ? (a1 >> 9) & 31 : 32;
            s.X = s32(a1 << 23) >> 23; s.Y = a0 & 255;
            s.Width = geometry.Width; s.Height = geometry.Height;
            s.BoundWidth = geometry.BoundWidth; s.BoundHeight = geometry.BoundHeight;
            s.Mode = (a0 >> 10) & 3; s.Type = layout.Format;
            s.Palette = layout.PaletteBase; s.Tile = layout.Base; s.Stride = layout.Stride;
            s.Priority = (a2 >> 10) & 3; s.Mosaic = (a0 & 0x1000) != 0;
            if (s.MatrixIndex >= 0 && s.MatrixIndex < 32)
                for (int c = 0; c < 4; ++c) s.Matrix[c] = s16(oam[s.MatrixIndex*16+3+c*4]);
            else if (s.MatrixIndex == 32)
            {
                s.Matrix[0] = (a1 & 0x1000) ? -256 : 256;
                s.Matrix[3] = (a1 & 0x2000) ? -256 : 256;
            }
        }
        std::vector<ConnectedOBJSourceAssembly> assemblies;
        if (extended) assemblies = PlanConnectedOBJSourceAssemblies(inputs.data(), 128, maximumExtent);
        else for (const auto& pair : PlanConnectedOBJSourcePairs(inputs.data(), 128))
            assemblies.push_back({{{pair.Members[0],pair.X[0],pair.Y[0]},
                {pair.Members[1],pair.X[1],pair.Y[1]}},pair.Width,pair.Height});
        for (const auto& assembly : assemblies)
            for (const auto& member : assembly.Members)
            {
                auto& source = Sources[member.Index];
                source.Layout.Base -= (member.Y / 8) * source.Layout.Stride +
                    (member.X / 8) * (source.Layout.Format ? 64 : 32);
                source.Layout.Width = assembly.Width; source.Layout.Height = assembly.Height;
                source.Region = u32(member.X) | (u32(member.Y) << 8) |
                    (u32(assembly.Width) << 16) | (u32(assembly.Height) << 24);
            }
        if (nested)
        {
            for (int i=0;i<128;++i) if (Sources[i].Region) inputs[i].MatrixIndex=-1;
            for (auto& group:PlanOpaqueOBJAssemblies(inputs.data(),128))
            {
                const auto& root=inputs[group.Root];
                OBJAssemblyLayout layout{u32(root.Width),u32(root.Height),{}};
                for (int member:group.Members) layout.Parts.push_back({RawLayouts[member],
                    u32((root.Width-inputs[member].Width)/2),u32((root.Height-inputs[member].Height)/2)});
                NestedSources.push_back({group.Root,std::move(group.Members),std::move(layout)});
            }
        }
    }

    const ConnectedOBJSource& Get(u32 oam) const { return Sources[oam]; }
    const std::vector<NestedAssembly>& GetNested() const { return NestedSources; }

private:
    std::array<u16,512> OAM {};
    std::array<ConnectedOBJSource,128> Sources;
    std::array<OBJSourceLayout,128> RawLayouts;
    std::vector<NestedAssembly> NestedSources;
    u32 Control = 0;
    bool Valid = false;
    bool Extended = false;
    bool Nested = false;
    u32 MaximumExtent = 64;
};
}
