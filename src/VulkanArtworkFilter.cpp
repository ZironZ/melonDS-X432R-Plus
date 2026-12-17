// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanArtworkFilter.h"
#include "VulkanUpscaleShaders.h"
#include "VulkanHalfStoreShader.h"
#include <cassert>
namespace {
#include "OpenGL_shaders/2DXBRZ_PreprocessFS.h"
#include "OpenGL_shaders/2DXBRZ_FreescaleFS.h"
std::string Body(const char* shader){
    std::string source=shader;const auto version=source.find("#version");
    source.erase(version,source.find('\n',version)-version+1);return source;
}
}
namespace melonDS {
VulkanArtworkFilter::~VulkanArtworkFilter(){
    const auto device=Context.GetDevice();
    if(Filter)vkDestroyPipeline(device,Filter,nullptr);
    if(Preprocess)vkDestroyPipeline(device,Preprocess,nullptr);
    if(Layout)vkDestroyPipelineLayout(device,Layout,nullptr);
    if(Pool)vkDestroyDescriptorPool(device,Pool,nullptr);
    if(SetLayout)vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    Vulkan::DestroyBuffer(device,Info);
}
bool VulkanArtworkFilter::Init(VkDescriptorBufferInfo source,u32 nativeWordOffset,VkDescriptorBufferInfo output){
    const bool xbrz=!Source.NativeArtworkRGB&&Algorithm==RendererSettings::GLScaleAlgorithm::XBRZ;
    if(!Source.NativeArtworkRGB&&!xbrz&&Algorithm!=RendererSettings::GLScaleAlgorithm::Spline36)return false;
    if(!Source.Artwork||!Source.Width||!Source.Height||Source.Width>1040||Source.Height>1040||
        !Source.Layers||Source.Layers>2||Scale<2||Scale>RendererSettings::MaxVulkanRasterScale)return false;
    const VkDeviceSize bytes=VkDeviceSize(Source.Width)*Source.Height*Source.Layers*4;
    VkPhysicalDeviceProperties properties{};vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(),&properties);
    if(bytes>properties.limits.maxStorageBufferRange||source.range>properties.limits.maxStorageBufferRange||
        output.range>properties.limits.maxStorageBufferRange)return false;
    if(xbrz&&!Vulkan::CreateDeviceBuffer(Context,Info,bytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
    NativeOffset=nativeWordOffset;InputWords=source.range/4;OutputWords=output.range/4;
    const auto device=Context.GetDevice();
    const u32 count=xbrz?3u:2u;
    const auto binding=[&](u32 i){return !xbrz&&i==1?2u:i;};
    VkDescriptorSetLayoutBinding bindings[3];for(u32 i=0;i<count;++i)bindings[i]={binding(i),VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    const VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,count,bindings};
    if(vkCreateDescriptorSetLayout(device,&si,nullptr,&SetLayout)!=VK_SUCCESS)return false;
    const VkPushConstantRange constants{VK_SHADER_STAGE_COMPUTE_BIT,0,4*sizeof(u32)};
    const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
    if(vkCreatePipelineLayout(device,&li,nullptr,&Layout)!=VK_SUCCESS)return false;
    const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,count};
    const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&ps};
    if(vkCreateDescriptorPool(device,&pi,nullptr,&Pool)!=VK_SUCCESS)return false;
    const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
    if(vkAllocateDescriptorSets(device,&ai,&Set)!=VK_SUCCESS)return false;
    const VkDescriptorBufferInfo buffers[]{source,xbrz?VkDescriptorBufferInfo{Info.Handle,0,Info.Size}:output,output};VkWriteDescriptorSet writes[3];
    for(u32 i=0;i<count;++i)writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,binding(i),0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&buffers[i],nullptr};
    vkUpdateDescriptorSets(device,count,writes,0,nullptr);
    if(!xbrz){
        std::string header="#version 450\n#define VULKAN_SOURCE_RECONSTRUCTION\nconst uint Scale="+std::to_string(Scale)+"u;\n";
        if(Source.NativeArtworkRGB)header+="#define NATIVE_ARTWORK_RGB\n";
        if(Source.AlphaOnly)header+="#define ARTWORK_SCALAR_ALPHA\n"+VulkanHalfStoreFunctions();
        Filter=Vulkan::CreateComputePipeline(Context,Layout,header+R"(
layout(local_size_x=8,local_size_y=8)in;
layout(std430,binding=0)readonly buffer Source{uint pixels[];} source;
layout(std430,binding=2)writeonly buffer Output{uint pixels[];} outputData;
layout(push_constant)uniform Parameters{uint width,height,inputOffset,outputOffset;}cmd;
#define SOURCE_SIZE ivec2(cmd.width,cmd.height)
#define uOutputSize vec2(uvec2(cmd.width,cmd.height)*Scale)
const vec2 uSourceShift=vec2(0);
const bool uUseCoverageSource=false,uTransparentSourceAware=false;
#ifdef ARTWORK_SCALAR_ALPHA
const bool uBoundedCoverageAlpha=true;
#else
const bool uBoundedCoverageAlpha=false;
#endif
const bool uResolvePremultipliedRGB=false,uBilinearAlpha=false;
#define COVERAGE_ALPHA(p) 1.0
vec4 SourceTexel(ivec2 p){
    uint plane=gl_GlobalInvocationID.z*cmd.width*cmd.height;
    return unpackUnorm4x8(source.pixels[cmd.inputOffset+plane+uint(p.y)*cmd.width+uint(p.x)]);
}
)"+(Source.NativeArtworkRGB?std::string{}:VulkanUpscaleShaders::CaptureFilter(Algorithm))+R"(
void main(){
    uvec2 p=gl_GlobalInvocationID.xy,size=uvec2(cmd.width,cmd.height)*Scale;
    if(any(greaterThanEqual(p,size)))return;
    uint plane=gl_GlobalInvocationID.z*size.x*size.y;
#ifdef NATIVE_ARTWORK_RGB
    uint inputPlane=gl_GlobalInvocationID.z*cmd.width*cmd.height;
    uint nearest=cmd.inputOffset+inputPlane+(p.y/Scale)*cmd.width+p.x/Scale;
    outputData.pixels[cmd.outputOffset+plane+p.y*size.x+p.x]=source.pixels[nearest];
#else
    vec4 color=FilterSpline36(vec2(p)+0.5);
#ifdef ARTWORK_SCALAR_ALPHA
    color=vec4(unpackHalf2x16(FragmentHalf(color.a)).x);
#endif
    outputData.pixels[cmd.outputOffset+plane+p.y*size.x+p.x]=packUnorm4x8(color);
#endif
}
)",Source.NativeArtworkRGB?"ArtworkNativeRGB":"ArtworkSpline36");
        return Filter!=VK_NULL_HANDLE;
    }
    std::string header="#version 450\n#define VULKAN_XBRZ_ARTWORK\n";
    if(Source.PreserveAlpha||Source.AlphaOnly)header+="#define XBRZ_PRESERVE_ALPHA\n";
    if(Source.TextureRGBA8)
        header+="#define XBRZ_TEXTURE_RGBA8\n"+VulkanHalfStoreFunctions();
    Preprocess=Vulkan::CreateComputePipeline(Context,Layout,header+
        "#define VULKAN_XBRZ_PREPROCESS\n#define XBRZ_NATIVE_BINDING 0\n#define XBRZ_INFO_BINDING 1\n"+Body(k2DXBRZ_PreprocessFS),"ArtworkXbrzPreprocess");
    Filter=Vulkan::CreateComputePipeline(Context,Layout,header+"#define XBRZ_ARTWORK_SCALE "+std::to_string(Scale)+"\n"+Body(k2DXBRZ_FreescaleFS),"ArtworkXbrzFilter");
    return Preprocess&&Filter;
}
void VulkanArtworkFilter::RecordSource(VkCommandBuffer command,u32 inputOffset,u32 outputOffset,u32 width,u32 height,u32 layers)const{
    layers = layers ? layers : Source.Layers;
    assert(layers <= Source.Layers);
    width=width?width:Source.Width;height=height?height:Source.Height;
    assert(width<=Source.Width&&height<=Source.Height);
    const VkDeviceSize pixels=VkDeviceSize(width)*height*layers;
    assert(inputOffset+pixels<=InputWords&&outputOffset+pixels*Scale*Scale<=OutputWords);
    const VkMemoryBarrier reuse{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&reuse,0,nullptr,0,nullptr);
    const u32 params[]{width,height,inputOffset,outputOffset};
    vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
    vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(params),params);
    const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT};
    if(Preprocess){
        vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Preprocess);
        vkCmdDispatch(command,(width+7)/8,(height+7)/8,layers);
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
    }
    vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Filter);
    vkCmdDispatch(command,(width*Scale+7)/8,(height*Scale+7)/8,layers);
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
}
}
