// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
namespace melonDS
{
// Shared by scanout and the pre-sampled layer tests. These functions have
// no resource bindings, so the tests can supply arbitrary RGB6 operands.
inline constexpr const char* VulkanScanoutEffects=R"(
uint scanoutEffect(NativeLayerPair pair,uint mask,uint blend,uint factors) {
    uint tag=pair.First>>24u;
    return LayerColorEffect(LayerTagMask(tag),LayerTagMask(pair.Second>>24u),LayerTagSpecial(tag),
        tag&31u,blend,(blend>>6u)&3u,factors&31u,(factors>>8u)&31u,factors>>16u,(mask&32u)!=0u);
}

uint scanoutColor(NativeLayerPair pair,uint mask,uint blend,uint factors,float coverage,uint resolve) {
    uint effect=scanoutEffect(pair,mask,blend,factors);
    uint color=applyEffect(pair.First,pair.Second,effect);
    if ((resolve&2u)!=0u) {
        uint firstMask=LayerTagMask(pair.First>>24u), secondMask=LayerTagMask(pair.Second>>24u);
        ivec4 split=ResolveSplit3DCoverage(ivec4(rgb6(pair.First),0),ivec4(rgb6(pair.Second),0),
            ivec4(rgb6(color),0),firstMask,secondMask,effect&7u,coverage,coverage,(resolve&4u)!=0u);
        color=packed(uvec3(split.rgb),RGB6Shift)|0xff000000u;
    }
    return color;
}

void scanoutEndpoints(NativeLayerPair pair,uint directKey,uint mask,uint blend,uint factors,
                      float coverage,uint resolve,uint scene,out uint black,out uint white) {
    black=white=scene;
    if (pair.FirstKey==directKey || pair.SecondKey==directKey) {
        bool first=pair.FirstKey==directKey;
        NativeLayerPair endpoint=pair;
        if (first) endpoint.First&=0xff000000u;
        else endpoint.Second&=0xff000000u;
        black=scanoutColor(endpoint,mask,blend,factors,coverage,resolve);
        if (first) endpoint.First|=0x003f3f3fu;
        else endpoint.Second|=0x003f3f3fu;
        white=scanoutColor(endpoint,mask,blend,factors,coverage,resolve);
    }
}
)";
}
