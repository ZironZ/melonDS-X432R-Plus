// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanWindowCompositor.h"
#include "ScreenSharpen.h"
#include "ScreenTemporalFilter.h"
#include "VulkanWindowHistory.h"
#include <algorithm>
#include <cstring>
#include <limits>
#include <cmath>

namespace melonDS::Vulkan
{
namespace
{
constexpr const char* Vertex = R"glsl(
#version 450
layout(push_constant) uniform Parameters {
    vec2 corners[4]; vec2 extent; uvec2 size; uint first; uint linear; float sharpen; uint stride;
    uvec4 history; uint temporalMode;
} p;
layout(location=0) out vec2 uv;
void main() {
    const int indices[6] = int[6](0,1,2,2,1,3);
    int i = indices[gl_VertexIndex];
    uv = vec2(i & 1, i >> 1);
    gl_Position = vec4(p.corners[i] / p.extent * 2.0 - 1.0, 0, 1);
}
)glsl";
constexpr const char* Fragment = R"glsl(
#version 450
layout(set=0,binding=0,std430) readonly buffer Pixels { uint pixels[]; };
layout(set=0,binding=1,std430) readonly buffer History { uint historyPixels[]; };
layout(push_constant) uniform Parameters {
    vec2 corners[4]; vec2 extent; uvec2 size; uint first; uint linear; float sharpen; uint stride;
    uvec4 history; uint temporalMode;
} p;
layout(location=0) in vec2 uv;
layout(location=0) out vec4 color;
layout(constant_id=0) const bool SharpenEnabled=false;
layout(constant_id=1) const bool TemporalEnabled=false;
// SHARED_SCREEN_SHARPEN
// SHARED_SCREEN_TEMPORAL_FILTER
vec4 samplePixel(ivec2 pos) {
    pos = clamp(pos, ivec2(0), ivec2(p.size)-1);
    return unpackUnorm4x8(pixels[p.first + uint(pos.y)*p.stride + uint(pos.x)]).bgra;
}
vec4 spatialPixel(vec2 coord) {
    if (p.linear == 0) return samplePixel(ivec2(floor(coord)));
    else {
        coord -= 0.5;
        ivec2 base = ivec2(floor(coord)); vec2 f = fract(coord);
        return mix(mix(samplePixel(base), samplePixel(base+ivec2(1,0)), f.x),
                    mix(samplePixel(base+ivec2(0,1)), samplePixel(base+ivec2(1,1)), f.x), f.y);
    }
}
vec3 historyPixel(ivec2 pos,uint offset){
    pos=clamp(pos,ivec2(0),ivec2(p.size)-1);
    return unpackUnorm4x8(historyPixels[offset+uint(pos.y)*p.size.x+uint(pos.x)]).bgr;
}
vec3 filteredHistory(vec2 coord,uint offset){
    if(p.linear==0u)return historyPixel(ivec2(floor(coord)),offset);
    coord-=0.5;ivec2 base=ivec2(floor(coord));vec2 f=fract(coord);
    return mix(mix(historyPixel(base,offset),historyPixel(base+ivec2(1,0),offset),f.x),
        mix(historyPixel(base+ivec2(0,1),offset),historyPixel(base+ivec2(1,1),offset),f.x),f.y);
}
vec4 filteredPixel(vec2 coord){
    vec4 current=spatialPixel(coord);if(!TemporalEnabled||p.temporalMode==0u)return current;
    vec3 previous1=filteredHistory(coord,p.history.x),previous2=filteredHistory(coord,p.history.y),previous3=filteredHistory(coord,p.history.z);
    vec3 previous4=p.temporalMode==2u?filteredHistory(coord,p.history.w):vec3(0);
    current.rgb=ResolveTemporalScreenColor(current.rgb,previous1,previous2,previous3,previous4,int(p.temporalMode));
    return current;
}
void main() {
    vec2 coord = uv * vec2(p.size);
    // A nearest sample chooses a texel first. Center all four sharpening
    // taps on its grid so rounding at a half-way boundary cannot skip a tap.
    if (SharpenEnabled && p.sharpen>0.0 && p.linear==0u) coord=floor(coord)+0.5;
    color = filteredPixel(coord);
    if(SharpenEnabled&&p.sharpen>0.0)color.rgb=SharpenScreenColor(color.rgb,
        filteredPixel(coord+vec2(-1,0)).rgb,filteredPixel(coord+vec2(1,0)).rgb,
        filteredPixel(coord+vec2(0,-1)).rgb,filteredPixel(coord+vec2(0,1)).rgb,p.sharpen);
}
)glsl";
struct Parameters
{
    float Corners[8];
    float Extent[2];
    u32 Size[2];
    u32 First, Linear;
    float Sharpen;
    u32 Stride;
    u32 History[4],TemporalMode;
};
static_assert(sizeof(Parameters) == 84);
}

WindowCompositor::WindowCompositor(Context& context):Ctx(context){}
WindowCompositor::~WindowCompositor()
{
    const auto device = Ctx.GetDevice();
    DestroyTarget();
    DestroyBuffer(device, Upload);
    DestroyBuffer(device, DeviceUpload);
    History.reset();
    for (auto pipeline : Pipeline) if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
    if (Pass) vkDestroyRenderPass(device,Pass,nullptr);
    if (Pool) vkDestroyDescriptorPool(device, Pool, nullptr);
    if (Layout) vkDestroyPipelineLayout(device, Layout, nullptr);
    if (SetLayout) vkDestroyDescriptorSetLayout(device, SetLayout, nullptr);
}

bool WindowCompositor::SupportsSharpen(const WindowPixels& source,const WindowQuad& quad)
{
    if(!source.Width||!source.Height)return false;
    const auto& c=quad.Corners;
    for(float v:c)if(!std::isfinite(v))return false;
    const float ux=c[2]-c[0],uy=c[3]-c[1],vx=c[4]-c[0],vy=c[5]-c[1];
    // For an axis-aligned quad every coordinate occurs twice. Comparing
    // the original corners avoids rounding a translated edge a second time.
    return (ux!=0 && vy!=0 && c[1]==c[3] && c[0]==c[4] && c[2]==c[6] && c[5]==c[7]) ||
           (uy!=0 && vx!=0 && c[0]==c[2] && c[1]==c[5] && c[4]==c[6] && c[3]==c[7]);
}

bool WindowCompositor::Init()
{
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(Ctx.GetPhysicalDevice(), &properties);
    Limits = properties.limits;
    const auto device = Ctx.GetDevice();
    const VkShaderStageFlags stages=VK_SHADER_STAGE_FRAGMENT_BIT|VK_SHADER_STAGE_COMPUTE_BIT;
    const VkDescriptorSetLayoutBinding bindings[]{{0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,stages,nullptr},
        {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,stages,nullptr}};
    VkDescriptorSetLayoutCreateInfo setInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setInfo.bindingCount = 2; setInfo.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &SetLayout) != VK_SUCCESS) return false;
    VkPushConstantRange push {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Parameters)};
    VkPipelineLayoutCreateInfo layoutInfo {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 1; layoutInfo.pSetLayouts = &SetLayout;
    layoutInfo.pushConstantRangeCount = 1; layoutInfo.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, &Layout) != VK_SUCCESS) return false;
    // Allocate all source sets together; no descriptor indexing feature is needed.
    VkDescriptorPoolSize poolSize {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 64};
    VkDescriptorPoolCreateInfo poolInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = 32; poolInfo.poolSizeCount = 1; poolInfo.pPoolSizes = &poolSize;
    if (vkCreateDescriptorPool(device,&poolInfo,nullptr,&Pool) != VK_SUCCESS) return false;
    std::array<VkDescriptorSetLayout,32> layouts;
    layouts.fill(SetLayout);
    Sets.resize(layouts.size());
    History=std::make_unique<WindowHistory>(Ctx,SetLayout);
    VkDescriptorSetAllocateInfo allocation {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocation.descriptorPool = Pool;
    allocation.descriptorSetCount = u32(layouts.size());
    allocation.pSetLayouts = layouts.data();
    return vkAllocateDescriptorSets(device,&allocation,Sets.data()) == VK_SUCCESS;
}

void WindowCompositor::DestroyTarget()
{
    const auto device = Ctx.GetDevice();
    if (Framebuffer) vkDestroyFramebuffer(device, Framebuffer, nullptr);
    if (View) vkDestroyImageView(device, View, nullptr);
    if (Image) vkDestroyImage(device, Image, nullptr);
    if (Memory) vkFreeMemory(device, Memory, nullptr);
    Framebuffer = VK_NULL_HANDLE; View = VK_NULL_HANDLE; Image = VK_NULL_HANDLE;
    Memory = VK_NULL_HANDLE; Extent = {};
}

bool WindowCompositor::Resize(u32 width, u32 height, VkFormat format)
{
    if (Image && Extent.width == width && Extent.height == height && Format == format) return true;
    if (!width || !height || (format != VK_FORMAT_B8G8R8A8_UNORM && format != VK_FORMAT_R8G8B8A8_UNORM)) return false;
    const auto device = Ctx.GetDevice();
    const bool reusePipeline = Pass && std::all_of(std::begin(Pipeline),std::end(Pipeline),[](auto p){return p!=VK_NULL_HANDLE;}) && Format == format;
    DestroyTarget();
    if (!reusePipeline) {
        for (auto& pipeline : Pipeline) { if (pipeline) vkDestroyPipeline(device,pipeline,nullptr); pipeline = VK_NULL_HANDLE; }
        if (Pass) vkDestroyRenderPass(device,Pass,nullptr);
        Pass = VK_NULL_HANDLE;
    }
    Format = format;
    VkImageCreateInfo imageInfo {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    imageInfo.imageType = VK_IMAGE_TYPE_2D; imageInfo.format = format;
    imageInfo.extent = {width, height, 1}; imageInfo.mipLevels = imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT; imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (vkCreateImage(device, &imageInfo, nullptr, &Image) != VK_SUCCESS) return false;
    VkMemoryRequirements requirements;
    vkGetImageMemoryRequirements(device, Image, &requirements);
    u32 memoryType;
    if (!Ctx.FindMemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, memoryType)) return false;
    VkMemoryAllocateInfo allocation {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.allocationSize = requirements.size; allocation.memoryTypeIndex = memoryType;
    if (vkAllocateMemory(device, &allocation, nullptr, &Memory) != VK_SUCCESS ||
        vkBindImageMemory(device, Image, Memory, 0) != VK_SUCCESS) return false;
    VkImageViewCreateInfo viewInfo {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    viewInfo.image = Image; viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D; viewInfo.format = format;
    viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(device, &viewInfo, nullptr, &View) != VK_SUCCESS) return false;
    VkAttachmentDescription attachment {};
    attachment.format = format; attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkAttachmentReference reference {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass {}; subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1; subpass.pColorAttachments = &reference;
    VkSubpassDependency dependencies[2] {};
    dependencies[0] = {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                       VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0};
    dependencies[1] = {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0};
    VkRenderPassCreateInfo passInfo {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    passInfo.attachmentCount = 1; passInfo.pAttachments = &attachment;
    passInfo.subpassCount = 1; passInfo.pSubpasses = &subpass;
    passInfo.dependencyCount = 2; passInfo.pDependencies = dependencies;
    if (!Pass && vkCreateRenderPass(device, &passInfo, nullptr, &Pass) != VK_SUCCESS) return false;
    VkFramebufferCreateInfo fbInfo {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fbInfo.renderPass = Pass; fbInfo.attachmentCount = 1; fbInfo.pAttachments = &View;
    fbInfo.width = width; fbInfo.height = height; fbInfo.layers = 1;
    if (vkCreateFramebuffer(device, &fbInfo, nullptr, &Framebuffer) != VK_SUCCESS) return false;
    if (reusePipeline) {
        Extent = {width,height};
        return true;
    }

    VkShaderModule vertex = CompileShader(Ctx, Vertex, VK_SHADER_STAGE_VERTEX_BIT, "Window vertex");
    VkShaderModule fragment = CompileShader(Ctx, ScreenEffects::WithTemporalFilter(ScreenEffects::WithSharpen(Fragment)), VK_SHADER_STAGE_FRAGMENT_BIT, "Window fragment");
    if (!vertex || !fragment) { if (vertex) vkDestroyShaderModule(device, vertex, nullptr); if (fragment) vkDestroyShaderModule(device, fragment, nullptr); return false; }
    VkPipelineShaderStageCreateInfo stages[2] {};
    for (int i = 0; i < 2; ++i) { stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; stages[i].pName = "main"; }
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT; stages[0].module = vertex;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module = fragment;
    VkPipelineVertexInputStateCreateInfo vertexInput {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL; raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo samples {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend {};
    blend.colorWriteMask = 15;
    blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA; blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.colorBlendOp = VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE; blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.alphaBlendOp = VK_BLEND_OP_ADD;
    VkPipelineColorBlendStateCreateInfo blending {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blending.attachmentCount = 1; blending.pAttachments = &blend;
    const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2; dynamic.pDynamicStates = states;
    VkGraphicsPipelineCreateInfo info {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = 2; info.pStages = stages; info.pVertexInputState = &vertexInput;
    info.pInputAssemblyState = &assembly; info.pViewportState = &viewport; info.pRasterizationState = &raster;
    info.pMultisampleState = &samples; info.pColorBlendState = &blending; info.pDynamicState = &dynamic;
    info.layout = Layout; info.renderPass = Pass;
    bool success = true;
    const VkSpecializationMapEntry entries[]{{0,0,sizeof(VkBool32)},{1,sizeof(VkBool32),sizeof(VkBool32)}};
    for (int i = 0; i < 8 && success; ++i) {
        // Keep optional neighbor reads/register pressure out of the default
        // shader. Both variants use the same source math and descriptor ABI.
        const VkBool32 effects[]{(i&2)?VK_TRUE:VK_FALSE,(i&4)?VK_TRUE:VK_FALSE};
        const VkSpecializationInfo specialization {2,entries,sizeof(effects),effects};
        stages[1].pSpecializationInfo=&specialization;
        blend.blendEnable = i&1;
        success = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &Pipeline[i]) == VK_SUCCESS;
    }
    vkDestroyShaderModule(device, vertex, nullptr); vkDestroyShaderModule(device, fragment, nullptr);
    if (success) Extent = {width, height};
    return success;
}

bool WindowCompositor::Prepare(const std::vector<WindowPixels>& sources)
{
    History->Begin();
    if (sources.size() > 32) return false;
    VkDeviceSize bytes = 0;
    for (const auto& source : sources) {
        const u64 pixels = u64(source.Width) * source.Height;
        const u64 stride=source.RowStride?source.RowStride:source.Width;
        const u64 required=source.FirstPixel+(u64(source.Height?source.Height-1:0)*stride)+source.Width;
        if (!pixels || stride<source.Width || required > std::numeric_limits<u32>::max()) return false;
        if (source.CPU) bytes += pixels * 4;
        else if (!source.Buffer.buffer || source.Buffer.range == VK_WHOLE_SIZE ||
                 source.Buffer.range > Limits.maxStorageBufferRange ||
                 required * 4 > source.Buffer.range ||
                 source.Buffer.offset % Limits.minStorageBufferOffsetAlignment) return false;
    }
    if (bytes > Limits.maxStorageBufferRange) return false;
    const auto device = Ctx.GetDevice();
    if (bytes > Upload.Size) {
        DestroyBuffer(device, Upload);
        DestroyBuffer(device, DeviceUpload);
        if (!CreateHostBuffer(Ctx, Upload, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT) ||
            !CreateDeviceBuffer(Ctx, DeviceUpload, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) return false;
    }
    UploadBytes = bytes;
    Sources = sources;
    if (sources.empty()) return true;
    VkDeviceSize offset = 0;
    for (size_t i = 0; i < Sources.size(); ++i) {
        auto& source = Sources[i];
        source.RowStride=source.RowStride?source.RowStride:source.Width;
        if (source.CPU) {
            const VkDeviceSize size = VkDeviceSize(source.Width) * source.Height * 4;
            if(source.RowStride==source.Width)
                std::memcpy(static_cast<u8*>(Upload.Mapped)+offset,source.CPU+source.FirstPixel,size);
            else for(u32 row=0;row<source.Height;++row)
                std::memcpy(static_cast<u8*>(Upload.Mapped)+offset+VkDeviceSize(row)*source.Width*4,
                    source.CPU+source.FirstPixel+u64(row)*source.RowStride,source.Width*4);
            source.FirstPixel = u32(offset / 4); source.Buffer = {DeviceUpload.Handle, 0, bytes}; offset += size;
            source.RowStride=source.Width;
        }
        if(!History->Prepare(u32(i),source.Width,source.Height,source.FirstPixel,source.RowStride,source.TemporalMode,source.FrameNumber))return false;
        // With temporal filtering off, binding 1 is unused. Bind the current
        // source there too, avoiding a tiny dummy allocation on Metal.
        const VkDescriptorBufferInfo buffers[]{source.Buffer, History->BufferInfo(u32(i), source.Buffer)};
        VkWriteDescriptorSet write {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = Sets[i];
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.descriptorCount = 2; // Consecutive bindings with identical types and stages.
        write.pBufferInfo = buffers;
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }
    return true;
}

void WindowCompositor::Record(VkCommandBuffer command, const std::vector<WindowQuad>& quads)
{
    if (UploadBytes) {
        VkMemoryBarrier reuse {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        reuse.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        reuse.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0,1,&reuse,0,nullptr,0,nullptr);
        const VkBufferCopy copy {0,0,UploadBytes};
        vkCmdCopyBuffer(command,Upload.Handle,DeviceUpload.Handle,1,&copy);
    }
    History->Record(command,Sets);
    // Both GPU compute/transfer producers and coherent host uploads feed the pass.
    VkMemoryBarrier barrier {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    VkClearValue clear {}; clear.color.float32[3] = 1;
    VkRenderPassBeginInfo begin {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = Pass; begin.framebuffer = Framebuffer; begin.renderArea.extent = Extent;
    begin.clearValueCount = 1; begin.pClearValues = &clear;
    vkCmdBeginRenderPass(command, &begin, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport viewport {0, 0, float(Extent.width), float(Extent.height), 0, 1};
    VkRect2D scissor {{0,0}, Extent};
    vkCmdSetViewport(command, 0, 1, &viewport); vkCmdSetScissor(command, 0, 1, &scissor);
    for (const auto& quad : quads) {
        if (quad.Source >= Sources.size()) continue;
        const auto& source = Sources[quad.Source];
        Parameters p {};
        std::copy(quad.Corners.begin(), quad.Corners.end(), p.Corners);
        p.Extent[0] = float(Extent.width); p.Extent[1] = float(Extent.height);
        p.Size[0] = source.Width; p.Size[1] = source.Height;
        p.First = source.FirstPixel; p.Linear = quad.Linear;
        p.Stride=source.RowStride;
        const auto history=History->Sampling(quad.Source);p.TemporalMode=history.Mode;
        std::copy(history.Offsets.begin(),history.Offsets.end(),p.History);
        p.Sharpen = std::clamp(quad.Sharpen,0.0f,0.5f);
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, Pipeline[(quad.Opaque?0:1)+(p.Sharpen>0?2:0)+(p.TemporalMode?4:0)]);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, Layout, 0, 1, &Sets[quad.Source], 0, nullptr);
        vkCmdPushConstants(command, Layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(p), &p);
        vkCmdDraw(command, 6, 1, 0, 0);
    }
    vkCmdEndRenderPass(command);
}
}
