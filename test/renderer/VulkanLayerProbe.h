// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VulkanColorShader.h"
#include "VulkanNativeLayerColorShader.h"
#include "VulkanScanoutEffects.h"
#include "LayerCompositionShader.h"
#include "NativeSceneReference.h"
#include "VulkanArtworkReadback.h"
#include "VulkanNativeLayerResolve.h"
#include "VulkanNativeLayerUpscale.h"
#include <cstring>

namespace melonDS::TestScenes
{
// Deliberately synthetic operands include odd RGB6 values, arbitrary
// per-pixel windows and an independently varied coverage plane. Dispatch
// scanout's effect and endpoint code after sampling, before LCD brightness.
struct LayerProbe
{
    const Vulkan::Context& Context;
    VkDescriptorSetLayout Descriptors{};
    VkDescriptorPool Pool{};
    VkDescriptorSet Set{};
    VkPipelineLayout Layout{};
    VkPipeline Pipeline{};
    Vulkan::Buffer Output;
    static constexpr u32 MetadataOnly=4;
    u32 Resolve=0, Screens=3;
    static constexpr u32 Span=Pixels*2;
    u32 Offset=0;

    ~LayerProbe()
    {
        auto device=Context.GetDevice();
        vkDestroyPipeline(device,Pipeline,nullptr);
        vkDestroyPipelineLayout(device,Layout,nullptr);
        vkDestroyDescriptorPool(device,Pool,nullptr);
        vkDestroyDescriptorSetLayout(device,Descriptors,nullptr);
        Vulkan::DestroyBuffer(device,Output);
    }
    bool Init(const Vulkan::Buffer& layers,const Vulkan::Buffer& controls,const Vulkan::Buffer& raster,
              const char* sampledShader=nullptr)
    {
        const auto device=Context.GetDevice();
        if(!Vulkan::CreateHostBuffer(Context,Output,7*Span*4+256,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT))return false;
        VkDescriptorSetLayoutBinding bindings[4];
        for(u32 i=0;i<4;++i)bindings[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
        const VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,4,bindings};
        if(vkCreateDescriptorSetLayout(device,&si,nullptr,&Descriptors)!=VK_SUCCESS)return false;
        const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT,0,8};
        const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&Descriptors,1,&range};
        if(vkCreatePipelineLayout(device,&li,nullptr,&Layout)!=VK_SUCCESS)return false;
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,4};
        const VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&size};
        if(vkCreateDescriptorPool(device,&pi,nullptr,&Pool)!=VK_SUCCESS)return false;
        const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&Descriptors};
        if(vkAllocateDescriptorSets(device,&ai,&Set)!=VK_SUCCESS)return false;
        const VkDescriptorBufferInfo info[]={{layers.Handle,0,layers.Size},{controls.Handle,0,controls.Size},
            {raster.Handle,0,raster.Size},{Output.Handle,0,Output.Size}};
        VkWriteDescriptorSet writes[4];
        for(u32 i=0;i<4;++i)writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,info+i,nullptr};
        vkUpdateDescriptorSets(device,4,writes,0,nullptr);
        static_assert(sizeof(SceneUpload)==384*20+Span*24 && sizeof(Controls)==384*16+Span*4);
        auto shader=WithLayerCompositionRules("#version 450\n// SHARED_LAYER_COMPOSITION_RULES\n");
        shader+=VulkanColorShader;
        shader+=VulkanNativeLayerColorShader;
        shader+=VulkanScanoutEffects;
        shader+=sampledShader?sampledShader:R"(
layout(local_size_x=128)in;
struct Row { uint direct,priorities,blend,factors,backdrop; };
struct Operand { uint bg[4],obj,mask; };
struct Sample3D { uint visual,semantics,compositor; };
layout(std430,binding=0)readonly buffer Sources { Row rows[384]; Operand scene[]; };
layout(std430,binding=1)readonly buffer Timing { uvec4 controls[384]; uint fallback[]; };
layout(std430,binding=2)readonly buffer Raster { Sample3D samples3D[]; };
layout(std430,binding=3)buffer Products { uint color[98304],low[98304],high[98304],meta[294912],flags[64],foreground[98304]; };
layout(push_constant)uniform Options {uint resolve,screens;};
uint encode(uint c){return brightnessBGRA(c,0u)&0xfffcfcfcu;}
void main(){
    uint x=gl_GlobalInvocationID.x,y=gl_GlobalInvocationID.y,i=y*256u+x,lcd=y/192u;
    Row row=rows[y];
    Operand pixel=scene[i];
    uint mask=pixel.mask;
    NativeLayerPair pair=NativeLayerPair(row.backdrop|0x20000000u,0u,26u,27u);
    for(uint b=row.direct&1u;b<4u;++b)
        if((mask&(1u<<b))!=0u)
            pair=InsertNativeLayer(pair,pixel.bg[b],b,(row.priorities>>(2*b))&3u);
    if((mask&16u)!=0u)pair=InsertNativeLayer(pair,pixel.obj,4u,(mask>>8u)&3u);
    bool activeRow=(controls[y].y&(1u<<26u))!=0u;
    meta[i*3]=activeRow?NativeRGBA8(pair.First):0u;
    meta[i*3+1]=activeRow?NativeRGBA8(pair.Second):0u;
    meta[i*3+2]=activeRow?NativeLayerMetadata(pair,mask,row.blend,row.factors):0u;
    foreground[i]=activeRow?NativeForegroundRGBA(scanoutColor(pair,mask,row.blend,row.factors,1.0,0u),pair.First>>24u):0u;
    if((screens&4u)!=0u)return;
    float coverage=1.0;
    int sx=int(x)+int(controls[y].z);
    if((row.direct&mask&1u)!=0u && sx>=0 && sx<256){
        Sample3D v=samples3D[(y%192u)*256u+uint(sx)];
        coverage=float(v.visual>>24u)/255.0;
        if((v.compositor>>24u)!=0u)
            pair=InsertNativeLayer(pair,((v.compositor>>2u)&0x003f3f3fu)|((64u|(v.compositor>>27u))<<24u),0u,row.priorities&3u);
    }
    uint c=scanoutColor(pair,mask,row.blend,row.factors,coverage,resolve);
    color[i]=activeRow?encode(c):fallback[i]&0xfffcfcfcu;
    if((screens&(1u<<lcd))!=0u){
        uint b=c,w=c;
        if((row.direct&1u)!=0u)scanoutEndpoints(pair,LayerOrderKey(0u,row.priorities&3u),mask,row.blend,row.factors,coverage,resolve,c,b,w);
        low[i]=activeRow?encode(b):color[i];
        high[i]=activeRow?encode(w):color[i];
        if(low[i]!=0xff000000u||high[i]!=0xfffcfcfcu)atomicOr(flags[lcd],2u);
    }
}
)";
        Pipeline=Vulkan::CreateComputePipeline(Context,Layout,shader,"ScanoutLayerProbe");
        return Pipeline!=VK_NULL_HANDLE;
    }
    VkDescriptorBufferInfo Metadata() const {return {Output.Handle,Span*12u,Span*12u};}
    VkDescriptorBufferInfo Foreground() const {return {Output.Handle,Span*24u+256u,Span*4u};}
    void RecordUploads(VkCommandBuffer cmd)
    {
        std::memset(static_cast<u32*>(Output.Mapped)+6*Span,0,8);
        const u32 options[]={Resolve,Screens};
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,Pipeline);
        vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
        vkCmdPushConstants(cmd,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,8,options);
        vkCmdDispatch(cmd,2,384,1);
        const VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT};
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&barrier,0,nullptr,0,nullptr);
    }
    VkDescriptorBufferInfo GetReconstructedInfo() const {return {Output.Handle,Offset*4u,Output.Size-Offset*4u};}
};


// Compose independently supplied row operands using the production raster
// resolve. Read the native scene, endpoint pair and layer metadata together.
struct ResolvedFrame {
    const Vulkan::Context& Context;
    Vulkan::Buffer Input{},Timing{};
    VulkanNative3DResolve Resolve;
    LayerProbe Probe;
    explicit ResolvedFrame(const Vulkan::Context& context):Context(context),Resolve(context),Probe{context}{}
    ~ResolvedFrame(){
        Vulkan::DestroyBuffer(Context.GetDevice(),Input);
        Vulkan::DestroyBuffer(Context.GetDevice(),Timing);
    }
    bool Run(const SceneUpload& scene,const Controls& controls,const VulkanRenderer3D::RasterImage& raster,
             std::vector<u32>& output){
        if(!Vulkan::CreateHostBuffer(Context,Input,sizeof(SceneUpload),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)||
           !Vulkan::CreateHostBuffer(Context,Timing,sizeof(Controls),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)||
           !Resolve.Init()||!Resolve.SetSource(raster))return false;
        std::memcpy(Input.Mapped,&scene,sizeof(scene));
        std::memcpy(Timing.Mapped,&controls,sizeof(controls));
        Vulkan::Buffer products{};
        products.Handle=Resolve.GetInfo().buffer;products.Size=Resolve.GetInfo().range;
        Probe.Resolve=3;
        return Probe.Init(Input,Timing,products)&&ReadReconstructedArtwork(Context,*this,0,6*LayerProbe::Span,output);
    }
    void RecordUploads(VkCommandBuffer cmd){
        Resolve.Record(cmd,{});
        Probe.RecordUploads(cmd);
    }
    VkDescriptorBufferInfo GetReconstructedInfo()const{return Probe.GetReconstructedInfo();}
};

// Physical stack fixture for arbitrary sampled RGB6 materials. Keep the
// native products on the device through reconstruction and LCD resolution.
struct LayerFrame {
    const Vulkan::Context& Context;
    Vulkan::Buffer Scene{},Timing{},Rows{},LCD{};
    LayerProbe Select;
    VulkanNativeLayerUpscale Filter;
    VulkanNativeLayerResolve Resolve;
    u32 Scale;
    LayerFrame(const Vulkan::Context& context,u32 scale)
        : Context(context),Select{context},Filter(context,256,192,scale,2),
          Resolve(context,scale),Scale(scale){}
    ~LayerFrame(){
        for(auto* b:{&Scene,&Timing,&Rows,&LCD})Vulkan::DestroyBuffer(Context.GetDevice(),*b);
    }
    bool Init(const VulkanRenderer3D::RasterImage* raster=nullptr){
        const auto host=[&](Vulkan::Buffer& b,size_t bytes){
            return Vulkan::CreateHostBuffer(Context,b,bytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        };
        if(!host(Scene,sizeof(SceneUpload))||!host(Timing,sizeof(Controls))||!host(Rows,384*16)||
            !Vulkan::CreateDeviceBuffer(Context,LCD,2ull*Pixels*Scale*Scale*4,
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
        new(Scene.Mapped)SceneUpload{};
        new(Timing.Mapped)Controls{};
        Select.Screens=LayerProbe::MetadataOnly;
        return Select.Init(Scene,Timing,Timing)&&Filter.Init(Select.Metadata(),true)&&
            Resolve.Init(Filter.GetInfo(),{Rows.Handle,0,Rows.Size},{Timing.Handle,0,Timing.Size},
                GetReconstructedInfo(),2)&&(raster?Resolve.BindRaster(*raster):Resolve.BindNoRaster());
    }
    DisplayCaptureLayerPixel* Line(u32 index,const SceneRow& state,u32 brightness=0,bool active=true){
        auto& scene=*static_cast<SceneUpload*>(Scene.Mapped);
        scene.Rows[index]=state;
        auto& control=static_cast<Controls*>(Timing.Mapped)->Rows[index];
        control[1]=brightness|(active?1u<<26:0);
        auto* compact=static_cast<u32*>(Rows.Mapped)+index*4;
        compact[0]=2u|(state.EnhancedMask&1u);
        compact[1]=state.Priorities;compact[2]=state.Blend;compact[3]=state.Factors;
        return scene.PixelsData.data()+index*256;
    }
    void RecordUploads(VkCommandBuffer cmd){
        Select.RecordUploads(cmd);
        Filter.Record(cmd,false);
        Resolve.Record(cmd,false,true);
    }
    VkDescriptorBufferInfo GetReconstructedInfo()const{return {LCD.Handle,0,LCD.Size};}
    bool Render(std::vector<u32>& result){
        return ReadReconstructedArtwork(Context,*this,0,2*Pixels*Scale*Scale,result);
    }
    bool Products(bool upscaled,std::vector<u32>& result){
        struct View {
            VkDescriptorBufferInfo Buffer;
            void RecordUploads(VkCommandBuffer){}
            VkDescriptorBufferInfo GetReconstructedInfo()const{return Buffer;}
        } view{upscaled?Filter.GetInfo():Select.Metadata()};
        return ReadReconstructedArtwork(Context,view,0,view.Buffer.range/4,result);
    }
};
}
