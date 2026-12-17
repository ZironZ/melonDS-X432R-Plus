// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanMaskedEdgeSmoothing.h"
#include "VulkanColorShader.h"
#include "RendererSettings.h"
namespace {
#include "OpenGL_shaders/2DStrictAffineMaskedOBJMLAAFS.h"
}
namespace melonDS {
VulkanMaskedEdgeSmoothing::~VulkanMaskedEdgeSmoothing(){
    const auto device=Context.GetDevice();
    if(Pipeline)vkDestroyPipeline(device,Pipeline,nullptr);
    if(Layout)vkDestroyPipelineLayout(device,Layout,nullptr);
    if(Pool)vkDestroyDescriptorPool(device,Pool,nullptr);
    if(SetLayout)vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    Vulkan::DestroyBuffer(device,Scratch);
}
bool VulkanMaskedEdgeSmoothing::InitScanout(VkDescriptorBufferInfo controls){
    if(Scale<2||Scale>RendererSettings::MaxVulkanRasterScale)return false;
    const VkDeviceSize bytes=2ull*256*192*Scale*Scale*sizeof(u32);
    VkPhysicalDeviceProperties properties{};vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(),&properties);
    if(bytes>properties.limits.maxStorageBufferRange)return false;
    if(!Vulkan::CreateDeviceBuffer(Context,Scratch,bytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT))return false;
    const auto device=Context.GetDevice();
    VkDescriptorSetLayoutBinding bindings[3];
    for(u32 i=0;i<3;++i)bindings[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    const VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,3,bindings};
    if(vkCreateDescriptorSetLayout(device,&si,nullptr,&SetLayout)!=VK_SUCCESS)return false;
    const VkPushConstantRange constants{VK_SHADER_STAGE_COMPUTE_BIT,0,5*sizeof(u32)};
    const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
    if(vkCreatePipelineLayout(device,&li,nullptr,&Layout)!=VK_SUCCESS)return false;
    const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,3};
    const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&ps};
    if(vkCreateDescriptorPool(device,&pi,nullptr,&Pool)!=VK_SUCCESS)return false;
    const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
    if(vkAllocateDescriptorSets(device,&ai,&Set)!=VK_SUCCESS)return false;
    const VkDescriptorBufferInfo scratch{Scratch.Handle,0,Scratch.Size};
    const VkDescriptorBufferInfo infos[]{scratch,scratch,controls};VkWriteDescriptorSet writes[3];
    for(u32 i=0;i<3;++i)writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&infos[i],nullptr};
    vkUpdateDescriptorSets(device,3,writes,0,nullptr);
    std::string body=k2DStrictAffineMaskedOBJMLAAFS;const auto version=body.find("#version");
    body.erase(version,body.find('\n',version)-version+1);
    std::string source="#version 450\n#define VULKAN_MASKED_EDGE_SMOOTHING\n";
    source+="const uint Scale="+std::to_string(Scale)+"u;\n"+
        VulkanColorShader+R"(
layout(local_size_x=8,local_size_y=8)in;
layout(std430,binding=0)readonly buffer Source{uint pixels[];} inputColor;
layout(std430,binding=1)writeonly buffer Output{uint pixels[];} outputColor;
layout(std430,binding=2)readonly buffer Controls{uvec4 rows[384];} controls;
layout(push_constant)uniform Parameters{uint owners,lateBrightness,quantizeInput,preserveMasks,screens;} cmd;
uint screen;
uint PixelIndex(ivec2 p){
    return (screen*192u*Scale+uint(p.y))*256u*Scale+uint(p.x);
}
ivec2 MaskTextureSize(int textureID,int level){return ivec2(256,192)*int(Scale);}
vec4 MaskTextureFetch(int textureID,ivec2 p,int level){
    uint color=inputColor.pixels[PixelIndex(p)];
    if(textureID==1)return vec4(((color>>24u)&cmd.owners)!=0u?1.0:0.0);
    if(cmd.quantizeInput!=0u)color=(color>>2u&0x003F3F3Fu)<<2u;
    return vec4(unpackUnorm4x8(color).rgb,1.0);
}
#define FinalColorTex 0
#define OBJMaskTex 1
#define uScaleFactor int(Scale)
#define uDebugCoverage false
#define textureSize MaskTextureSize
#define texelFetch MaskTextureFetch
vec4 oColor;
)"+body+R"(
void main(){
    uvec3 p=gl_GlobalInvocationID;if(p.x>=256u*Scale||p.y>=192u*Scale)return;
    screen=p.z;
    if((cmd.screens&(1u<<screen))==0u)return;
    uint row=screen*192u+p.y/Scale,index=PixelIndex(ivec2(p.xy));
    SmoothMaskedEdge(ivec2(p.xy));
    uint color=packUnorm4x8(oColor);
    if(cmd.lateBrightness!=0u){uvec3 bgr=((uvec3(color)>>RGB6Shift)&255u)>>2u;
        color=brightnessBGRA(packed(bgr.bgr,RGB6Shift),controls.rows[row].y);}
    uint masks=cmd.preserveMasks!=0u?(inputColor.pixels[index]&0xFF000000u):0xFF000000u;
    outputColor.pixels[index]=(color&0x00FFFFFFu)|masks;
}
)";
    Pipeline=Vulkan::CreateComputePipeline(Context,Layout,source,"ScanoutMaskedEdgeSmoothing");
    return Pipeline!=VK_NULL_HANDLE;
}
bool VulkanMaskedEdgeSmoothing::BindSource(VkDescriptorBufferInfo source){
    if(!source.buffer||(source.range!=VK_WHOLE_SIZE&&source.range<Scratch.Size))return false;
    source.range=Scratch.Size;Input=source;
    const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,0,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&Input,nullptr};
    vkUpdateDescriptorSets(Context.GetDevice(),1,&write,0,nullptr);return true;
}
void VulkanMaskedEdgeSmoothing::Record(VkCommandBuffer command,bool lateBrightness,bool separateOwners,u32 screens)const{
    if(separateOwners){
        // Match GL's ordered passes, retaining both immutable masks and the
        // first pass's UNORM8 color for the background pass. Brightness is last.
        RecordPass(command,1,false,lateBrightness,true,screens);
        RecordPass(command,2,lateBrightness,false,false,screens);
    }else RecordPass(command,3,lateBrightness,lateBrightness,false,screens);
}
void VulkanMaskedEdgeSmoothing::RecordPass(VkCommandBuffer command,u32 owners,bool lateBrightness,bool quantizeInput,bool preserveMasks,u32 screens)const{
    const VkMemoryBarrier reuse{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
        VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&reuse,0,nullptr,0,nullptr);
    vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Pipeline);
    vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
    const u32 parameters[]{owners,u32(lateBrightness),u32(quantizeInput),u32(preserveMasks),screens};
    vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(parameters),parameters);
    vkCmdDispatch(command,(256*Scale+7)/8,(192*Scale+7)/8,2);
    const VkMemoryBarrier copy{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&copy,0,nullptr,0,nullptr);
    const auto offset=screens==2 ? Scratch.Size/2 : 0;
    const VkBufferCopy region{offset,Input.offset+offset,screens==3 ? Scratch.Size : Scratch.Size/2};
    vkCmdCopyBuffer(command,Scratch.Handle,Input.buffer,1,&region);
    const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT};
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,1,&ready,0,nullptr,0,nullptr);
}
}
