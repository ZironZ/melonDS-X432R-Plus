// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "types.h"
#include <algorithm>
#include <array>
#include <vector>

namespace melonDS
{
// Keep each row's actual spans. The enclosing rectangle bounds submission
// only. A source moving mid-frame must not cover the gap between poses.
class LocalizedArtworkCoverage
{
    struct Run { int Left, Top, Right, Bottom; };
    std::vector<Run> Runs;
    std::array<unsigned,128> Last {}; // one-based run per OAM slot or BG index

public:
    static constexpr int Width=256, Height=192, Area=Width*Height;
    // Keep the same filter support and feather width on every backend.
    // Aligned, decoded artwork over a blended panel needs only one texel.
    struct Padding { int Guard=12, Collar=4; };
    static constexpr Padding GetPadding(bool tileBlend,bool aligned)
    {
        if (!tileBlend) return {};
        return aligned ? Padding{1,1} : Padding{4,4};
    }

    // Background and sprite regions use separate instances.
    void Include(unsigned slot,int left,int right,int y)
    {
        left=std::max(0,left);
        right=std::min(Width,right);
        if (left>=right) return;
        auto& index=Last[slot];
        if (index)
        {
            auto& run=Runs[index-1];
            if (run.Bottom==y && run.Left==left && run.Right==right)
            {
                ++run.Bottom;
                return;
            }
        }
        Runs.push_back({left,y,right,y+1});
        index=unsigned(Runs.size());
    }

    bool NeedsMap() const { return Runs.size()>1; }

    // In a native cell a full step of depth outweighs every subpixel
    // offset. Keep only the greatest depth plus the limiting edges of
    // every tie. The shader takes their maximum before blending once.
    void Rasterize(u32* cells,Padding padding) const
    {
        const int guard=padding.Guard, collar=padding.Collar;
        std::fill_n(cells,Area,0u);
        const u32 solid=u32(collar+1)<<8;
        for (const auto& r:Runs)
        {
            const int l=std::max(0,r.Left-guard), t=std::max(0,r.Top-guard);
            const int b=std::min(Height,r.Bottom+guard), end=std::min(Width,r.Right+guard);
            for (int y=t;y<b;++y)
            {
                const int up=t==0 ? collar : y-t, down=b==Height ? collar : b-1-y;
                const int dy=std::min(up,down);
                auto* row=cells+y*Width;
                const auto merge=[](u32& cell,int distance,int edge)
                {
                    const u32 depth=u32(distance+1)<<8;
                    const u32 value=depth|(1u<<edge);
                    cell=(cell&~255u)==depth ? cell|value : std::max(cell,value);
                };
                // Only the outer columns can be limited by a side or a
                // corner. Between them the entire row has the same weight.
                const int vertical=up<down ? 0 : 1;
                const int sides=std::min(dy+1,collar);
                for (int d=0;d<sides;++d)
                {
                    const int edge=d==dy ? 4+2*vertical : 0;
                    if (l>0) merge(row[l+d],d,edge);
                    if (end<Width) merge(row[end-1-d],d,edge+1);
                }
                const int first=l==0 ? 0 : l+sides;
                const int last=end==Width ? Width : end-sides;
                if (dy>=collar) std::fill(row+first,row+last,solid);
                else for (int x=first;x<last;++x) merge(row[x],dy,2+vertical);
            }
        }
    }
};

// Shared by the GL fragment and Vulkan compute passes. Bits 0..3 represent
// left, right, top and bottom. Bits 4..7 represent corner intersections.
inline constexpr char LocalizedArtworkCoverageGLSL[]=R"glsl(
float artworkCoverage(uint cell, ivec2 pixel, int scale, int collar) {
    if (cell==0u) return 0.0;
    int depth=int(cell>>8)-1;
    if (depth>=collar) return 1.0;
    ivec2 lo=pixel%scale, hi=ivec2(scale-1)-lo;
    int edge=0;
    if ((cell&1u)!=0u) edge=max(edge,lo.x);
    if ((cell&2u)!=0u) edge=max(edge,hi.x);
    if ((cell&4u)!=0u) edge=max(edge,lo.y);
    if ((cell&8u)!=0u) edge=max(edge,hi.y);
    if ((cell&16u)!=0u) edge=max(edge,min(lo.x,lo.y));
    if ((cell&32u)!=0u) edge=max(edge,min(hi.x,lo.y));
    if ((cell&64u)!=0u) edge=max(edge,min(lo.x,hi.y));
    if ((cell&128u)!=0u) edge=max(edge,min(hi.x,hi.y));
    return smoothstep(0.0,float(collar*scale),float(depth*scale+edge));
}
)glsl";
}
