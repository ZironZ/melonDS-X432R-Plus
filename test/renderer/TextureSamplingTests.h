// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "RendererSettings.h"
#include "types.h"
#include <cstdio>
#include <vector>

namespace melonDS::TextureSamplingTests
{
using Filter = RendererSettings::TextureFilterSettings;
enum class Sampling { Trilinear, Manual, Hardware };

inline void Configure(Filter& filter, Sampling sampling)
{
    filter.Anisotropy = sampling == Sampling::Trilinear ? Filter::Trilinear : 4;
    filter.Implementation = sampling == Sampling::Manual ? Filter::AFMode::Manual :
                            sampling == Sampling::Hardware ? Filter::AFMode::Hardware :
                            Filter::AFMode::Automatic;
}

// Driver AF does not specify identical taps across APIs. Report every RGB6,
// alpha and silhouette difference. A boundary may move by one display pixel,
// but neither renderer may lose an interior pixel or create a detached island.
inline bool CompareHardware(const char* fixture, const std::vector<u32>& vk,
                            const std::vector<u32>& gl, int width, bool expectVisible=true)
{
    if (vk.size()!=gl.size() || width<=0 || vk.empty() || vk.size()%width) return false;
    const int height=int(vk.size()/width);
    auto boundary = [&](const std::vector<u32>& image, int x, int y) {
        bool transparent=false, covered=false;
        for (int j=y-1; j<=y+1; ++j)
        for (int i=x-1; i<=x+1; ++i)
        {
            if (i<0 || j<0 || i>=width || j>=height || !(image[j*width+i]>>24))
                transparent=true;
            else covered=true;
        }
        return transparent && covered;
    };
    unsigned rgb=0, alpha=0, silhouette=0, common=0, invalid=0;
    for (size_t i=0; i<vk.size(); ++i)
    {
        const u32 a=vk[i]>>24, b=gl[i]>>24;
        common += a && b;
        rgb += a && b && ((vk[i]^gl[i])&0x00fcfcfcu);
        alpha += a!=b;
        if (bool(a)==bool(b)) continue;
        ++silhouette;
        int x=int(i%width), y=int(i/width);
        if (!boundary(vk,x,y) || !boundary(gl,x,y)) ++invalid;
    }
    std::printf("Hardware AF %s width=%d common=%u RGB=%u alpha=%u silhouette=%u invalid=%u\n",
                fixture,width,common,rgb,alpha,silhouette,invalid);
    return !invalid && (expectVisible ? common!=0 : common==0 && silhouette==0);
}
}
