// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VulkanLayerProbe.h"
#include <cassert>

namespace melonDS::TestScenes
{
// Sampled material inputs, independent of the rasterizer and VRAM format.
// The live scene tests separately exercise placement, windows and capture.
struct CoverageProbe
{
    struct Sample {u32 First,Second; float Coverage;};
    struct Pixel {Sample Layers[4];u32 Count,Mask,Blend,Factors;};
    static_assert(sizeof(Pixel)==64);
    LayerProbe Probe;
    Vulkan::Buffer Input{};
    std::vector<Pixel> Pixels;
    std::vector<u32> Expected;
    explicit CoverageProbe(const Vulkan::Context& context):Probe{context}{}
    ~CoverageProbe(){Vulkan::DestroyBuffer(Probe.Context.GetDevice(),Input);}
    bool Init(){
        if(!Vulkan::CreateHostBuffer(Probe.Context,Input,sizeof(Pixel)*LayerProbe::Span,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
        return Probe.Init(Input,Input,Input,R"(
layout(local_size_x=128)in;
struct Sample {uint first,second;float coverage;};
struct Pixel {Sample layers[4];uint count,mask,blend,factors;};
layout(std430,binding=0)readonly buffer Materials { Pixel pixels[]; };
layout(std430,binding=3)buffer Product { uint color[]; };
layout(push_constant)uniform Options {uint count;};
void main(){
    uint i=gl_GlobalInvocationID.y*256u+gl_GlobalInvocationID.x;
    if(i>=count)return;
    Pixel p=pixels[i];
    vec3 rgb=vec3(0);float remaining=1.0;
    for(uint j=0;j<p.count;j++){
        Sample s=p.layers[j];
        uint c=scanoutColor(NativeLayerPair(s.first,s.second,0u,1u),p.mask,p.blend,p.factors,1.0,0u);
        AccumulateOBJScene(rgb,remaining,vec3(rgb6(c)),s.coverage);
    }
    color[i]=packed(uvec3(rgb+0.5),RGB6Shift);
}
)");
    }
    template<class Row> void Begin(const Row& row,bool effects){
        Pixels.push_back({{},0,effects?32u:0u,row.Blend,row.Factors});
    }
    void Layer(u32 first,u32 second,double coverage){
        auto& pixel=Pixels.back();
        assert(pixel.Count<4);
        pixel.Layers[pixel.Count++]={first,second,float(coverage)};
    }
    bool Compare(u32& maximum,std::vector<u32>* samples=nullptr){
        if(Pixels.empty()||Pixels.size()!=Expected.size())return false;
        for(size_t start=0;start<Pixels.size();start+=LayerProbe::Span){
            Probe.Resolve=std::min<size_t>(LayerProbe::Span,Pixels.size()-start);
            std::memcpy(Input.Mapped,Pixels.data()+start,Probe.Resolve*sizeof(Pixel));
            std::vector<u32> result;
            if(!ReadReconstructedArtwork(Probe.Context,Probe,0,Probe.Resolve,result))return false;
            for(size_t i=0;i<result.size();i++){
                if(samples&&((start+i)%8==0))samples->push_back(result[i]);
                for(u32 shift:{0u,8u,16u}){
                    u32 error=std::abs(s32((result[i]>>shift)&63)-s32((Expected[start+i]>>shift)&63));
                    maximum=std::max(maximum,error);
                    if(error>1){
                        std::fprintf(stderr,"Coverage sample %zu expected %08x, got %08x\n",start+i,Expected[start+i],result[i]);
                        return false;
                    }
                }
            }
        }
        Pixels.clear();Expected.clear();
        return true;
    }
};
}
