// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanBGReconstruction.h"
#include "WholeSceneScalePolicy.h"
#include <algorithm>
#include "Platform.h"
namespace
{
#include "OpenGL_shaders/2DSpline36FS.h"
}
namespace melonDS
{
VulkanBGReconstruction::~VulkanBGReconstruction()
{
    Mask.reset();WholeMap.reset();ModelMap.reset();Neural.reset();const auto device=Context.GetDevice();
    if(Copy)vkDestroyPipeline(device,Copy,nullptr);
    if(Layout)vkDestroyPipelineLayout(device,Layout,nullptr);
    if(Pool)vkDestroyDescriptorPool(device,Pool,nullptr);
    if(SetLayout)vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    Vulkan::DestroyBuffer(device,Patch);Vulkan::DestroyBuffer(device,Output);
}
bool VulkanBGReconstruction::Init(VkDescriptorBufferInfo native)
{
    if(Scale!=2&&Scale!=4)return false;
    if(PremultipliedRGB&&(NativeRGB||!NeuralMask||!UsePremultipliedArtworkRGB(true,Algorithm,MaskAlgorithm)))return false;
    VkPhysicalDeviceProperties properties{};vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(),&properties);
    if(properties.limits.maxStorageBufferRange<BudgetBytes)return false;
    const auto device=Context.GetDevice();
    Native=native;
    if(!Vulkan::CreateDeviceBuffer(Context,Output,BudgetBytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT))return false;
    if(NativeRGB||Algorithm!=RendererSettings::GLScaleAlgorithm::CuNNy4x32)return VulkanNativeReconstruction::SupportsArtwork(Algorithm);
    if(!Vulkan::CreateDeviceBuffer(Context,Patch,VkDeviceSize(WorkSize)*WorkSize*Scale*Scale*sizeof(u32),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)||
        !Preparation.Init(native,WorkSize,WorkSize,true,false,CachedArtworkPaddingRadius(Algorithm,true)))return false;
    Neural=std::make_unique<VulkanCuNNy>(Context,Scale,WorkSize,WorkSize,1,true);
    if(!Neural->Init(Preparation.GetInfo(),0,{Patch.Handle,0,Patch.Size}))return false;
    const VkDescriptorSetLayoutBinding bindings[]{
        {0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {2,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}};
    const VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,(Contour&&!NeuralMask)?3u:2u,bindings};
    if(vkCreateDescriptorSetLayout(device,&setInfo,nullptr,&SetLayout)!=VK_SUCCESS)return false;
    const VkPushConstantRange constants{VK_SHADER_STAGE_COMPUTE_BIT,0,6*sizeof(u32)};
    const VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
    if(vkCreatePipelineLayout(device,&layoutInfo,nullptr,&Layout)!=VK_SUCCESS)return false;
    const VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,(Contour&&!NeuralMask)?3u:2u};
    const VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&poolSize};
    if(vkCreateDescriptorPool(device,&poolInfo,nullptr,&Pool)!=VK_SUCCESS)return false;
    const VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
    if(vkAllocateDescriptorSets(device,&allocate,&Set)!=VK_SUCCESS)return false;
    const VkDescriptorBufferInfo buffers[]{{Patch.Handle,0,Patch.Size},GetInfo(),Preparation.GetInfo()};VkWriteDescriptorSet writes[3];
    for(u32 i=0;i<((Contour&&!NeuralMask)?3u:2u);++i)writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&buffers[i],nullptr};
    vkUpdateDescriptorSets(device,(Contour&&!NeuralMask)?3u:2u,writes,0,nullptr);
    std::string source="#version 450\nconst uint Scale="+std::to_string(Scale)+"u;\n";
    source+="const uint Halo="+std::to_string(Halo)+"u, WorkSize="+std::to_string(WorkSize)+"u;\n";
    if(Contour&&!NeuralMask)source+="#define RECONSTRUCT_SOURCE_MASK\n";
    source+=R"(
layout(local_size_x=8,local_size_y=8)in;
layout(std430,binding=0)readonly buffer PatchPixels{uint pixels[];} workPixels;
layout(std430,binding=1)writeonly buffer Output{uint pixels[];} outputData;
layout(push_constant)uniform Parameters{uint base,width,height,x,y,backdrop;}cmd;
#ifdef RECONSTRUCT_SOURCE_MASK
layout(std430,binding=2)readonly buffer PreparedPixels{uint pixels[];} maskPixels;
vec4 SourceMaskTexel(ivec2 p)
{
    float alpha=unpackUnorm4x8(maskPixels.pixels[p.y*int(WorkSize)+p.x]).a;
    return vec4(alpha);
}
#define VULKAN_SOURCE_RECONSTRUCTION
#define SOURCE_SIZE ivec2(WorkSize)
#define SourceTexel(p) SourceMaskTexel(p)
#define COVERAGE_ALPHA(p) 1.0
const vec2 uOutputSize=vec2(WorkSize*Scale);
const vec2 uSourceShift=vec2(0);
const bool uUseCoverageSource=false,uTransparentSourceAware=false;
const bool uBoundedCoverageAlpha=true,uResolvePremultipliedRGB=false,uBilinearAlpha=false;
// SHARED_SOURCE_MASK
#endif
void main()
{
    uvec2 p=gl_GlobalInvocationID.xy,dst=uvec2(cmd.x,cmd.y)*Scale+p;
    if(any(greaterThanEqual(dst,uvec2(cmd.width,cmd.height)*Scale)))return;
    uvec2 src=p+Halo*Scale;
    uint color=workPixels.pixels[src.y*WorkSize*Scale+src.x];
#ifdef RECONSTRUCT_SOURCE_MASK
    if(cmd.backdrop==0xFFFFFFFFu){
    float alpha=FilterSpline36(vec2(src)+0.5).a;
    // Match the shared GL mask pass's RGBA16F store before quantization.
    alpha=unpackHalf2x16(packHalf2x16(vec2(alpha,0))).x;
    color=(color&0x00FFFFFFu)|(packUnorm4x8(vec4(0,0,0,alpha))&0xFF000000u);
    }
#endif
    if(cmd.backdrop!=0xFFFFFFFFu)color|=0xFF000000u;
    outputData.pixels[cmd.base+dst.y*cmd.width*Scale+dst.x]=color;
}
)";
    const std::string marker="// SHARED_SOURCE_MASK";
    if(Contour&&!NeuralMask){const auto at=source.find(marker);std::string mask=k2DSpline36FS;const auto version=mask.find("#version");mask.erase(version,mask.find('\n',version)-version+1);source.replace(at,marker.size(),mask);}
    Copy=Vulkan::CreateComputePipeline(Context,Layout,source,"BGNeuralPatchCopy");return Copy!=VK_NULL_HANDLE;
}
bool VulkanBGReconstruction::EnsureExtent(u32 width,u32 height,bool modelRGB)
{
    if(!NeedsExtent(width,height,modelRGB))return true;
    const bool modelRole=NativeRGB&&modelRGB;
    auto& map=modelRole?ModelMap:WholeMap;
    width+=16;height+=16;
    if(map){width=std::max(width,map->GetWidth());height=std::max(height,map->GetHeight());}
    if(Mask){width=std::max(width,Mask->GetWidth());height=std::max(height,Mask->GetHeight());}
    if(FailedExtents.count({width,height,modelRole}))return false;
    std::unique_ptr<VulkanBGModelWorkspace> next;
    std::unique_ptr<VulkanArtworkMask> nextMask;
    bool ready=true;
    if(NativeRGB||Algorithm!=RendererSettings::GLScaleAlgorithm::CuNNy4x32){
        next=std::make_unique<VulkanBGModelWorkspace>(Context,Scale,Algorithm,Contour&&!NeuralMask,width,height,NativeRGB&&!modelRGB,PremultipliedRGB);
        ready=next->Init(Native,GetInfo());
    }
    if(ready&&NeuralMask&&!PremultipliedRGB&&(!Mask||width>Mask->GetWidth()||height>Mask->GetHeight())){
        nextMask=std::make_unique<VulkanArtworkMask>(Context,Scale,width,height,true,MaskAlgorithm);
        ready=nextMask->Init(Native,GetInfo());
    }
    if(!ready){
        FailedExtents.insert({width,height,modelRole});
        Platform::Log(Platform::LogLevel::Warn,"Vulkan: cannot grow %s BG workspace to %ux%u padded texels; keeping Spline36 for this source\n",
            VulkanNativeReconstruction::Name(Algorithm),width,height);
        return false;
    }
    if(next)map=std::move(next);
    if(nextMask)Mask=std::move(nextMask);
    return true;
}

void VulkanBGReconstruction::Record(VkCommandBuffer command,u32 nativeBase,u32 outputBase,u32 width,u32 height,bool clamp,u32 backdrop,bool modelRGB)
{
    auto* map=NativeRGB&&modelRGB?ModelMap.get():WholeMap.get();
    if(map){
        map->Record(command,nativeBase,outputBase,width,height,clamp,backdrop);++Patches;
        if(Mask&&backdrop==~0u)Mask->Record(command,nativeBase,outputBase,width,height,clamp);
        return;
    }
    for(u32 y=0;y<height;y+=Core)for(u32 x=0;x<width;x+=Core)
    {
        Preparation.Record(command,nativeBase,width,height,s32(x)-s32(Halo),s32(y)-s32(Halo),clamp,0,0,backdrop);
        Neural->RecordSource(command,0,0);
        const u32 parameters[]{outputBase,width,height,x,y,backdrop};
        vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Copy);
        vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
        vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(parameters),parameters);
        vkCmdDispatch(command,(std::min(Core,width-x)*Scale+7)/8,(std::min(Core,height-y)*Scale+7)/8,1);
        ++Patches;
    }
    const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
    if(Mask&&backdrop==~0u)Mask->Record(command,nativeBase,outputBase,width,height,clamp);
}
}
