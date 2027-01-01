/*
    Copyright 2016-2026 melonDS team

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

#include "GPU3D_Vulkan.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <system_error>
#include <thread>
#include <cassert>
#include <cstring>
#include <string>


#include "GPU.h"
#include "GPU3D_TexcacheDecode.h"
#include "GPU3D_TexcacheScale.h"
#include "VulkanTextureScaler.h"
#include "MovieDetector.h"
#include "GPU3D_TextureScaleRegion.h"
#include "NDS.h"
#include "VulkanTextureMipWorkspace.h"
#include "VulkanNativeReconstruction.h"
#include "VulkanRasterShaderSource.h"
#include "VulkanSSAO.h"
#include "SSAODepth.h"
#include "VulkanTextureAF.h"
#include "Platform.h"
#include "RendererSettings.h"
#include "TexturePromotionPolicy.h"
#include "TextureChangePolicy.h"
#include "TextureSourceHash.h"
#include "GPU3D_Texture2DPolicy.h"
#include "GPU3D_TextureSamplingPolicy.h"
#include "GPU3D_TextureBoundsPolicy.h"
#include "GPU3D_TextureMarginPolicy.h"
#include "GPU3D_TextureMarginChurnPolicy.h"
#include <unordered_set>
#include "GPU3D_TextureMipPolicy.h"
#include "GPU3D_TexcacheMip.h"
#include "WideMelon.h"
#include "WideTransitionPolicy.h"
#include "WideTransitionMask.h"

namespace melonDS
{
// The two raster preparations see the same coherent guest VRAM. Hand off
// native decodes for filtered uploads only during that pair of calls.
struct NativeDecodeBatch
{
    struct Image
    {
        std::vector<u32> Pixels;
        std::array<u64,3> SourceHashes;
    };
    std::unordered_map<u64, Image> Images;
    size_t Texels = 0;
    static constexpr size_t Limit = 1024 * 1024; // one maximum-size DS texture
};

struct VulkanTextureMemory
{
    VulkanTextureImagePool Images;
    std::optional<NativeDecodeBatch> Decodes;
    VRAMUploadSnapshot Texture, Palette;
    u64 Frame = 1, RetainedTexels = 0;
    VulkanRenderer3D::TextureCacheStats Stats;
    bool LoggedScaledUpload = false;
    std::vector<VulkanTextureCacheKey> PromotionQueue;
    std::unordered_map<u64,TextureMarginChurnEntry> MarginChurn;
    std::unordered_set<u64> OverBudgetMarginBases;
    u32 NewMarginVariants=0;
    struct SourceHistory : TextureChangeHistory
    {
        std::array<u64,3> LastRetired {};
        u64 LastSource = ~u64(0);
    };
    std::unordered_map<u32,SourceHistory> ChangeHistory;
    u32 FrequentPromotions=0;
    u64 FrequentPromotionTexels=0;
};

using Platform::Log;
using Platform::LogLevel;

namespace
{

std::array<u64,3> SourceContentHashes(const VulkanTextureMemory& memory,u64 resource)
{
    return HashTextureSourceContent(TextureSourceLayout::Decode(u32(resource),u32(resource>>32)&0x1FFF),
        memory.Texture.UploadedBytes().data(),memory.Palette.UploadedBytes().data());
}

// Texture and palette ranges wrap independently in DS VRAM.
template<size_t N>
std::string TextureKeyBytes(const u8 (&vram)[N], TextureSourceRange range)
{
    const size_t first = std::min<size_t>(range.Bytes, N - range.Address);
    const char* data = reinterpret_cast<const char*>(vram);
    std::string bytes(data + range.Address, first);
    bytes.append(data, range.Bytes - first);
    return bytes;
}

// Palette variants and sampling rectangles share one source/policy budget.
u64 TextureMarginBase(const VulkanTextureCacheKey& key)
{
    return key.Resource & ~(((1ull<<13)-1)<<32);
}

struct NativeTextureMipPolicy
{
    u32 Minimum;
    bool Quality;
    bool NativeFloor=false;
    bool UseNativeMipFloor()const{return NativeFloor;}
    bool UseQualityAlphaHandling()const{return Quality;}
    u32 FilterableMipMinDimension()const{return Minimum;}
};

struct alignas(16) MetaUniform
{
    u32 NumPolygons;
    u32 NumVariants;
    s32 AlphaRef;
    u32 DispCnt;
    u32 ToonTable[34][4];
    u32 ClearColor;
    u32 ClearDepth;
    u32 ClearAttr;
    u32 FogOffset;
    u32 FogShift;
    u32 FogColor;
    float ClearBitmapOffset[2];
    u32 SetupCount;
    u32 HighPrecisionUV;
    u32 UseWBuffer;
    float SSAOStrength;
};

static_assert(sizeof(MetaUniform) == 608);

std::array<u32,6> RasterSpecialization(const ComputeRasterLayout& layout, int scale, VkExtent2D view)
{
    return {u32(scale), view.width*u32(scale), view.height*u32(scale),
            u32(layout.Width), u32(layout.Height), u32(layout.MaxWorkTiles())};
}

}

VulkanRenderer3D::VulkanRenderer3D(melonDS::GPU3D& gpu3D, Vulkan::Context& context) noexcept
    : VulkanRenderer3D(gpu3D, context, 1, false, {})
{
}

VulkanRenderer3D::VulkanRenderer3D(melonDS::GPU3D& gpu3D, Vulkan::Context& context, TextureCacheLimits limits) noexcept
    : VulkanRenderer3D(gpu3D, context, 1, false, limits)
{
}

VulkanRenderer3D::VulkanRenderer3D(melonDS::GPU3D& gpu3D, Vulkan::Context& context, int scale,
                                     bool captureTextures, TextureCacheLimits limits,bool presentationRaster) noexcept
    : Renderer3D(gpu3D)
    , Context(context)
    , RasterScale(scale)
    , PresentationRaster(presentationRaster)
    , ViewExtent{u32(WideMelon::Width()),u32(WideMelon::Height())}
    , Layout(MakeComputeRasterLayout(ViewExtent.width * scale, ViewExtent.height * scale, scale))
    , CaptureTextureSampling(captureTextures)
    , ScratchNeedsClear(scale == 1)
    , CacheLimits {std::max<u64>(limits.Texels, 1), std::max(limits.Entries, 1u)}
{
}

VulkanRenderer3D::~VulkanRenderer3D()
{
    NativeLighting.reset();
    ScaledRaster.reset();
    DestroyResources();
}

static bool SupportsRasterTile(const VkPhysicalDeviceLimits& limits, u32 tile)
{
    return tile <= limits.maxComputeWorkGroupSize[0] && tile <= limits.maxComputeWorkGroupSize[1] &&
           tile * tile <= limits.maxComputeWorkGroupInvocations;
}

int VulkanRenderer3D::MaxRasterScale(const VkPhysicalDeviceLimits& limits, int width, int height)
{
    for (int scale = RendererSettings::MaxVulkanRasterScale; scale > 1; --scale)
    {
        const auto layout = MakeComputeRasterLayout(width * scale, height * scale, scale);
        const auto tileBytes = VkDeviceSize(layout.TileSize) * layout.TileSize * layout.MaxWorkTiles() * sizeof(u32);
        if (SupportsRasterTile(limits, layout.TileSize) && tileBytes <= limits.maxStorageBufferRange && u32(layout.Width) <= limits.maxImageDimension2D &&
            u32(layout.Height) <= limits.maxImageDimension2D)
            return scale;
    }
    return 1;
}

bool VulkanRenderer3D::Init()
{
    VkPhysicalDeviceProperties properties {};
    vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(), &properties);
    const auto& limits = properties.limits;
    MaxTextureDimension=limits.maxImageDimension2D;
    MaxTextureBufferBytes=limits.maxStorageBufferRange;
    const auto tileBytes = VkDeviceSize(Layout.TileSize) * Layout.TileSize * Layout.MaxWorkTiles() * sizeof(u32);
    if (!SupportsRasterTile(limits, Layout.TileSize) || tileBytes > limits.maxStorageBufferRange ||
        u32(Layout.Width) > limits.maxImageDimension2D || u32(Layout.Height) > limits.maxImageDimension2D)
        return false;
    MaxSpanCapacity = std::min(limits.maxTexelBufferElements,
                              u32(limits.maxStorageBufferRange / sizeof(SpanSetupX)));
    if (RasterScale == 1 && !Expanded())
        MaxSpanCapacity = std::min(MaxSpanCapacity, InitialSpanCapacity);

    VkDevice device = Context.GetDevice();

    VkCommandBufferAllocateInfo commandBufferInfo = {};
    commandBufferInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    commandBufferInfo.commandPool = Context.GetCommandPool();
    commandBufferInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    commandBufferInfo.commandBufferCount = 1;
    VkResult result = vkAllocateCommandBuffers(device, &commandBufferInfo, &CommandBuffer);
    if (result != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: failed to allocate command buffer: %s (%d)\n",
            Vulkan::ResultName(result), result);
        return false;
    }

    VkFenceCreateInfo fenceInfo = {};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    result = vkCreateFence(device, &fenceInfo, nullptr, &Fence);
    if (result != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: failed to create fence: %s (%d)\n",
            Vulkan::ResultName(result), result);
        return false;
    }

    if (!CreateColorImage() || (RasterScale == 1 && !CreateReadbackBuffer()))
        return false;
    Log(LogLevel::Info, "Vulkan: creating compute pipeline layouts\n");
    if (!CreatePipelineLayouts())
        return false;
    Log(LogLevel::Info, "Vulkan: compiling compute pipelines\n");
    if (!CreatePipelines())
        return false;
    Log(LogLevel::Info, "Vulkan: creating compute resources\n");
    return CreateComputeResources();
}

bool VulkanRenderer3D::CreatePipelines()
{
    using namespace VulkanRendererShaders;
    // Compile modules on the emulation thread. This preserves the frontend's
    // preparation callback and keeps shaderc and the file cache single-threaded.
    struct Job
    {
        VkPipeline* Output;
        VkPipelineLayout Layout;
        VkShaderModule Module;
        std::string Name;
    };
    std::vector<Job> jobs;
    const bool expanded = ViewExtent.width != 256 || ViewExtent.height != 192;
    const auto add = [&](VkPipeline& output, VkPipelineLayout layout, const std::string& source,
                         const std::vector<const char*>& defines, const std::string& name, bool capture = false)
    {
        const auto shader = RasterShaderSource(
            SSAO && std::string_view(defines.front()) == "FinalPass" ? SSAOFinalPass() : source,
            defines, Layout.TileSize, expanded,
            !capture && FilteredTextures(), !capture && RasterScale > 1 && RequestedSpriteUVInset,
            capture, TextureFilter.Implementation == TextureAF::Mode::Manual ?
                TextureAF::ManualShader(TextureFilter.MaxAnisotropy()) : std::string{});
        jobs.push_back({&output, layout, VK_NULL_HANDLE, name});
        jobs.back().Module = Vulkan::CompileComputeShader(Context, shader, name.c_str());
    };

    add(InterpSpanPipelines[0], SpanPipelineLayout, InterpSpans, {"InterpSpans", "ZBuffer"}, "InterpSpansZ");
    add(InterpSpanPipelines[1], SpanPipelineLayout, InterpSpans, {"InterpSpans", "WBuffer"}, "InterpSpansW");
    add(BinPipeline, BasePipelineLayout, BinCombined, {"BinCombined"}, "BinCombined");
    const auto& blend = SSAO ? SSAODepthBlend() : DepthBlend;
    add(DepthBlendPipelines[0], ClearPipelineLayout, blend, {"DepthBlend", "ZBuffer"}, "DepthBlendZ");
    add(DepthBlendPipelines[1], ClearPipelineLayout, blend, {"DepthBlend", "WBuffer"}, "DepthBlendW");
    add(UntexturedPipelines[0], RasterPipelineLayout, Rasterise, {"Rasterise", "ZBuffer", "NoTexture"}, "RasterNoTextureZ");
    add(UntexturedPipelines[1], RasterPipelineLayout, Rasterise, {"Rasterise", "WBuffer", "NoTexture"}, "RasterNoTextureW");
    add(UntexturedPipelines[2], RasterPipelineLayout, Rasterise, {"Rasterise", "ZBuffer", "NoTexture", "Toon"}, "RasterNoTextureToonZ");
    add(UntexturedPipelines[3], RasterPipelineLayout, Rasterise, {"Rasterise", "WBuffer", "NoTexture", "Toon"}, "RasterNoTextureToonW");
    add(UntexturedPipelines[4], RasterPipelineLayout, Rasterise, {"Rasterise", "ZBuffer", "NoTexture", "Highlight"}, "RasterNoTextureHighlightZ");
    add(UntexturedPipelines[5], RasterPipelineLayout, Rasterise, {"Rasterise", "WBuffer", "NoTexture", "Highlight"}, "RasterNoTextureHighlightW");
    constexpr const char* modes[] = {"Decal", "Modulate", "Toon", "Highlight"};
    for (u32 i = 0; i < TexturedPipelines.size(); ++i)
    {
        const char* depth = (i & 1) ? "WBuffer" : "ZBuffer";
        const std::vector<const char*> defines {"Rasterise", depth, "UseTexture", modes[i / 2]};
        const std::string name = std::string("RasterTexture") + modes[i / 2] + ((i & 1) ? "W" : "Z");
        add(TexturedPipelines[i], RasterPipelineLayout, Rasterise, defines, name);
        if (CaptureTextureSampling)
            add(CaptureTexturePipelines[i], RasterPipelineLayout, Rasterise, defines, name + "Capture", true);
    }
    add(ShadowPipelines[0], RasterPipelineLayout, Rasterise, {"Rasterise", "ZBuffer", "ShadowMask"}, "RasterShadowZ");
    add(ShadowPipelines[1], RasterPipelineLayout, Rasterise, {"Rasterise", "WBuffer", "ShadowMask"}, "RasterShadowW");
    add(ClearCoarseBinPipeline, BasePipelineLayout, ClearCoarseBinMask, {"ClearCoarseBinMask"}, "ClearCoarseBinMask");
    add(ClearIndirectWorkPipeline, BasePipelineLayout, ClearIndirectWorkCount, {"ClearIndirectWorkCount"}, "ClearIndirectWorkCount");
    add(WorkOffsetPipeline, BasePipelineLayout, CalcOffsets, {"CalculateWorkOffsets"}, "CalculateWorkOffsets");
    add(SortWorkPipeline, BasePipelineLayout, SortWork, {"SortWork"}, "SortWork");
    add(FinalPassPipelines[0], OutputPipelineLayout, FinalPass, {"FinalPass"}, "FinalPass");
    add(FinalPassPipelines[1], OutputPipelineLayout, FinalPass, {"FinalPass", "EdgeMarking"}, "FinalPassEdge");
    add(FinalPassPipelines[2], OutputPipelineLayout, FinalPass, {"FinalPass", "Fog"}, "FinalPassFog");
    add(FinalPassPipelines[3], OutputPipelineLayout, FinalPass, {"FinalPass", "EdgeMarking", "Fog"}, "FinalPassEdgeFog");
    add(FinalPassPipelines[4], OutputPipelineLayout, FinalPass, {"FinalPass", "AntiAliasing"}, "FinalPassAA");
    add(FinalPassPipelines[5], OutputPipelineLayout, FinalPass, {"FinalPass", "AntiAliasing", "EdgeMarking"}, "FinalPassAAEdge");
    add(FinalPassPipelines[6], OutputPipelineLayout, FinalPass, {"FinalPass", "AntiAliasing", "Fog"}, "FinalPassAAFog");
    add(FinalPassPipelines[7], OutputPipelineLayout, FinalPass, {"FinalPass", "AntiAliasing", "EdgeMarking", "Fog"}, "FinalPassAAEdgeFog");

    std::vector<Vulkan::Context::PipelineWarmupJob> warmupJobs;
    if (PresentationRaster && RasterScale > 1)
    {
        const u32 scale = static_cast<u32>(RasterScale);
        if (WarmupCutsceneMode > 0)
            Context.CollectMovieWarmupJobs(WarmupCutsceneMode, scale, warmupJobs);
        if (RequestedTextureScaling && RendererSettings::IsGLArtCNNAlgorithm(RequestedTextureAlgorithm))
        {
            Context.CollectArtCNNWarmupJobs(scale, RequestedTextureAlgorithm == RendererSettings::GLScaleAlgorithm::ArtCNNDN,
                                            /*artwork=*/true, /*preserveAlpha=*/false, /*textureRGBA8=*/true, warmupJobs);
        }
        if (WarmupCuNNyScreen)
            Context.CollectCuNNyHalfWarmupJobs(false, warmupJobs);
        if (WarmupCuNNyLayers)
            Context.CollectCuNNyHalfWarmupJobs(true, warmupJobs);
        if (WarmupFinalArtCNN >= 0)
        {
            Context.CollectArtCNNWarmupJobs(scale, WarmupFinalArtCNN == 1,
                                            /*artwork=*/false, /*preserveAlpha=*/false, /*textureRGBA8=*/false, warmupJobs);
        }
        if (WarmupArtworkArtCNN >= 0 && WarmupArtworkScale > 1)
        {
            Context.CollectArtCNNWarmupJobs(WarmupArtworkScale, WarmupArtworkArtCNN == 1,
                                            /*artwork=*/true, /*preserveAlpha=*/false, /*textureRGBA8=*/false, warmupJobs);
            Context.CollectArtCNNWarmupJobs(WarmupArtworkScale, WarmupArtworkArtCNN == 1,
                                            /*artwork=*/true, /*preserveAlpha=*/true, /*textureRGBA8=*/false, warmupJobs);
        }
    }
    if (PresentationRaster)
        Context.CollectArtworkWarmupJobs(WarmupArtwork, warmupJobs);
    const size_t warmupCount = warmupJobs.size();
    const size_t totalJobs = warmupCount + jobs.size();

    // Every job has a distinct output. Device, layouts and specialization
    // data remain immutable until all workers have joined. Vulkan synchronizes the shared cache.
    const auto spec = RasterSpecialization(Layout, RasterScale, ViewExtent);
    const auto device = Context.GetDevice();
    std::atomic_size_t next{0};
    const auto compile = [&] {
        for (;;)
        {
            const auto i = next.fetch_add(1, std::memory_order_relaxed);
            if (i >= totalJobs) break;
            if (i < warmupCount)
            {
                warmupJobs[i].Compile(Context);
                continue;
            }
            const auto& job = jobs[i - warmupCount];
            if (job.Module)
                *job.Output = Vulkan::CreateSizedComputePipeline(Context, job.Layout, job.Module, spec);
        }
    };

    constexpr unsigned MaxThreads = 8;
    const unsigned count = std::clamp(std::thread::hardware_concurrency(), 1u, MaxThreads);
    std::array<std::thread, MaxThreads - 1> workers;
    for (unsigned i = 1; i < count; ++i)
    {
        try { workers[i - 1] = std::thread(compile); }
        catch (const std::system_error&) { break; } // Caller can finish the batch.
    }
    compile();
    for (auto& worker : workers)
        if (worker.joinable()) worker.join();

    Context.CommitWarmupJobs(warmupJobs);

    bool success = true;
    for (const auto& job : jobs)
    {
        if (job.Module) vkDestroyShaderModule(device, job.Module, nullptr);
        if (!*job.Output)
        {
            Log(LogLevel::Error, "Vulkan: failed to create compute pipeline %s\n", job.Name.c_str());
            success = false;
        }
    }
    return success;
}

bool VulkanRenderer3D::CreateDescriptorSetLayout(
    const std::vector<VkDescriptorSetLayoutBinding>& bindings,
    VkDescriptorSetLayout& layout)
{
    VkDescriptorSetLayoutCreateInfo info = {};
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    info.bindingCount = static_cast<u32>(bindings.size());
    info.pBindings = bindings.data();
    const VkResult result = vkCreateDescriptorSetLayout(Context.GetDevice(), &info, nullptr,
                                                         &layout);
    if (result != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: failed to create descriptor layout: %s (%d)\n",
            Vulkan::ResultName(result), result);
        return false;
    }
    return true;
}

bool VulkanRenderer3D::CreatePipelineLayout(
    const std::vector<VkDescriptorSetLayout>& setLayouts, bool pushConstants,
    VkPipelineLayout& layout)
{
    VkPushConstantRange pushConstantRange = {};
    pushConstantRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pushConstantRange.size = 20;

    VkPipelineLayoutCreateInfo info = {};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    info.setLayoutCount = static_cast<u32>(setLayouts.size());
    info.pSetLayouts = setLayouts.data();
    info.pushConstantRangeCount = pushConstants ? 1 : 0;
    info.pPushConstantRanges = pushConstants ? &pushConstantRange : nullptr;
    const VkResult result = vkCreatePipelineLayout(Context.GetDevice(), &info, nullptr, &layout);
    if (result != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: failed to create pipeline layout: %s (%d)\n",
            Vulkan::ResultName(result), result);
        return false;
    }
    return true;
}

bool VulkanRenderer3D::CreatePipelineLayouts()
{
    std::vector<VkDescriptorSetLayoutBinding> bufferBindings(8);
    for (u32 i = 0; i < bufferBindings.size(); i++)
    {
        bufferBindings[i].binding = i;
        bufferBindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bufferBindings[i].descriptorCount = 1;
        bufferBindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    if (!CreateDescriptorSetLayout(bufferBindings, BufferSetLayout)) return false;

    VkDescriptorSetLayoutBinding uniformBinding = {};
    uniformBinding.binding = 0;
    uniformBinding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    uniformBinding.descriptorCount = 1;
    uniformBinding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    if (!CreateDescriptorSetLayout({uniformBinding}, UniformSetLayout)) return false;

    VkDescriptorSetLayoutBinding spanBinding = {};
    spanBinding.binding = 0;
    spanBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
    spanBinding.descriptorCount = 1;
    spanBinding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    if (!CreateDescriptorSetLayout({spanBinding}, SpanImageSetLayout)) return false;

    std::vector<VkDescriptorSetLayoutBinding> textureBindings(1);
    for (u32 i = 0; i < textureBindings.size(); i++)
    {
        textureBindings[i].binding = i;
        textureBindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        textureBindings[i].descriptorCount = 1;
        textureBindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    if (CaptureTextureSampling)
    {
        for (u32 binding : {1u, 2u})
            textureBindings.push_back({binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                        VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
    }
    if (!CreateDescriptorSetLayout(textureBindings, TextureSetLayout)) return false;
    const std::vector<VkDescriptorSetLayoutBinding> clearBindings = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    if (!CreateDescriptorSetLayout(clearBindings, ClearTextureSetLayout)) return false;

    VkDescriptorSetLayoutBinding outputBinding = {};
    outputBinding.binding = 0;
    outputBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    outputBinding.descriptorCount = 1;
    outputBinding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    std::vector<VkDescriptorSetLayoutBinding> outputs{outputBinding};
    for (u32 i = 1; i < OutputCount(); ++i)
    {
        outputBinding.binding = i;
        outputs.push_back(outputBinding);
    }
    if (!CreateDescriptorSetLayout(outputs, OutputImageSetLayout)) return false;

    if (!CreatePipelineLayout({BufferSetLayout, UniformSetLayout}, false,
                              BasePipelineLayout)) return false;
    if (!CreatePipelineLayout({BufferSetLayout, UniformSetLayout, SpanImageSetLayout}, false,
                              SpanPipelineLayout)) return false;
    if (!CreatePipelineLayout({BufferSetLayout, UniformSetLayout, TextureSetLayout}, true,
                              RasterPipelineLayout)) return false;
    if (!CreatePipelineLayout({BufferSetLayout, UniformSetLayout, ClearTextureSetLayout}, false,
                              ClearPipelineLayout)) return false;
    if (!CreatePipelineLayout({BufferSetLayout, UniformSetLayout, OutputImageSetLayout}, false,
                              OutputPipelineLayout)) return false;

    return true;
}

bool VulkanRenderer3D::CreateBuffer(Buffer& buffer, VkDeviceSize size,
                                    VkBufferUsageFlags usage)
{
    return Vulkan::CreateHostBuffer(Context, buffer, size, usage);
}

bool VulkanRenderer3D::CreateImage(u32 width, u32 height, VkFormat format,
                                   VkImageUsageFlags usage, VkImage& image,
                                   VkDeviceMemory& memory, VkImageView& view,
                                   VkImageViewType viewType, u32 layers,u32 mipLevels,
                                   VulkanTextureImagePool::Slice* slice)
{
    VkImageCreateInfo imageInfo = {};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = format;
    imageInfo.extent = {width, height, 1};
    imageInfo.mipLevels = mipLevels;
    imageInfo.arrayLayers = layers;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = usage;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkResult result = vkCreateImage(Context.GetDevice(), &imageInfo, nullptr, &image);
    if (result != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: failed to create image: %s (%d)\n",
            Vulkan::ResultName(result), result);
        return false;
    }

    if (slice)
    {
        if (!TextureMemory->Images.Allocate(Context, image, memory, *slice)) return false;
    }
    else
    {
        VkMemoryRequirements requirements = {};
        vkGetImageMemoryRequirements(Context.GetDevice(), image, &requirements);
        u32 memoryType = 0;
        if (!Context.FindMemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                    memoryType))
        {
            Log(LogLevel::Error, "Vulkan: no device-local memory for image\n");
            return false;
        }
        VkMemoryAllocateInfo allocation = {};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = memoryType;
        result = vkAllocateMemory(Context.GetDevice(), &allocation, nullptr, &memory);
        if (result != VK_SUCCESS)
        {
            Log(LogLevel::Error, "Vulkan: failed to allocate image memory: %s (%d)\n",
                Vulkan::ResultName(result), result);
            return false;
        }
    }
    result = vkBindImageMemory(Context.GetDevice(), image, memory, slice ? slice->Offset : 0);
    if (result != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: failed to bind image memory: %s (%d)\n",
            Vulkan::ResultName(result), result);
        return false;
    }

    VkImageViewCreateInfo viewInfo = {};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = image;
    viewInfo.viewType = viewType;
    viewInfo.format = format;
    viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    viewInfo.subresourceRange.levelCount = mipLevels;
    viewInfo.subresourceRange.layerCount = layers;
    result = vkCreateImageView(Context.GetDevice(), &viewInfo, nullptr, &view);
    if (result != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: failed to create image view: %s (%d)\n",
            Vulkan::ResultName(result), result);
        return false;
    }
    return true;
}

bool VulkanRenderer3D::CreateComputeResources()
{
    constexpr VkBufferUsageFlags storageUsage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    // The optional vec4 table follows the entire fixed-size polygon array.
    static_assert(sizeof(RenderPolygons) == 2048 * sizeof(RenderPolygon) && sizeof(RenderPolygons) % 16 == 0);
    const VkDeviceSize polygonSize = sizeof(RenderPolygons) +
        (SSAO ? RenderPolygons.size() * sizeof(SSAODepthPlane) : 0);
    constexpr VkDeviceSize ySpanSize = MaxYSpanSetups * sizeof(SpanSetupY);
    const VkDeviceSize tileSize = VkDeviceSize(sizeof(u32)) * Layout.TileSize * Layout.TileSize * Layout.MaxWorkTiles();
    // Two DS layers each of color, depth and attributes, plus optional LCD depth.
    const VkDeviceSize resultSize = VkDeviceSize(sizeof(u32)) * (SSAO ? 7 : 6) * Layout.Width * Layout.Height;
    const VkDeviceSize binSize = sizeof(RasterBinResultHeader) +
        Layout.TilesPerLine() * Layout.TileLines() * (CoarseBinStride + BinStride * 2) * 4;
    const VkDeviceSize workSize = Layout.MaxWorkTiles() * 2 * 4 * 2;
    constexpr VkDeviceSize metaSize = sizeof(MetaUniform);
    constexpr VkDeviceSize clearUploadSize = 2 * 256 * 256 * sizeof(u32);
    constexpr VkDeviceSize textureUploadSize = 1024 * 1024 * sizeof(u32);

    const auto createScratch = [&](Buffer& buffer, VkDeviceSize size, VkBufferUsageFlags usage)
    {
        // These buffers are produced and consumed entirely by compute.
        const VkBufferUsageFlags initialize = RasterScale == 1 ? VK_BUFFER_USAGE_TRANSFER_DST_BIT : 0;
        return Vulkan::CreateDeviceBuffer(Context, buffer, size, usage | initialize);
    };

    const u32 initialCapacity = std::min(InitialSpanCapacity * RasterScale, MaxSpanCapacity);
    YSpanIndices.resize(initialCapacity);
    if (!initialCapacity ||
        !AllocateSpanBuffers(initialCapacity, XSpanBuffer, SetupIndicesBuffer, SetupIndicesView) ||
        !CreateBuffer(PolygonBuffer, polygonSize, storageUsage) ||
        !CreateBuffer(YSpanBuffer, ySpanSize, storageUsage) ||
        !createScratch(ColorTileBuffer, tileSize, storageUsage) ||
        !createScratch(DepthTileBuffer, tileSize, storageUsage) ||
        !createScratch(AttrTileBuffer, tileSize, storageUsage) ||
        !createScratch(ResultBuffer, resultSize, storageUsage) ||
        !createScratch(BinResultBuffer, binSize,
                       storageUsage | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT) ||
        !createScratch(WorkBuffer, workSize, storageUsage) ||
        !CreateBuffer(MetaBuffer, metaSize, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) ||
        !CreateBuffer(ClearUploadBuffer, clearUploadSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT) ||
        (RasterScale == 1 && !CreateBuffer(TextureUploadBuffer, textureUploadSize,
                                         VK_BUFFER_USAGE_TRANSFER_SRC_BIT)))
        return false;

    if (CaptureTextureSampling &&
        !CreateBuffer(CaptureTexturePages, sizeof(CaptureTextures.Pages), storageUsage))
        return false;

    VkResult result;
    for (u32 i = 0; i < 2; i++)
    {
        if (!CreateImage(256, 256, VK_FORMAT_R32_UINT,
                         VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         ClearImages[i], ClearImageMemory[i], ClearImageViews[i]))
            return false;
    }
    if (!CreateImage(1, 1, VK_FORMAT_R8G8B8A8_UINT,
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     DummyIntegerImage, DummyIntegerMemory, DummyIntegerView,
                     VK_IMAGE_VIEW_TYPE_2D_ARRAY))
        return false;

    VkSamplerCreateInfo samplerInfo = {};
    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter = VK_FILTER_NEAREST;
    samplerInfo.minFilter = VK_FILTER_NEAREST;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    samplerInfo.maxLod = 0.0f;
    result = vkCreateSampler(Context.GetDevice(), &samplerInfo, nullptr, &ClearSampler);
    if (result != VK_SUCCESS)
        return false;
    constexpr VkSamplerAddressMode addressModes[] = {
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        VK_SAMPLER_ADDRESS_MODE_REPEAT,
        VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
    };
    for (u32 y = 0; y < 3; y++)
    {
        for (u32 x = 0; x < 3; x++)
        {
            samplerInfo.addressModeU = addressModes[x];
            samplerInfo.addressModeV = addressModes[y];
            samplerInfo.minFilter=samplerInfo.magFilter=VK_FILTER_NEAREST;
            samplerInfo.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;samplerInfo.maxLod=0.0f;
            // Clear and nearest samplers (including capture textures) must stay exact.
            samplerInfo.anisotropyEnable = VK_FALSE;
            samplerInfo.maxAnisotropy = 1.0f;
            if(FilteredTextures()&&vkCreateSampler(Context.GetDevice(),&samplerInfo,nullptr,&NearestTextureSamplers[x+y*3])!=VK_SUCCESS)
                return false;
            if(FilteredTextures())
            {
                samplerInfo.minFilter=samplerInfo.magFilter=VK_FILTER_LINEAR;
                samplerInfo.mipmapMode=VK_SAMPLER_MIPMAP_MODE_LINEAR;samplerInfo.maxLod=VK_LOD_CLAMP_NONE;
                if (TextureFilter.Implementation != TextureAF::Mode::Manual)
                    samplerInfo.maxAnisotropy = std::min(float(TextureFilter.MaxAnisotropy()), Context.MaxSamplerAnisotropy());
                samplerInfo.anisotropyEnable = samplerInfo.maxAnisotropy > 1.0f;
                if (Context.GPUProfiling && !x && !y)
                    Log(LogLevel::Info, "Vulkan: trilinear texture sampling, anisotropy %.1fx (requested %dx)\n",
                        samplerInfo.maxAnisotropy, TextureFilter.MaxAnisotropy());
            }
            result = vkCreateSampler(Context.GetDevice(), &samplerInfo, nullptr,
                                     &TextureSamplers[x + y * 3]);
            if (result != VK_SUCCESS)
                return false;
        }
    }

    std::array<VkDescriptorPoolSize, 5> poolSizes = {{
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 16 + (CaptureTextureSampling ? 2 * MaxVariants : 0)},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
        {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, MaxVariants + 2},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, OutputCount()},
    }};
    VkDescriptorPoolCreateInfo poolInfo = {};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = 6 + MaxVariants;
    poolInfo.poolSizeCount = poolSizes.size();
    poolInfo.pPoolSizes = poolSizes.data();
    result = vkCreateDescriptorPool(Context.GetDevice(), &poolInfo, nullptr, &DescriptorPool);
    if (result != VK_SUCCESS)
        return false;

    std::array<VkDescriptorSetLayout, 6> layouts = {
        BufferSetLayout, BufferSetLayout, UniformSetLayout, SpanImageSetLayout,
        ClearTextureSetLayout, OutputImageSetLayout};
    std::array<VkDescriptorSet, 6> sets = {};
    VkDescriptorSetAllocateInfo setInfo = {};
    setInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    setInfo.descriptorPool = DescriptorPool;
    setInfo.descriptorSetCount = layouts.size();
    setInfo.pSetLayouts = layouts.data();
    result = vkAllocateDescriptorSets(Context.GetDevice(), &setInfo, sets.data());
    if (result != VK_SUCCESS)
        return false;
    SpanBufferSet = sets[0];
    RasterBufferSet = sets[1];
    UniformSet = sets[2];
    SpanImageSet = sets[3];
    ClearTextureSet = sets[4];
    OutputImageSet = sets[5];

    std::array<VkDescriptorSetLayout, MaxVariants> textureLayouts;
    textureLayouts.fill(TextureSetLayout);
    setInfo.descriptorSetCount = textureLayouts.size();
    setInfo.pSetLayouts = textureLayouts.data();
    result = vkAllocateDescriptorSets(Context.GetDevice(), &setInfo,
                                      RasterTextureSets.data());
    if (result != VK_SUCCESS)
        return false;

    const std::array<Buffer*, 8> spanBuffers = {&PolygonBuffer, &XSpanBuffer, &YSpanBuffer,
        &DepthTileBuffer, &AttrTileBuffer, &ResultBuffer, &BinResultBuffer, &WorkBuffer};
    const std::array<Buffer*, 8> rasterBuffers = {&PolygonBuffer, &XSpanBuffer,
        &ColorTileBuffer, &DepthTileBuffer, &AttrTileBuffer, &ResultBuffer,
        &BinResultBuffer, &WorkBuffer};
    std::array<VkDescriptorBufferInfo, 16> bufferInfos = {};
    std::array<VkWriteDescriptorSet, 20 + std::tuple_size_v<decltype(Outputs)>> writes = {};
    u32 writeCount = 0;
    for (u32 set = 0; set < 2; set++)
    {
        const auto& buffers = set == 0 ? spanBuffers : rasterBuffers;
        for (u32 binding = 0; binding < buffers.size(); binding++)
        {
            const u32 index = set * 8 + binding;
            bufferInfos[index] = {buffers[binding]->Handle, 0, buffers[binding]->Size};
            writes[writeCount].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[writeCount].dstSet = set == 0 ? SpanBufferSet : RasterBufferSet;
            writes[writeCount].dstBinding = binding;
            writes[writeCount].descriptorCount = 1;
            writes[writeCount].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[writeCount].pBufferInfo = &bufferInfos[index];
            writeCount++;
        }
    }
    VkDescriptorBufferInfo uniformInfo = {MetaBuffer.Handle, 0, MetaBuffer.Size};
    writes[writeCount] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    writes[writeCount].dstSet = UniformSet;
    writes[writeCount].descriptorCount = 1;
    writes[writeCount].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    writes[writeCount].pBufferInfo = &uniformInfo;
    writeCount++;
    writes[writeCount] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    writes[writeCount].dstSet = SpanImageSet;
    writes[writeCount].descriptorCount = 1;
    writes[writeCount].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
    writes[writeCount].pTexelBufferView = &SetupIndicesView;
    writeCount++;
    std::array<VkDescriptorImageInfo, 2> clearInfos = {};
    for (u32 i = 0; i < clearInfos.size(); i++)
    {
        clearInfos[i].sampler = ClearSampler;
        clearInfos[i].imageView = ClearImageViews[i];
        clearInfos[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        writes[writeCount] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[writeCount].dstSet = ClearTextureSet;
        writes[writeCount].dstBinding = i;
        writes[writeCount].descriptorCount = 1;
        writes[writeCount].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[writeCount].pImageInfo = &clearInfos[i];
        writeCount++;
    }
    std::array<VkDescriptorImageInfo, std::tuple_size_v<decltype(Outputs)>> infos{};
    for (u32 i = 0; i < OutputCount(); ++i)
    {
        infos[i] = {VK_NULL_HANDLE, Outputs[i].View, VK_IMAGE_LAYOUT_GENERAL};
        writes[writeCount++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, OutputImageSet, i, 0, 1,
            VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &infos[i], nullptr, nullptr};
    }
    vkUpdateDescriptorSets(Context.GetDevice(), writeCount, writes.data(), 0, nullptr);
    return true;
}

void VulkanRenderer3D::RecordScratchInitialization()
{
    if (!ScratchNeedsClear && !XSpansNeedClear)
        return;

    // Preserve the initial zeros formerly supplied by mapped allocations,
    // including when the generated span buffer grows.
    if (ScratchNeedsClear)
        for (const Buffer* buffer : {&ColorTileBuffer, &DepthTileBuffer, &AttrTileBuffer,
                                      &ResultBuffer, &BinResultBuffer, &WorkBuffer})
            vkCmdFillBuffer(CommandBuffer, buffer->Handle, 0, buffer->Size, 0);
    if (XSpansNeedClear)
        vkCmdFillBuffer(CommandBuffer, XSpanBuffer.Handle, 0, XSpanBuffer.Size, 0);
    const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT};
    vkCmdPipelineBarrier(CommandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
        0, 1, &ready, 0, nullptr, 0, nullptr);
}

bool VulkanRenderer3D::AllocateSpanBuffers(u32 capacity, Buffer& xSpans, Buffer& indices, VkBufferView& view)
{
    const auto xSpanBytes = VkDeviceSize(capacity) * sizeof(SpanSetupX);
    constexpr auto storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    const VkBufferUsageFlags initialize = RasterScale == 1 ? VK_BUFFER_USAGE_TRANSFER_DST_BIT : 0;
    const bool xSpansCreated = Vulkan::CreateDeviceBuffer(Context, xSpans, xSpanBytes, storage | initialize);
    if (!xSpansCreated ||
        !CreateBuffer(indices, VkDeviceSize(capacity) * sizeof(SetupIndices), VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT))
        return false;

    VkBufferViewCreateInfo info {};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO;
    info.buffer = indices.Handle;
    info.format = VK_FORMAT_R16G16B16A16_UINT;
    info.range = indices.Size;
    const bool ready = vkCreateBufferView(Context.GetDevice(), &info, nullptr, &view) == VK_SUCCESS;
    if (ready && RasterScale == 1)
        XSpansNeedClear = true;
    return ready;
}

bool VulkanRenderer3D::EnsureSpanBuffers(u32 count)
{
    const u32 capacity = SetupIndicesBuffer.Size / sizeof(SetupIndices);
    if (count <= capacity)
        return true;

    Buffer xSpans;
    Buffer indices;
    VkBufferView view = VK_NULL_HANDLE;
    const u32 requested = std::min(MaxSpanCapacity, std::max(count, capacity * 2));
    const bool ready = AllocateSpanBuffers(requested, xSpans, indices, view);
    if (ready)
    {
        std::swap(xSpans, XSpanBuffer);
        std::swap(indices, SetupIndicesBuffer);
        std::swap(view, SetupIndicesView);
        const VkDescriptorBufferInfo xSpanInfo {XSpanBuffer.Handle, 0, XSpanBuffer.Size};
        const VkWriteDescriptorSet writes[] = {
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, SpanBufferSet, 1, 0, 1,
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &xSpanInfo, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, RasterBufferSet, 1, 0, 1,
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &xSpanInfo, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, SpanImageSet, 0, 0, 1,
                VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, nullptr, nullptr, &SetupIndicesView},
        };
        vkUpdateDescriptorSets(Context.GetDevice(), 3, writes, 0, nullptr);
    }
    if (view)
        vkDestroyBufferView(Context.GetDevice(), view, nullptr);
    DestroyBuffer(indices);
    DestroyBuffer(xSpans);
    return ready;
}

bool VulkanRenderer3D::CreateColorImage()
{
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                              VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    for (u32 i = 0; i < OutputCount(); ++i)
    {
        auto& output = Outputs[i];
        const bool crop = i % OutputsPerSet() != 0;
        if (!CreateImage(crop ? NativeWidth * RasterScale : Layout.Width,
                         crop ? NativeHeight * RasterScale : Layout.Height, VK_FORMAT_R32_UINT, usage,
                         output.Image, output.Memory, output.View))
            return false;
    }
    return true;
}

bool VulkanRenderer3D::CreateReadbackBuffer()
{
    return Vulkan::CreateHostBuffer(Context, Readback, VkDeviceSize(NativeWidth*RasterScale) * NativeHeight*RasterScale * sizeof(u32),
                                    VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
}

void VulkanRenderer3D::Reset()
{
    CaptureTextures = {};
    FrameValid = false;
    LastRasterTexturesValid = false;
    ReadbackReady = false;
    if (ScaledRaster)
        ScaledRaster->Reset();
    if (NativeLighting)
        NativeLighting->Reset();
    if ((SubmissionPending || TextureUploadPending || (ScaledRaster && ScaledRaster->SubmissionPending)) &&
        vkDeviceWaitIdle(Context.GetDevice()) != VK_SUCCESS)
        return;
    SubmissionPending = false;
    TextureUploadPending = false;TextureUploadImages.clear();
    if (ScaledRaster)
        ScaledRaster->SubmissionPending = false;
    ResetTextureCache();
}

bool VulkanRenderer3D::CaptureTexturesSupported(const Vulkan::Context& context)
{
    VkPhysicalDeviceProperties properties {};
    vkGetPhysicalDeviceProperties(context.GetPhysicalDevice(), &properties);
    return properties.limits.maxPerStageDescriptorStorageBuffers >= 10 &&
        properties.limits.maxDescriptorSetStorageBuffers >= 10 &&
        properties.limits.maxPerStageResources >= 12;
}

void VulkanRenderer3D::SetRenderSettings(int scale, bool captureTextures, bool scaleTextures,RendererSettings::GLScaleAlgorithm textureAlgorithm,RendererSettings::TextureAlpha textureAlpha,bool smart2DFiltering,bool spriteUVInset,const RendererSettings::TextureFilterSettings& filter,const RendererSettings::TextureScalingSettings& sourcePolicy,
                                          bool hiresCoordinates, bool highPrecisionTexcoords, float ssaoStrength,
                                          bool native3DForLCD)
{
    HiresCoordinates = hiresCoordinates;
    HighPrecisionTexcoords = highPrecisionTexcoords;
    NativeReuseValid = false;
    scale = std::clamp(scale, 1, RendererSettings::MaxVulkanRasterScale);
    captureTextures = captureTextures && (scale > 1||filter.Filtered()) && CaptureTexturesSupported(Context);
    scaleTextures = scaleTextures && scale > 1;
    if(!VulkanNativeReconstruction::SupportsArtwork(textureAlgorithm))textureAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    RequestedTextureAlgorithm=textureAlgorithm;
    RequestedTextureAlpha=textureAlpha;
    RequestedSmart2DFiltering=smart2DFiltering;
    auto requestedFilter=filter;
    if(requestedFilter.Filtered())
    {
        VkFormatProperties support;vkGetPhysicalDeviceFormatProperties(Context.GetPhysicalDevice(),VK_FORMAT_R8G8B8A8_UNORM,&support);
        const auto required=VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT|VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT;
        if((support.optimalTilingFeatures&required)!=required)
        {requestedFilter.Anisotropy=1;Log(LogLevel::Warn,"Vulkan: filtered texture mip format unavailable; retaining nearest texture fallback\n");}
    }
    // Keep the caller's preference unchanged. ScaledRaster gets the effective
    // implementation so that sampler and shader decisions always agree.
    requestedFilter.Implementation = Vulkan::SelectAF(Context, requestedFilter) ?
        TextureAF::Mode::Manual : TextureAF::Mode::Hardware;
    const bool rasterPolicyChanged=RequestedSpriteUVInset!=spriteUVInset||
        TextureFilter.Implementation != requestedFilter.Implementation ||
        TextureFilter.Anisotropy != requestedFilter.Anisotropy;
    TextureFilter=requestedFilter;
    const bool frequentChange=sourcePolicy.FrequentChangePolicy;
    if(FrequentChangePolicy!=frequentChange)ResetChangePolicy=true;
    FrequentChangePolicy=frequentChange;
    NativeMipFloor=sourcePolicy.NativeMipFloor;
    QualityAlphaHandling=sourcePolicy.QualityAlphaHandling;
    LegacyAlphaHandling=sourcePolicy.LegacyAlphaHandling;
    SourceMipScaling=TextureSourceMipScalingEnabled(sourcePolicy.SourceMips, TextureFilter.Filtered(),
        scaleTextures ? std::min(scale,RendererSettings::MaxVulkanTextureScale) : 1);
    EdgeExtendUnusedMargins=sourcePolicy.EdgeExtendUnusedMargins;
    ReconstructCompatible3D=sourcePolicy.ReconstructCompatible3D;
    ReconstructionEdgeContext=sourcePolicy.ReconstructCompatible3DEdgeContext;
    ReconstructionFractionalAlpha=sourcePolicy.ReconstructCompatible3DFractionalAlpha;
    RequestedSpriteUVInset=spriteUVInset;
    // An unfiltered 1x LCD can use the native final pass's second output.
    // A forced native LCD can still need a separate enhanced capture raster.
    const bool shadeNative = native3DForLCD || (scale == 1 && !TextureFilter.Filtered());
    if (shadeNative && ssaoStrength > 0.0f)
    {
        if (!NativeLighting)
        {
            auto lcd = std::make_unique<VulkanRenderer3D>(GPU3D, Context, CacheLimits);
            lcd->SSAO = true;
            if (lcd->Init())
            {
                NativeLighting = std::move(lcd);
                Log(LogLevel::Info, "Vulkan: enabling display-only SSAO at 1x\n");
            }
            else Log(LogLevel::Warn, "Vulkan: native SSAO unavailable, retaining unshaded output\n");
        }
        if (NativeLighting)
        {
            NativeLighting->SSAOStrength = ssaoStrength;
            NativeLighting->SetForceDSAntiAliasing(ForceDSAntiAliasing);
        }
    }
    else if (NativeLighting)
        NativeLighting->SSAOStrength = 0.0f;
    const bool ssao = ssaoStrength > 0.0f && !shadeNative;
    const bool nativeOnly = scale == 1 && !TextureFilter.Filtered();
    const bool reuseRaster = scale == RequestedScale && captureTextures == RequestedCaptureTextures &&
                             (!ScaledRaster || ScaledRaster->SSAO == ssao) &&
                             !rasterPolicyChanged && (ScaledRaster || nativeOnly);
    // Changing only artwork settings or using native 3D skips CreatePipelines.
    // Hybrid can still need enhanced 2D artwork in either case.
    if ((nativeOnly || reuseRaster) && (!ScaledRaster || ScaledRaster->WarmupArtwork != WarmupArtwork))
    {
        for (const auto& key : WarmupArtwork) Context.GetArtworkPipeline(key);
        if (ScaledRaster) ScaledRaster->WarmupArtwork = WarmupArtwork;
    }
    if (reuseRaster)
    {
        // These settings share the existing raster pipelines and allocations.
        if (ScaledRaster) {
            ScaledRaster->HiresCoordinates = HiresCoordinates;
            ScaledRaster->HighPrecisionTexcoords = HighPrecisionTexcoords;
            ScaledRaster->SSAOStrength = ssaoStrength;
        }
        RequestedTextureScaling = scaleTextures;
        if(ScaledRaster){ScaledRaster->RequestedTextureScaling=scaleTextures;ScaledRaster->RequestedTextureAlgorithm=textureAlgorithm;ScaledRaster->RequestedTextureAlpha=textureAlpha;ScaledRaster->RequestedSmart2DFiltering=smart2DFiltering;}
        if(ScaledRaster){ScaledRaster->TextureFilter=TextureFilter;ScaledRaster->NativeMipFloor=NativeMipFloor;ScaledRaster->QualityAlphaHandling=QualityAlphaHandling;}
        if(ScaledRaster)ScaledRaster->SourceMipScaling=SourceMipScaling;
        if(ScaledRaster)ScaledRaster->LegacyAlphaHandling=LegacyAlphaHandling;
        if(ScaledRaster)ScaledRaster->EdgeExtendUnusedMargins=EdgeExtendUnusedMargins;
        if(ScaledRaster){ScaledRaster->ReconstructCompatible3D=ReconstructCompatible3D;
            ScaledRaster->ReconstructionEdgeContext=ReconstructionEdgeContext;ScaledRaster->ReconstructionFractionalAlpha=ReconstructionFractionalAlpha;}
        return;
    }
    RequestedScale = scale;
    RequestedCaptureTextures = captureTextures;
    RequestedTextureScaling = scaleTextures;
    if (nativeOnly)
    {
        ScaledRaster.reset();
        return;
    }

    auto raster = std::unique_ptr<VulkanRenderer3D>(new VulkanRenderer3D(GPU3D, Context, scale, captureTextures, CacheLimits,true));
    // Even at 1x, this separate presentation producer must not replace the
    // native/guest raster or eagerly read its final image back to the CPU.
    raster->NativePresentationEnabled=true;
    raster->SSAO = ssao;
    raster->SSAOStrength = ssaoStrength;
    if (ssao) Log(LogLevel::Info, "Vulkan: enabling display-only SSAO at %dx\n", scale);
    raster->ForceDSAntiAliasing=ForceDSAntiAliasing;
    raster->HiresCoordinates = HiresCoordinates;
    raster->HighPrecisionTexcoords = HighPrecisionTexcoords;
    raster->RequestedTextureScaling = scaleTextures;
    raster->RequestedTextureAlgorithm=textureAlgorithm;
    raster->RequestedTextureAlpha=textureAlpha;
    raster->RequestedSmart2DFiltering=smart2DFiltering;
    raster->RequestedSpriteUVInset=spriteUVInset;
    raster->TextureFilter=TextureFilter;
    raster->NativeMipFloor=NativeMipFloor;
    raster->QualityAlphaHandling=QualityAlphaHandling;
    raster->LegacyAlphaHandling=LegacyAlphaHandling;
    raster->SourceMipScaling=SourceMipScaling;
    raster->EdgeExtendUnusedMargins=EdgeExtendUnusedMargins;
    raster->ReconstructCompatible3D=ReconstructCompatible3D;
    raster->ReconstructionEdgeContext=ReconstructionEdgeContext;raster->ReconstructionFractionalAlpha=ReconstructionFractionalAlpha;
    raster->WarmupCutsceneMode = WarmupCutsceneMode;
    raster->WarmupFinalArtCNN = WarmupFinalArtCNN;
    raster->WarmupCuNNyScreen = WarmupCuNNyScreen;
    raster->WarmupCuNNyLayers = WarmupCuNNyLayers;
    raster->WarmupArtworkArtCNN = WarmupArtworkArtCNN;
    raster->WarmupArtworkScale = WarmupArtworkScale;
    raster->WarmupArtwork = WarmupArtwork;
    if (!raster->Init())
    {
        ScaledRaster.reset();
        Log(LogLevel::Error, "Vulkan: could not create %dx presentation raster resources; retaining native output\n", scale);
        return;
    }
    ScaledRaster = std::move(raster);
    Log(LogLevel::Info, "Vulkan: %dx 3D raster enabled (%dx%d)\n", scale, Layout.Width * scale, Layout.Height * scale);
}

std::optional<VulkanRenderer3D::RasterImage> VulkanRenderer3D::GetScaledRasterImage(bool forCapture) const
{
    if (!ScaledRaster || !ScaledRaster->FrameValid || GPU3D.AbortFrame)
        return {};
    const auto& raster = *ScaledRaster;
    const auto& output = raster.Outputs[raster.OutputIndex(true, forCapture)];
    return RasterImage {output.Image, output.View,
                        {NativeWidth*u32(raster.RasterScale),NativeHeight*u32(raster.RasterScale)},raster.RasterRevision};
}

std::optional<VulkanRenderer3D::RasterImage> VulkanRenderer3D::GetNativePresentationRaster(bool forCapture) const
{
    const auto& raster = NativeRaster();
    if (!raster.FrameValid || raster.ColorLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        return {};
    // Consumers submit on the same queue, after the raster's shader-read barrier.
    const auto& output = raster.Outputs[raster.OutputIndex(true, forCapture)];
    return RasterImage {output.Image, output.View,
        {NativeWidth*u32(raster.RasterScale),NativeHeight*u32(raster.RasterScale)},raster.RasterRevision};
}

std::optional<VulkanRenderer3D::ExpandedRasterImage> VulkanRenderer3D::GetExpandedRasterImage(bool native, bool forCapture) const
{
    const auto& raster = !native && ScaledRaster ? *ScaledRaster : NativeRaster();
    if(!raster.Expanded()||!raster.FrameValid||raster.ColorLayout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)return {};
    const u32 scale=raster.RasterScale;
    const auto& output = raster.Outputs[raster.OutputIndex(false, forCapture)];
    return ExpandedRasterImage{{output.Image, output.View,{u32(raster.Layout.Width),u32(raster.Layout.Height)},raster.RasterRevision},
        {raster.ViewExtent.width*scale,raster.ViewExtent.height*scale},
        {{s32((raster.ViewExtent.width-NativeWidth)*scale/2),s32((raster.ViewExtent.height-NativeHeight)*scale/2)},
         {NativeWidth*scale,NativeHeight*scale}}};
}

bool VulkanRenderer3D::EnsureReadback()
{
    if (!FrameValid)
        return false;
    // ReadbackReady describes a recorded copy. Its submission can still be in
    // flight when native and enhanced rasters are queued together.
    if (!WaitForSubmission())
        return false;
    if (ReadbackReady)
        return true;
    if (!Readback.Mapped && !CreateReadbackBuffer())
    {
        DestroyBuffer(Readback);
        return false;
    }
    if (!BeginCommands())
        return false;
    RecordColorBarrier(ColorLayout, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_ACCESS_TRANSFER_READ_BIT);
    RecordColorReadback();
    RecordColorBarrier(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_ACCESS_TRANSFER_READ_BIT, ColorLayout,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    ReadbackReady = SubmitCommands();
    return ReadbackReady;
}

const u32* VulkanRenderer3D::ReadNativeRaster()
{
    auto& raster = NativeRaster();
    return raster.EnsureReadback() ? static_cast<const u32*>(raster.Readback.Mapped) : nullptr;
}

bool VulkanRenderer3D::ReadRasterRGBA(int& width, int& height, std::vector<u32>& rgba)
{
    auto& raster = ScaledRaster ? *ScaledRaster : NativeRaster();
    if (GPU3D.AbortFrame || !raster.EnsureReadback())
        return false;

    width = NativeWidth*raster.RasterScale;
    height = NativeHeight*raster.RasterScale;
    rgba.resize(size_t(width) * height);
    const auto* pixels = static_cast<const u32*>(raster.Readback.Mapped);
    const auto rgb8 = [](u32 c) { return (((c & 63) * 255 + 31) / 63) ^ ((c >> 6) & 3); };
    for (size_t i = 0; i < rgba.size(); ++i)
    {
        const u32 c = pixels[i];
        const u32 alpha = (((c >> 24) & 31) * 255 + 15) / 31;
        rgba[i] = rgb8(c) | (rgb8(c >> 8) << 8) | (rgb8(c >> 16) << 16) | (alpha << 24);
    }
    return true;
}

bool VulkanRenderer3D::ReadExpandedRasterRGBA(int& width,int& height,std::vector<u32>& rgba)
{
    auto& raster=ScaledRaster?*ScaledRaster:NativeRaster();
    if(!raster.Expanded()||!raster.FrameValid||!raster.WaitForSubmission())return false;
    Vulkan::Buffer host;
    if(!Vulkan::CreateHostBuffer(Context,host,VkDeviceSize(raster.Layout.Width)*raster.Layout.Height*sizeof(u32),
        VK_BUFFER_USAGE_TRANSFER_DST_BIT,VK_MEMORY_PROPERTY_HOST_CACHED_BIT))return false;
    bool ok=raster.BeginCommands();
    if(ok)
    {
        raster.RecordColorBarrier(raster.ColorLayout,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_READ_BIT,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_READ_BIT);
        VkBufferImageCopy copy{};copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        copy.imageExtent={u32(raster.Layout.Width),u32(raster.Layout.Height),1};
        vkCmdCopyImageToBuffer(raster.CommandBuffer,raster.Outputs[0].Image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,host.Handle,1,&copy);
        const VkMemoryBarrier visible{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(raster.CommandBuffer,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&visible,0,nullptr,0,nullptr);
        raster.RecordColorBarrier(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_READ_BIT,
            raster.ColorLayout,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT);
        ok=raster.SubmitCommands();
    }
    if(ok)
    {
        width=raster.ViewExtent.width*raster.RasterScale;height=raster.ViewExtent.height*raster.RasterScale;
        const auto* pixels=static_cast<const u32*>(host.Mapped);rgba.resize(size_t(width)*height);
        for(int y=0;y<height;++y)for(int x=0;x<width;++x)
        {
            const u32 color=pixels[y*raster.Layout.Width+x];
            u32 value=(((color>>24)&31)*255u+15u)/31u<<24;
            for(u32 shift=0;shift<24;shift+=8)value|=((((color>>shift)&63)*255u+31u)/63u)<<shift;
            rgba[y*width+x]=value;
        }
    }
    Vulkan::DestroyBuffer(Context.GetDevice(),host);
    return ok;
}

bool VulkanRenderer3D::Variant::operator==(const Variant& other) const noexcept
{
    return TexParam == other.TexParam && TexPalette == other.TexPalette && ArtworkSheet == other.ArtworkSheet &&
           Reconstructed==other.Reconstructed&&(!Reconstructed||Texture==other.Texture)&&
           BlendMode == other.BlendMode && ClampWrapMask == other.ClampWrapMask &&
           UsesTexture == other.UsesTexture && Native2D == other.Native2D && ForceNearest==other.ForceNearest&&
           SamplingBounds.Valid==other.SamplingBounds.Valid&&(!SamplingBounds.Valid||SamplingBounds==other.SamplingBounds);
}

void VulkanRenderer3D::SetupAttrs(SpanSetupY* span, Polygon* polygon, int from, int to,const TextureSamplingBounds& bounds,
                                  const std::array<s32, 2>& uvOffset)
{
    span->Z0 = polygon->FinalZ[from];
    span->W0 = polygon->FinalW[from];
    span->Z1 = polygon->FinalZ[to];
    span->W1 = polygon->FinalW[to];
    span->ColorR0 = polygon->Vertices[from]->FinalColor[0];
    span->ColorG0 = polygon->Vertices[from]->FinalColor[1];
    span->ColorB0 = polygon->Vertices[from]->FinalColor[2];
    span->ColorR1 = polygon->Vertices[to]->FinalColor[0];
    span->ColorG1 = polygon->Vertices[to]->FinalColor[1];
    span->ColorB1 = polygon->Vertices[to]->FinalColor[2];
    const bool remap=TextureBoundsRemapCoordinates(bounds);
    span->TexcoordU0 = remap?AdjustTextureCoord(polygon->Vertices[from]->TexCoords[0],bounds.X0,bounds.X1):(polygon->Vertices[from]->TexCoords[0]+uvOffset[0]);
    span->TexcoordV0 = remap?AdjustTextureCoord(polygon->Vertices[from]->TexCoords[1],bounds.Y0,bounds.Y1):(polygon->Vertices[from]->TexCoords[1]+uvOffset[1]);
    span->TexcoordU1 = remap?AdjustTextureCoord(polygon->Vertices[to]->TexCoords[0],bounds.X0,bounds.X1):(polygon->Vertices[to]->TexCoords[0]+uvOffset[0]);
    span->TexcoordV1 = remap?AdjustTextureCoord(polygon->Vertices[to]->TexCoords[1],bounds.Y0,bounds.Y1):(polygon->Vertices[to]->TexCoords[1]+uvOffset[1]);
}

void VulkanRenderer3D::SetupYSpanDummy(RenderPolygon* renderPolygon, SpanSetupY* span,
                                       Polygon* polygon, int vertex, int side,
                                       s32 positions[10][2],const TextureSamplingBounds& bounds,
                                       const std::array<s32, 2>& uvOffset)
{
    s32 x0 = positions[vertex][0];
    if (side)
    {
        span->DxInitial = -0x40000;
        x0--;
    }
    else
    {
        span->DxInitial = 0;
    }
    span->X0 = span->X1 = x0;
    span->XMin = span->XMax = x0;
    span->Y0 = span->Y1 = positions[vertex][1];
    if (span->XMin < renderPolygon->XMin)
    {
        renderPolygon->XMin = span->XMin;
        renderPolygon->XMinY = span->Y0;
    }
    if (span->XMax > renderPolygon->XMax)
    {
        renderPolygon->XMax = span->XMax;
        renderPolygon->XMaxY = span->Y0;
    }
    span->Increment = 0;
    span->I0 = span->I1 = span->IRecip = 0;
    span->Linear = true;
    span->XCovIncr = 0;
    span->IsDummy = true;
    SetupAttrs(span, polygon, vertex, vertex, bounds, uvOffset);
}

void VulkanRenderer3D::SetupYSpan(RenderPolygon* renderPolygon, SpanSetupY* span,
                                  Polygon* polygon, int from, int to, int side,
                                  s32 positions[10][2],const TextureSamplingBounds& bounds,
                                  const std::array<s32, 2>& uvOffset)
{
    span->X0 = positions[from][0];
    span->X1 = positions[to][0];
    span->Y0 = positions[from][1];
    span->Y1 = positions[to][1];
    SetupAttrs(span, polygon, from, to, bounds, uvOffset);

    s32 minXY;
    s32 maxXY;
    bool negative = false;
    if (span->X1 > span->X0)
    {
        span->XMin = span->X0;
        span->XMax = span->X1 - 1;
        minXY = span->Y0;
        maxXY = span->Y1;
    }
    else if (span->X1 < span->X0)
    {
        span->XMin = span->X1;
        span->XMax = span->X0 - 1;
        negative = true;
        minXY = span->Y1;
        maxXY = span->Y0;
    }
    else
    {
        span->XMin = span->X0;
        if (side) span->XMin--;
        span->XMax = span->XMin;
        minXY = span->Y0;
        maxXY = span->Y0;
    }
    if (span->XMin < renderPolygon->XMin)
    {
        renderPolygon->XMin = span->XMin;
        renderPolygon->XMinY = minXY;
    }
    if (span->XMax > renderPolygon->XMax)
    {
        renderPolygon->XMax = span->XMax;
        renderPolygon->XMaxY = maxXY;
    }

    span->IsDummy = false;
    const s32 xLength = span->XMax + 1 - span->XMin;
    const s32 yLength = span->Y1 - span->Y0;
    if (yLength == 0)
        span->Increment = 0;
    else if (yLength == xLength)
        span->Increment = 0x40000;
    else
    {
        const s32 yReciprocal = (1 << 18) / yLength;
        span->Increment = (span->X1 - span->X0) * yReciprocal;
        if (span->Increment < 0) span->Increment = -span->Increment;
    }

    const bool xMajor = span->Increment > 0x40000;
    if (side)
    {
        if (xMajor)
            span->DxInitial = negative ? 0x60000 : span->Increment - 0x20000;
        else if (span->Increment != 0)
            span->DxInitial = negative ? 0x40000 : 0;
        else
            span->DxInitial = -0x40000;
    }
    else
    {
        if (xMajor)
            span->DxInitial = negative ? span->Increment + 0x20000 : 0x20000;
        else if (span->Increment != 0)
            span->DxInitial = negative ? 0x40000 : 0;
        else
            span->DxInitial = 0;
    }
    if (xMajor)
    {
        span->I0 = side ? span->X0 - 1 : span->X0;
        span->I1 = side ? span->X1 - 1 : span->X1;
        span->XCovIncr = (yLength << 10) / xLength;
    }
    else
    {
        span->I0 = span->Y0;
        span->I1 = span->Y1;
    }
    span->IRecip = span->I0 != span->I1 ? (1 << 30) / (span->I1 - span->I0) : 0;
    span->Linear = span->W0 == span->W1 && !(span->W0 & 0x7E) && !(span->W1 & 0x7E);
    if ((span->W0 & 1) && !(span->W1 & 1))
    {
        span->W0n = (span->W0 - 1) >> 1;
        span->W0d = (span->W0 + 1) >> 1;
        span->W1d = span->W1 >> 1;
    }
    else
    {
        span->W0n = span->W0 >> 1;
        span->W0d = span->W0 >> 1;
        span->W1d = span->W1 >> 1;
    }
}

bool VulkanRenderer3D::UsesCaptureTexture(const Variant& variant,const VulkanRenderer3D& textureSource)const
{
    const auto& captures=textureSource.CaptureTextures;
    return !variant.Reconstructed&&CaptureTextureSampling&&captures.Scale==u32(RasterScale)&&captures.Pixels.buffer&&variant.UsesTexture&&
        variant.BlendMode!=4&&((variant.TexParam>>26)&7)==7&&
        captures.Intersects((variant.TexParam&0xFFFF)*8,variant.Width*variant.Height*sizeof(u16));
}

bool VulkanRenderer3D::PreparePolygons(const WideTransitionMaskScene& scene,VulkanRenderer3D& textureSource,u32& numYSpans, u32& numSetupIndices,
                                       std::vector<Variant>& variants, bool& wBuffer)
{
    numYSpans = 0;
    numSetupIndices = 0;
    variants.clear();
    const bool textureMapsEnabled = (GPU3D.RenderDispCnt & 1) != 0;
    const TextureReconstructionPlan emptyReconstruction;
    const TextureReconstructionPlan* reconstruction=&emptyReconstruction;
    std::vector<TextureResource*> reconstructed;
    if(ReconstructCompatible3D&&RequestedTextureScaling&&RasterScale>1&&textureMapsEnabled)
    {
        const int textureScale = std::min(RasterScale,RendererSettings::MaxVulkanTextureScale);
        const std::vector<Polygon*> inputs(scene.Polygons.begin(),scene.Polygons.begin()+FramePolygonCount);
        reconstruction=&ReconstructionPlan.Get(inputs,ReconstructionEdgeContext,ReconstructionFractionalAlpha,
            SourceMipScaling?0:u32(TextureReconstructionRetentionLimits::Texels/(textureScale*textureScale)));
        textureSource.ReconstructionWorkspace.BeginFrame();
        for(const auto& group:reconstruction->Groups)
            reconstructed.push_back(textureSource.GetReconstructedTexture(group,
                textureScale,FilteredTextures()));
    }
    std::vector<TextureFrameEdgeExtendCandidate> marginCandidates;
    TextureFrameEdgeExtendCandidateMap marginCandidateMap;
    if(EdgeExtendUnusedMargins&&RequestedTextureScaling&&RasterScale>1)
    {
        marginCandidates.reserve(FramePolygonCount);marginCandidateMap.reserve(FramePolygonCount);
        AccumulateTextureFrameEdgeExtendCandidates(scene.Polygons.data(),FramePolygonCount,
            textureMapsEnabled,marginCandidates,marginCandidateMap);
    }
    SpriteUnusedRepeatTextureMap unusedRepeatMap;
    if (FilteredTextures() && textureMapsEnabled)
    {
        unusedRepeatMap.reserve(FramePolygonCount);
        for (u32 i = 0; i < FramePolygonCount; ++i)
            AccumulateSpriteUnusedRepeatPolygon(scene.Polygons[i], textureMapsEnabled, unusedRepeatMap);
    }
    const bool allowAtlas = CanScaleTextureRowBand(RequestedTextureScaling, RequestedTextureAlgorithm,
        RasterScale);
    const auto atlas = allowAtlas && textureMapsEnabled && textureSource.MovieScaler && GPU.MovieObserver
        ? GPU.MovieObserver->TextureAtlas(GPU) : MovieTextureAtlas{};
    const bool highPrecision = HiresCoordinates && RasterScale > 1;
    const auto transitionPlan=BuildWideTransitionPlan(GPU3D.RenderPolygonRAM.data(),GPU3D.RenderNumPolygons,
        Expanded()&&WideMelon::ExtendWindows,WideMelon::ExpandNarrowBorders);

    for (u32 i = 0; i < FramePolygonCount; i++)
    {
        Polygon* polygon = scene.Polygons[i];
        int group=reconstruction->Membership.empty()?-1:reconstruction->Membership[i];
        if(scene.Masks.count(polygon)|| (group>=0&&!reconstructed[group]))group=-1;
        MoviePicture movie;
        TextureResource* movieTexture = nullptr;
        if (textureSource.MovieScaler && GPU.MovieObserver && RasterScale > 1 && textureMapsEnabled &&
            !polygon->IsShadowMask && !scene.Masks.count(polygon)) {
            movie = GPU.MovieObserver->Texture(GPU,*polygon);
            if (movie.pixels) movieTexture = textureSource.GetMovieTexture(movie,RasterScale,FilteredTextures());
            if (movieTexture) group=-1;
        }
        Polygon remapped;
        std::array<Vertex,4> remappedVertices;
        if(group>=0)
        {
            RemapTextureReconstructionPolygon(*polygon,reconstruction->Groups[group],remapped,remappedVertices);
            polygon=&remapped;
        }
        Variant variant = {};
        variant.TexParam = polygon->TexParam;
        variant.TexPalette = polygon->TexPalette;
        variant.BlendMode = polygon->IsShadowMask ? 4 : ((polygon->Attr >> 4) & 3);
        variant.UsesTexture = textureMapsEnabled && ((polygon->TexParam >> 26) & 7);
        variant.Native2D = group<0&&RequestedSmart2DFiltering && RequestedTextureScaling && RasterScale>1 &&
            variant.UsesTexture && IsStretchedTexture2DStrip(*polygon);
        if(variant.Native2D&&Native2DDraws++==0)
            Log(LogLevel::Info,"Vulkan: native UI texture sampling active\n");
        variant.Width = TextureWidth(polygon->TexParam);
        variant.Height = TextureHeight(polygon->TexParam);
        if(group>=0)
        {
            variant.Reconstructed=true;variant.Texture=reconstructed[group];
            variant.Width=reconstruction->Groups[group].Width;variant.Height=reconstruction->Groups[group].Height;
        }
        if(group<0&&!movieTexture&&FilteredTextures()&&TextureFilter.MipmapAlphaHandling&&TextureFilter.MipmapSubrectHandling&&
            variant.UsesTexture&&!variant.Native2D&&variant.BlendMode!=4&&scene.Masks.find(polygon)==scene.Masks.end()&&
            !UsesCaptureTexture(variant,textureSource)&&
            BuildSafeTextureSamplingBounds(polygon,variant.Width,variant.Height,variant.SamplingBounds))
        {
            variant.Width=variant.SamplingBounds.X1-variant.SamplingBounds.X0;
            variant.Height=variant.SamplingBounds.Y1-variant.SamplingBounds.Y0;
        }
        if(group<0&&!variant.SamplingBounds.Valid&&EdgeExtendUnusedMargins&&RequestedTextureScaling&&RasterScale>1&&
            variant.UsesTexture&&!variant.Native2D&&variant.BlendMode!=4&&scene.Masks.find(polygon)==scene.Masks.end()&&
            !UsesCaptureTexture(variant,textureSource))
            FindTextureFrameEdgeExtendBounds(marginCandidates,marginCandidateMap,variant.TexParam&~0xC00F0000u,
                variant.TexPalette,variant.SamplingBounds);
        TextureSpriteUVInsetBounds spriteBounds;
        variant.ForceNearest=FilteredTextures()&&TextureFilter.Smart2DFiltering&&
            (variant.Native2D||BuildSpriteUVInsetBounds(polygon,variant.Width,variant.Height,spriteBounds));
        variant.ForceNearest|=FilteredTextures()&&TextureFilter.TranslucentTextureFilteringGuard&&
            ((polygon->TexParam>>26)&7)==6&&IsLargeTranslucentTextureDraw(polygon);
        if(TextureBoundsRemapCoordinates(variant.SamplingBounds))variant.ForceNearest=false;
        if(group>=0)variant.ForceNearest=false;
        if (movieTexture) {
            variant.Reconstructed=true;
            variant.Texture=movieTexture;
            variant.Width=movie.width;
            variant.Height=movie.height;
            variant.SamplingBounds={};
            variant.Native2D=false;
            variant.ForceNearest=false;
        }
        if (atlas.key && !variant.Reconstructed && !variant.Native2D && !variant.SamplingBounds.Valid &&
            variant.BlendMode != 4 && !scene.Masks.count(polygon))
        {
            const u32 view = atlas.ArtworkParam(*polygon,
                FilteredTextures() ? std::min(RasterScale, RendererSettings::MaxVulkanTextureScale) : 0,
                RendererSettings::GetTextureFilterMipMinDimension(TextureFilter.MipDepth),
                MovieTextureAtlas::Gradients::CoveredSpans, !Expanded());
            if (view != variant.TexParam && !UsesCaptureTexture(variant, textureSource))
            {
                variant.ArtworkSheet = variant.TexParam;
                variant.TexParam = view;
                variant.Height = TextureHeight(view);
            }
        }
        if (!movieTexture && group < 0 && FilteredTextures() && variant.UsesTexture &&
            !variant.Native2D && !variant.ForceNearest && !variant.Reconstructed && !variant.ArtworkSheet &&
            variant.BlendMode != 4 && scene.Masks.find(polygon) == scene.Masks.end() &&
            !TextureBoundsRemapCoordinates(variant.SamplingBounds) && !UsesCaptureTexture(variant, textureSource))
        {
            variant.ClampWrapMask = SpriteUnusedRepeatClampMask(polygon, variant.Width, variant.Height, unusedRepeatMap);
        }
        auto variantIt = std::find(variants.begin(), variants.end(), variant);
        if (variantIt == variants.end())
        {
            if (variants.size() >= MaxVariants)
            {
                Log(LogLevel::Error,"Vulkan: material variants exhausted at polygon %u of %zu (capacity %u)\n",i,scene.Polygons.size(),MaxVariants);
                return false;
            }
            variants.push_back(variant);
            RenderPolygons[i].Variant = variants.size() - 1;
        }
        else
        {
            RenderPolygons[i].Variant = std::distance(variants.begin(), variantIt);
        }
        RenderPolygons[i].TextureLayer = 0.0f;
        RenderPolygons[i].Attr = polygon->Attr;
        const auto mask=scene.Masks.find(polygon);
        RenderPolygons[i].TransitionMaskMode=mask==scene.Masks.end()?0:mask->second.Margin?2:1;
        for(u32 c=0;c<4;++c)RenderPolygons[i].TransitionMaskBounds[c]=mask==scene.Masks.end()?0.0f:mask->second.Bounds[c]/16.0f;
        for(u32 c=0;c<2;++c)RenderPolygons[i].TransitionMaskUVScale[c]=mask==scene.Masks.end()?1.0f:mask->second.UVScale[c];
        std::fill_n(RenderPolygons[i].TextureInset,4,0.0f);
        if(!movieTexture && group<0&&RasterScale>1 && RequestedSpriteUVInset && variant.UsesTexture && mask==scene.Masks.end()&&!TextureBoundsRemapCoordinates(variant.SamplingBounds))
        {
            TextureSpriteUVInsetBounds bounds;
            if(BuildSpriteUVInsetBounds(polygon,variant.Width,variant.Height,bounds))
            {
                const auto inset=TextureSpriteInsetNormalized(bounds,variant.Width,variant.Height);
                std::copy(inset.begin(),inset.end(),RenderPolygons[i].TextureInset);
            }
        }
        const std::array<s32, 2> uvOffset =
            FilteredTextures() && variant.UsesTexture && !variant.ForceNearest && !polygon->IsShadowMask &&
            mask == scene.Masks.end() && !TextureBoundsRemapCoordinates(variant.SamplingBounds) &&
            !UsesCaptureTexture(variant, textureSource)
            ? ConstantBoundaryTexcoordOffset(polygon) : std::array<s32, 2>{0, 0};
        RenderPolygons[i].FirstXSpan = numSetupIndices;

        const u32 vertexCount = polygon->NumVertices;
        u32 top = polygon->VTop;
        u32 bottom = polygon->VBottom;
        s32 positions[10][2];
        s32 yTop = Layout.Height;
        s32 yBottom = 0;
        for (u32 vertex = 0; vertex < vertexCount; ++vertex)
        {
            const auto& v = *polygon->Vertices[vertex];
            const auto projected=ScaleComputeViewPosition(v,RasterScale,highPrecision,ViewExtent.width,ViewExtent.height);
            std::copy(projected.begin(),projected.end(),positions[vertex]);
            positions[vertex][0]=WideTransitionX(transitionPlan,polygon,&v,positions[vertex][0],ViewExtent.width*RasterScale);
            positions[vertex][1]=WideTransitionY(transitionPlan,polygon,&v,positions[vertex][1],ViewExtent.height*RasterScale);
            yTop = std::min(yTop, positions[vertex][1]);
            yBottom = std::max(yBottom, positions[vertex][1]);
        }
        if (highPrecision)
            SelectComputePolygonExtrema(positions, vertexCount, top, bottom);
        RenderPolygons[i].XMinY = yTop;
        RenderPolygons[i].XMaxY = yTop;
        const u32 required = numSetupIndices + std::max(1, yBottom - yTop);
        if (required > MaxSpanCapacity)
            return false;
        if (required > YSpanIndices.size())
            YSpanIndices.resize(std::min<size_t>(MaxSpanCapacity, std::max<size_t>(required, YSpanIndices.size() * 2)));

        u32 currentLeft = top;
        u32 currentRight = top;
        u32 nextLeft;
        u32 nextRight;
        if (polygon->FacingView)
        {
            nextLeft = (currentLeft + 1) % vertexCount;
            nextRight = currentRight == 0 ? vertexCount - 1 : currentRight - 1;
        }
        else
        {
            nextLeft = currentLeft == 0 ? vertexCount - 1 : currentLeft - 1;
            nextRight = (currentRight + 1) % vertexCount;
        }

        RenderPolygons[i].YTop = yTop;
        RenderPolygons[i].YBot = yBottom;
        RenderPolygons[i].XMin = Layout.Width;
        RenderPolygons[i].XMax = 0;

        if (yBottom == yTop)
        {
            u32 left = 0;
            u32 right = 0;
            RenderPolygons[i].YBot++;
            for (u32 vertex : {1U, vertexCount - 1})
            {
                if (positions[vertex][0] < positions[left][0]) left = vertex;
                if (positions[vertex][0] > positions[right][0]) right = vertex;
            }
            if (numYSpans + 2 > MaxYSpanSetups)
                return false;
            const u32 leftSpan = numYSpans;
            SetupYSpanDummy(&RenderPolygons[i], &YSpanSetups[numYSpans++], polygon,
                            left, 0, positions, variant.SamplingBounds, uvOffset);
            const u32 rightSpan = numYSpans;
            SetupYSpanDummy(&RenderPolygons[i], &YSpanSetups[numYSpans++], polygon,
                            right, 1, positions, variant.SamplingBounds, uvOffset);
            YSpanIndices[numSetupIndices++] = {static_cast<u16>(i),
                static_cast<u16>(leftSpan), static_cast<u16>(rightSpan),
                static_cast<u16>(yTop)};
        }
        else
        {
            if (numYSpans + 2 > MaxYSpanSetups)
                return false;
            u32 leftSpan = numYSpans;
            SetupYSpan(&RenderPolygons[i], &YSpanSetups[numYSpans++], polygon,
                       currentLeft, nextLeft, 0, positions, variant.SamplingBounds, uvOffset);
            u32 rightSpan = numYSpans;
            SetupYSpan(&RenderPolygons[i], &YSpanSetups[numYSpans++], polygon,
                       currentRight, nextRight, 1, positions, variant.SamplingBounds, uvOffset);
            for (s32 y = yTop; y < yBottom; y++)
            {
                if (y >= positions[nextLeft][1] && currentLeft != bottom)
                {
                    while (y >= positions[nextLeft][1] && currentLeft != bottom)
                    {
                        currentLeft = nextLeft;
                        nextLeft = polygon->FacingView ? (currentLeft + 1) % vertexCount :
                            (currentLeft == 0 ? vertexCount - 1 : currentLeft - 1);
                    }
                    if (numYSpans >= MaxYSpanSetups) return false;
                    leftSpan = numYSpans;
                    SetupYSpan(&RenderPolygons[i], &YSpanSetups[numYSpans++], polygon,
                               currentLeft, nextLeft, 0, positions, variant.SamplingBounds, uvOffset);
                }
                if (y >= positions[nextRight][1] && currentRight != bottom)
                {
                    while (y >= positions[nextRight][1] && currentRight != bottom)
                    {
                        currentRight = nextRight;
                        nextRight = polygon->FacingView ?
                            (currentRight == 0 ? vertexCount - 1 : currentRight - 1) :
                            (currentRight + 1) % vertexCount;
                    }
                    if (numYSpans >= MaxYSpanSetups) return false;
                    rightSpan = numYSpans;
                    SetupYSpan(&RenderPolygons[i], &YSpanSetups[numYSpans++], polygon,
                               currentRight, nextRight, 1, positions, variant.SamplingBounds, uvOffset);
                }
                YSpanIndices[numSetupIndices++] = {static_cast<u16>(i),
                    static_cast<u16>(leftSpan), static_cast<u16>(rightSpan),
                    static_cast<u16>(y)};
            }
        }
    }
    wBuffer = FramePolygonCount > 0 && scene.Polygons[0]->WBuffer;
    return true;
}

// All levels enter in TRANSFER_DST_OPTIMAL. Filled chains only need the
// final sampling barrier. Ordinary chains also blit each preceding level.
static void FinishTextureLevels(VkCommandBuffer command, VkImageMemoryBarrier image,
                                u32 width, u32 height, bool generate)
{
    const u32 levels = image.subresourceRange.levelCount;
    image.subresourceRange.levelCount = 1;
    for (u32 level = 0; level < levels; ++level)
    {
        image.subresourceRange.baseMipLevel = level;
        image.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        image.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        if (generate && level + 1 < levels)
        {
            image.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            image.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &image);
            VkImageBlit blit{};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level + 1, 0, 1};
            blit.srcOffsets[1] = {s32(std::max(1u, width >> level)), s32(std::max(1u, height >> level)), 1};
            blit.dstOffsets[1] = {s32(std::max(1u, width >> (level + 1))), s32(std::max(1u, height >> (level + 1))), 1};
            vkCmdBlitImage(command, image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
            image.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            image.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        }
        image.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        image.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &image);
    }
}

bool VulkanRenderer3D::UploadTexture(TextureResource& texture, u32 width, u32 height,
                                     const u32* pixels,const TextureUploadSettings& settings)
{
    if (TextureUploadFailed) return false;
    const bool deferred = EnsureTextureUploadCommands();
    const auto uploadCommand = deferred ? TextureUploadCommand : CommandBuffer;

    const auto scale=settings.Scale;
    const auto binaryAlpha=settings.BinaryAlpha;
    const auto algorithm=settings.Algorithm;
    const auto alpha=settings.Alpha;
    const auto* mipChain=settings.CPUChain;
    const bool gpuAlphaMips=settings.AlphaMips,sourceMips=settings.SourceMips;
    if(u32(mipChain!=nullptr)+u32(gpuAlphaMips)+u32(sourceMips)>1)return false;
    const bool packedTop=settings.NativeMipPixels!=nullptr;
    const u32 sourceScale=packedTop?settings.SourceScale:scale;
    if(packedTop && (scale!=1 || !sourceMips || !TextureSourceMipScalingEnabled(true,true,sourceScale)))return false;
    const u32 nativeWidth=width/sourceScale,nativeHeight=height/sourceScale;
    u32 nativeLevel=0;
    for(u32 factor=sourceScale;factor>1;factor>>=1)++nativeLevel;
    const u32 sourceLevels=sourceMips ? std::min(nativeLevel,texture.MipLevels) : 0;
    // Only an independently scaled intermediate needs a readable source.
    // The native-resolution level can upload its original RGB6/A5 bytes.
    std::vector<u32> sourcePreview;
    const u32* sourcePixels = pixels;
    if (packedTop && sourceLevels > 1)
    {
        sourcePreview.resize(size_t(nativeWidth) * nativeHeight);
        ConvertOutputBufferToPreviewRGBA8<outputFmt_RGB6A5>(nativeWidth, nativeHeight,
            settings.NativeMipPixels, sourcePreview.data());
        sourcePixels = sourcePreview.data();
    }
    if (SourceIntermediates.size()+1<sourceLevels) SourceIntermediates.resize(sourceLevels-1);
    const bool sourceNative=sourceMips&&texture.MipLevels>nativeLevel;
    const bool sourcePadding=sourceMips&&!packedTop&&binaryAlpha&&TextureFilter.MipmapAlphaHandling&&
        std::any_of(pixels,pixels+size_t(nativeWidth)*nativeHeight,[](u32 c){return (c>>24)==0;});
    VkDeviceSize size = VkDeviceSize(width) * height * sizeof(u32);
    std::vector<VkBufferImageCopy> copies;
    if(mipChain)
    {
        if(scale!=1||mipChain->Levels.size()!=texture.MipLevels)return false;
        size=0;
        for(u32 i=0;i<mipChain->Levels.size();++i)
        {
            const auto& level=mipChain->Levels[i];VkBufferImageCopy copy{};
            copy.bufferOffset=size;copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,i,0,1};copy.imageExtent={level.Width,level.Height,1};
            copies.push_back(copy);size+=VkDeviceSize(level.UploadPixels().size())*4;
        }
    }
    const VkDeviceSize nativeOffset=scale==1?size:0;
    const auto& offset = TextureUploadBytes;
    // Stage each source once in a disjoint part of the existing upload buffer.
    // Independently scaled source mip levels have additional mutable inputs.
    const bool batch = CollectTextureUploads && deferred && !sourceMips;
    const bool staged = batch && scale > 1;
    const VkDeviceSize sourceBytes = VkDeviceSize(nativeWidth) * nativeHeight * 4;
    const VkDeviceSize hostBytes = (scale == 1 ? size : 0) + (sourceNative || staged ? sourceBytes : 0);
    if (!batch || hostBytes > TextureUploadBuffer.Size - TextureUploadBytes)
        if (!FlushTextureUploads()) return false;
    if (!WaitForTextureUpload()) return false;
    if (hostBytes > TextureUploadBuffer.Size)
    {
        Buffer replacement;
        if (!CreateBuffer(replacement, hostBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) return false;
        DestroyBuffer(TextureUploadBuffer);
        TextureUploadBuffer = replacement;
    }
    if (scale > 1)
    {
        if (!TextureScaler) TextureScaler = std::make_unique<VulkanTextureScaler>(Context);
        const auto output = sourcePadding ? TextureScalerOutput::RGBA8 :
            gpuAlphaMips ? TextureScalerOutput::Both : TextureScalerOutput::RGB6A5;
        const bool needsMips = gpuAlphaMips && texture.MipLevels > 1;
        if (needsMips && !TextureMipWorkspace)
            TextureMipWorkspace = std::make_unique<VulkanTextureMipWorkspace>(Context);

        const auto prepare = [&](TextureScaleInput input) {
            if (!TextureScaler->Prepare(nativeWidth, nativeHeight, scale, pixels, binaryAlpha,
                                        algorithm, alpha, output, settings.PreserveTransparentRGB, input))
                return false;
            return !needsMips || TextureMipWorkspace->Prepare(width, height, texture.MipLevels,
                TextureScaler->GetOutput(), TextureScaler->GetRGBAOffset(),
                settings.PreserveTransparentRGB, input == TextureScaleInput::Append);
        };
        // An append only changes host-side push constants and copy regions.
        // Submit before resizing scratch or changing any recorded binding.
        const bool append = staged && TextureUploadBytes && BatchHasScaler && (!needsMips || BatchHasMips);
        if (!append || !prepare(TextureScaleInput::Append))
        {
            if (TextureUploadBytes && BatchHasScaler &&
                (!FlushTextureUploads() || !WaitForTextureUpload())) return false;
            if (!prepare(staged ? TextureScaleInput::Staged : TextureScaleInput::Host))
            {
                TextureMipWorkspace.reset();
                TextureScaler.reset();
                return false;
            }
        }
        else
            ++TextureMemory->Stats.ScaledAppends;
        if (staged)
        {
            std::memcpy(static_cast<u8*>(TextureUploadBuffer.Mapped) + TextureUploadBytes, pixels, sourceBytes);
            BatchHasScaler = true;
            BatchHasMips |= needsMips;
        }
        if(sourcePadding)
        {
            if(!SourceMipPadding)SourceMipPadding=std::make_unique<VulkanTextureMipWorkspace>(Context);
            if(!SourceMipPadding->PrepareSource(width,height,TextureScaler->GetOutput(),TextureScaler->GetRGBAOffset()))return false;
        }
    }
    else
    {
        auto* mapped = static_cast<u8*>(TextureUploadBuffer.Mapped);
        if (mipChain)
        {
            for (u32 i = 0; i < copies.size(); ++i)
            {
                copies[i].bufferOffset += offset;
                const auto& data = mipChain->Levels[i].UploadPixels();
                std::memcpy(mapped + copies[i].bufferOffset, data.data(), data.size() * sizeof(u32));
            }
        }
        else std::memcpy(mapped + offset, pixels, size);
    }
    for(u32 level=1;level<sourceLevels;++level)
    {
        auto& intermediate=SourceIntermediates[level-1];
        const u32 factor=sourceScale>>level;
        if(!intermediate.Scaler)intermediate.Scaler=std::make_unique<VulkanTextureScaler>(Context);
        if(!intermediate.Scaler->Prepare(nativeWidth,nativeHeight,factor,sourcePixels,!packedTop&&binaryAlpha,
            algorithm,alpha,(sourcePadding||packedTop) ? TextureScalerOutput::RGBA8 : TextureScalerOutput::RGB6A5))return false;
        if(sourcePadding || packedTop)
        {
            if(!intermediate.Padding)intermediate.Padding=std::make_unique<VulkanTextureMipWorkspace>(Context);
            if(!intermediate.Padding->PrepareSource(nativeWidth*factor,nativeHeight*factor,
                intermediate.Scaler->GetOutput(),intermediate.Scaler->GetRGBAOffset(),packedTop))return false;
        }
    }
    if(sourceNative)
    {
        auto* destination = reinterpret_cast<u32*>(static_cast<u8*>(TextureUploadBuffer.Mapped) + nativeOffset);
        if (packedTop)
        {
            std::memcpy(destination, settings.NativeMipPixels, size_t(nativeWidth) * nativeHeight * sizeof(u32));
        }
        else
        {
            std::vector<u32> padded;
            if(sourcePadding&&!settings.PreserveTransparentRGB){
                padded.assign(sourcePixels,sourcePixels+size_t(nativeWidth)*nativeHeight);
                TextureMipPadTransparentRGB(nativeWidth,nativeHeight,padded.data(),QualityAlphaHandling);
            }
            TextureScalePackRGBA8ToOutput(outputFmt_RGB6A5,nativeWidth,nativeHeight,padded.empty()?sourcePixels:padded.data(),
                destination,binaryAlpha&&!TextureFilter.MipmapAlphaHandling);
        }
    }

    if (!offset)
    {
        VkCommandBufferBeginInfo beginInfo {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (vkResetCommandBuffer(uploadCommand, 0) != VK_SUCCESS ||
            vkBeginCommandBuffer(uploadCommand, &beginInfo) != VK_SUCCESS) return false;
    }

    if (staged) TextureScaler->RecordInput(uploadCommand, TextureUploadBuffer.Handle, offset);
    if (scale > 1) TextureScaler->Record(uploadCommand);
    if(sourcePadding)SourceMipPadding->Record(uploadCommand);
    if(gpuAlphaMips&&texture.MipLevels>1)TextureMipWorkspace->Record(uploadCommand);
    for(u32 level=1;level<sourceLevels;++level)
    {
        auto& intermediate=SourceIntermediates[level-1];
        intermediate.Scaler->Record(uploadCommand);
        if(sourcePadding || packedTop)intermediate.Padding->Record(uploadCommand);
    }

    VkMemoryBarrier hostBarrier = {};
    hostBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    hostBarrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    hostBarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(uploadCommand, VK_PIPELINE_STAGE_HOST_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &hostBarrier,
                         0, nullptr, 0, nullptr);
    VkImageMemoryBarrier toTransfer = {};
    toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.image = texture.Image;
    toTransfer.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    toTransfer.subresourceRange.levelCount = texture.MipLevels;
    toTransfer.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(uploadCommand, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr,
                         1, &toTransfer);

    VkBufferImageCopy copy = {};
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount = 1;
    copy.imageExtent = {width, height, 1};
    copy.bufferOffset = scale == 1 ? offset : 0;
    const auto baseBuffer=sourcePadding?SourceMipPadding->GetOutput().Handle:
        scale>1?TextureScaler->GetOutput().Handle:TextureUploadBuffer.Handle;
    vkCmdCopyBufferToImage(uploadCommand, baseBuffer, texture.Image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,copies.empty()?1u:u32(copies.size()),copies.empty()?&copy:copies.data());
    if(gpuAlphaMips&&texture.MipLevels>1)
    {
        const auto& mipCopies=TextureMipWorkspace->GetCopies();
        vkCmdCopyBufferToImage(uploadCommand,TextureMipWorkspace->GetOutput().Handle,texture.Image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,u32(mipCopies.size()),mipCopies.data());
    }
    for(u32 level=1;level<sourceLevels;++level)
    {
        const auto& intermediate=SourceIntermediates[level-1];
        VkBufferImageCopy lower{};lower.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,level,0,1};
        lower.imageExtent={width>>level,height>>level,1};
        const auto& buffer=(sourcePadding || packedTop)?intermediate.Padding->GetOutput():intermediate.Scaler->GetOutput();
        vkCmdCopyBufferToImage(uploadCommand,buffer.Handle,texture.Image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&lower);
    }
    if(sourceNative)
    {
        VkBufferImageCopy lower{};lower.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,nativeLevel,0,1};
        lower.bufferOffset=nativeOffset;
        lower.imageExtent={nativeWidth,nativeHeight,1};
        vkCmdCopyBufferToImage(uploadCommand,TextureUploadBuffer.Handle,texture.Image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&lower);
    }
    FinishTextureLevels(uploadCommand, toTransfer, width, height, !mipChain && !gpuAlphaMips && !sourceMips);
    if (deferred)
    {
        TextureUploadImages.push_back(texture.Image);
        TextureUploadBytes += hostBytes;
        if (!batch && !FlushTextureUploads()) return false;
    }
    else if (!SubmitCommands(false)) return false;
    texture.ContentRevision = Context.NextContentRevision();
    return true;
}

bool VulkanRenderer3D::UseLegacyTextureAlpha(u32 scale,bool cropped)const
{
    // Cropped variants use GL's packed-source CPU path, which is unaffected by
    // the initial full-sheet padding preference. Do not split identical keys.
    return LegacyAlphaHandling && scale>1 && !cropped;
}

u64 VulkanRenderer3D::TextureResourcePolicy(u32 scale,bool filtered,RendererSettings::GLScaleAlgorithm algorithm,RendererSettings::TextureAlpha alpha,bool cropped)const
{
    u64 policy=0;
    if(scale>1)policy=(u64(scale-1)<<48)|(u64(algorithm)<<52)|(u64(alpha)<<56);
    if(UseLegacyTextureAlpha(scale,cropped))policy|=1ull<<58;
    if(filtered)policy|=(1ull<<60)|(u64(RendererSettings::GetTextureFilterMipDepthIndex(TextureFilter.MipDepth))<<61)|
        (NativeMipFloor?1ull<<59:0);
    if(filtered&&TextureFilter.MipmapAlphaHandling)
        policy|=(1ull<<45)|(TextureFilter.TopologyAwareMipHandling?1ull<<46:0)|(QualityAlphaHandling?1ull<<47:0);
    if(TextureSourceMipScalingEnabled(SourceMipScaling,filtered,scale))policy|=(1ull<<55)|(QualityAlphaHandling?1ull<<47:0);
    return policy;
}

VulkanRenderer3D::TextureResource* VulkanRenderer3D::GetTexture(u32 texParam,
                                                                u32 texPalette, u32 scale, bool promote,bool filtered,const TextureSamplingBounds* bounds, u32 artworkSheet)
{
    const u32 format = (texParam >> 26) & 7;
    u32 normalizedParam = texParam & ~0xC00F0000;
    u64 resourceKey = normalizedParam;
    if (format != 7)
    {
        resourceKey |= u64(texPalette) << 32;
        if (format == 5) resourceKey &= ~(u64(1) << 29);
    }
    // Guest palette parameters are 13 bits. Keep enhanced resources separate
    // while retaining the original material key and source dependencies.
    const auto textureAlgorithm=scale>1?RequestedTextureAlgorithm:RendererSettings::GLScaleAlgorithm::Spline36;
    auto textureAlpha=scale>1?RequestedTextureAlpha:RendererSettings::TextureAlpha::Bilinear;
    // Palette occupies bits 32..44, scale minus one 48..51, RGB 52..54 and alpha 56..57.
    // The default Spline36 model is zero, preserving existing/native keys.
    TextureSamplingBounds crop;
    const bool hasBounds=NormalizeTextureSamplingBounds(TextureWidth(texParam),TextureHeight(texParam),bounds,crop);
    const bool cropped=filtered&&TextureFilter.MipmapSubrectHandling&&hasBounds&&!crop.EdgeExtendMargins;
    resourceKey|=TextureResourcePolicy(scale,filtered,textureAlgorithm,textureAlpha,cropped);
    bool extended=EdgeExtendUnusedMargins&&scale>1&&hasBounds&&crop.EdgeExtendMargins;
    const bool sourceMipScaling=TextureSourceMipScalingEnabled(SourceMipScaling,filtered,scale);
    const bool legacyAlpha=UseLegacyTextureAlpha(scale,cropped);
    VulkanTextureCacheKey key{resourceKey,(cropped||extended)?TextureSamplingBoundsIdentity(crop):0};
    const auto layout = TextureSourceLayout::Decode(texParam, texPalette);
    if (!layout.Format) return nullptr;
    // Small indexed textures can cycle both the palette and the image at the
    // same guest address. Match all source bytes, including wrapped ranges.
    const bool nativeTexture = !RequestedTextureScaling && scale == 1;
    if (layout.Palette.Bytes && layout.Palette.Bytes <= (nativeTexture ? 64u : 32u))
    {
        key.Palette = TextureKeyBytes(GPU.VRAMFlat_TexPal, layout.Palette);
        // Bound the lookup copy and retain variants under the normal cache budgets.
        if (nativeTexture && layout.Texture[0].Bytes <= 2048)
            key.Texels = TextureKeyBytes(GPU.VRAMFlat_Texture, layout.Texture[0]);
    }
    if(extended&&TextureCache.find(key)==TextureCache.end())
    {
        const auto base=TextureMarginBase(key);
        const bool atCapacity=CountTextureMarginVariants(base)>=TextureMarginChurnEntry::VariantsPerBase;
        const auto churn=TextureMemory->MarginChurn.find(base);
        const u32 limit=filtered?TextureMarginChurnEntry::FilteredLimit:TextureMarginChurnEntry::UnfilteredLimit;
        if(atCapacity&&churn!=TextureMemory->MarginChurn.end()&&churn->second.ShouldSuppress(TextureMemory->Frame,limit))
        {
            ++TextureMemory->Stats.MarginSuppressed;extended=false;
        }
        else if(TextureMemory->NewMarginVariants>=TextureMarginChurnEntry::NewVariantsPerFrame)
        {
            ++TextureMemory->Stats.MarginThrottled;extended=false;
        }
        else
        {
            ++TextureMemory->NewMarginVariants;
            if(atCapacity)TextureMemory->MarginChurn[base].RecordMiss(TextureMemory->Frame,limit);
        }
        // Full dimensions/UVs allow the ordinary cached product to be used
        // safely when a new edge variant is throttled, just as in GL.
        if(!extended)key.Bounds=0;
    }
    // The native raster often already owns this unfiltered sheet. Borrow it
    // for a deferred draw, while promotion tracks only the band's bytes.
    const auto deferredNative = [&]() {
        if (artworkSheet && !filtered && TextureCache.count({artworkSheet & ~0xC00F0000u, 0}))
            return GetTexture(artworkSheet, texPalette, 1);
        return GetTexture(texParam, texPalette, 1, false, filtered);
    };
    auto found = TextureCache.find(key);
    const bool inserting = found == TextureCache.end();
    if (!inserting)
    {
        if (found->second->InactiveSource)
        {
            // The key matched the palette and either the exact index data or
            // still-valid texel stamps. Refresh its active dependency snapshot.
            if (!found->second->Source.Capture(layout, TextureMemory->Texture, TextureMemory->Palette)) return nullptr;
            if (FrequentChangePolicy) found->second->ContentHashes = SourceContentHashes(*TextureMemory, resourceKey);
            found->second->InactiveSource = false;
        }
        // A stable hot-source fallback can recover on the next frame, with
        // GL's two-source/32K-texel budget. Never replace an image already used
        // by an earlier polygon in this frame. Deferral has its own queue.
        if(!promote && found->second->FrequentChangeFallback && found->second->LastUsedFrame<TextureMemory->Frame &&
            TextureMemory->FrequentPromotions<TextureChangeHistory::PromotionBudget)
        {
            const u64 sourceTexels=u64(TextureWidth(texParam))*TextureHeight(texParam);
            if(!TextureMemory->FrequentPromotions ||
                TextureMemory->FrequentPromotionTexels+sourceTexels<=TextureChangeHistory::PromotionTexels)
            {
                ++TextureMemory->FrequentPromotions;
                TextureMemory->FrequentPromotionTexels+=sourceTexels;
                auto* result=GetTexture(texParam,texPalette,scale,true,filtered,bounds);
                if(result)++TextureMemory->Stats.FrequentFallbackPromotions;
                // A rejected workspace/image must leave the current fallback
                // usable. The replacement path retires it only after success.
                return result?result:found->second.get();
            }
        }
        found->second->LastUsedFrame = TextureMemory->Frame;
        if (!found->second->Promotion && !(promote&&found->second->FrequentChangeFallback))
        {
            ++TextureMemory->Stats.Hits;
            return found->second.get();
        }
        if (DeferredTextureScaling && !promote)
        {
            auto& pending = *found->second->Promotion;
            if (pending.Uses != UINT32_MAX) ++pending.Uses;
            const auto history=TextureMemory->ChangeHistory.find(u32(resourceKey));
            const bool hot=FrequentChangePolicy && history!=TextureMemory->ChangeHistory.end() &&
                history->second.IsHot(TextureMemory->Frame);
            if (!pending.Queued && !pending.ExceedsLimits && !hot && TexturePromotion::Ready(pending.Uses, pending.FirstSeenFrame, TextureMemory->Frame))
            {
                pending.Queued = true;
                TextureMemory->PromotionQueue.push_back(key);
            }
            return deferredNative();
        }
    }

    u32 width = layout.Width, height = layout.Height;
    const u32 address = layout.Texture[0].Address;
    if (!TextureMemory)
    {
        TextureMemory = std::make_unique<VulkanTextureMemory>();
        const NonStupidBitField<1024> all(0,1024);
        TextureMemory->Texture.Observe(GPU.VRAMFlat_Texture,512*1024,all);
    }
    // The deferred queue reconstructs whole textures from their source parameters.
    if (scale > 1 && DeferredTextureScaling && !promote && !cropped && !extended)
    {
        auto* native = deferredNative();
        if (!native) return nullptr;
        auto pending = std::make_unique<TextureResource>();
        if (artworkSheet && native->Height != height)
        {
            if (!pending->Source.Capture(layout, TextureMemory->Texture, TextureMemory->Palette)) return nullptr;
            if (FrequentChangePolicy) pending->ContentHashes = SourceContentHashes(*TextureMemory, resourceKey);
        }
        else
        {
            pending->Source = native->Source;
            pending->ContentHashes = native->ContentHashes;
        }
        pending->Promotion = std::make_unique<TexturePromotionState>();
        auto& promotion = *pending->Promotion;
        promotion.RawParam = texParam;
        promotion.Palette = texPalette;
        promotion.Scale = scale;
        promotion.Uses = 1;
        promotion.FirstSeenFrame = pending->LastUsedFrame = TextureMemory->Frame;
        TrimTextureCache(0, true);
        TextureCache.emplace(key, std::move(pending));
        ++TextureMemory->Stats.DeferredMisses;
        return native;
    }
    if (layout.Palette.Bytes && TextureMemory->Palette.UploadedBytes().empty())
    {
        const NonStupidBitField<256> all(0,256);
        TextureMemory->Palette.Observe(GPU.VRAMFlat_TexPal,128*1024,all);
    }
    const TextureVRAMView vram {GPU.VRAMFlat_Texture, GPU.VRAMFlat_TexPal};
    const auto history=TextureMemory->ChangeHistory.find(u32(resourceKey));
    const bool frequentFallback=FrequentChangePolicy && scale>1 && !promote &&
        history!=TextureMemory->ChangeHistory.end() && history->second.UseFallback(TextureMemory->Frame);
    auto& batch = TextureMemory->Decodes;
    const u64 sourceKey = resourceKey & ((1ull << 45) - 1);
    NativeDecodeBatch::Image shared;
    const bool needsRGBA = scale > 1 && !cropped && !frequentFallback;
    if (batch && (filtered || scale > 1))
    {
        auto entry = batch->Images.extract(sourceKey);
        if (entry) shared = std::move(entry.mapped());
    }
    const bool reused = !shared.Pixels.empty();
    std::vector<u32> pixels = std::move(shared.Pixels);
    bool binaryAlpha = false;
    bool gpuAlphaMips = false;
    if (reused && needsRGBA)
    {
        // Only freshly decoded native texels are eligible. Each RGB6 byte
        // still contains its original five bits in bits 1..5. Match the
        // scaler decoder's left-aligned RGB5 and replicated A5, including
        // the hidden color of transparent texels. Never expand a mip or a
        // filtered sample this way.
        for (auto& pixel : pixels)
        {
            const u32 alpha = pixel >> 24;
            pixel = ((pixel & 0x003e3e3eu) << 2) | (alpha << 27) | ((alpha & 0x1cu) << 22);
        }
        if (scale > 1) ++TextureMemory->Stats.SharedScaledDecodes;
    }
    if (!reused)
    {
        pixels.resize(width * height);
        if (needsRGBA)
        {
            TextureScaleDecodeSourceRGBA8(format, width, height, pixels.data(), address,
                layout.Texture[1].Address, layout.Palette.Address, (normalizedParam & (1 << 29)) != 0, vram);
        }
        else if (format == 7)
        {
            ConvertBitmapTexture<outputFmt_RGB6A5>(width, height, pixels.data(), address, vram);
        }
        else if (format == 5)
        {
            const u32 auxiliaryAddress = layout.Texture[1].Address;
            ConvertCompressedTexture<outputFmt_RGB6A5>(width, height, pixels.data(), address,
                auxiliaryAddress, texPalette * 16, vram);
        }
        else
        {
            const u32 paletteAddress = layout.Palette.Address;
            const bool transparent = (normalizedParam & (1 << 29)) != 0;
            switch (format)
            {
            case 1:
                ConvertAXIYTexture<outputFmt_RGB6A5, 3, 5>(width, height, pixels.data(),
                    address, paletteAddress, vram);
                break;
            case 2:
                ConvertNColorsTexture<outputFmt_RGB6A5, 2>(width, height, pixels.data(),
                    address, paletteAddress, transparent, vram);
                break;
            case 3:
                ConvertNColorsTexture<outputFmt_RGB6A5, 4>(width, height, pixels.data(),
                    address, paletteAddress, transparent, vram);
                break;
            case 4:
                ConvertNColorsTexture<outputFmt_RGB6A5, 8>(width, height, pixels.data(),
                    address, paletteAddress, transparent, vram);
                break;
            case 6:
                ConvertAXIYTexture<outputFmt_RGB6A5, 5, 3>(width, height, pixels.data(),
                    address, paletteAddress, vram);
                break;
            default:
                return nullptr;
            }
        }
    }

    std::vector<u32> packedSource;
    if(extended)EdgeExtendTextureMargins(width,height,pixels.data(),crop);
    if(cropped)
    {
        std::vector<u32> selected;CropTextureToBounds(width,pixels.data(),crop,selected);pixels.swap(selected);
        width=crop.X1-crop.X0;height=crop.Y1-crop.Y0;
    }
    // Compute uploads native-detail texels on the scaled grid while a source
    // changes. Keep that grid for gradient sampling and downstream mip levels.
    const bool packedTop=cropped||frequentFallback;
    const u32 scaledWidth = width * scale, scaledHeight = height * scale;
    // The placeholder is keyed by source and scaling policy. A different
    // source or policy gets a fresh eligibility check.
    const auto unsupported = [&]() -> TextureResource* {
        if (!inserting && found->second->Promotion)
            found->second->Promotion->ExceedsLimits = true;
        return nullptr;
    };
    // Check the destination before allocating a CPU-expanded atlas or a
    // changing texture. Enhanced model buffers bind the full base level.
    if (scaledWidth>MaxTextureDimension || scaledHeight>MaxTextureDimension ||
        (!packedTop && scale>1 && VkDeviceSize(scaledWidth)*scaledHeight*sizeof(u32)>MaxTextureBufferBytes))
        return unsupported();
    if(scale>1&&packedTop)
    {
        std::vector<u32> scaled(size_t(width)*height*scale*scale);
        TextureScaleRunCPUFallback(outputFmt_RGB6A5,width,height,pixels.data(),scale,scaled.data(),frequentFallback);
        pixels.swap(scaled);
        if (sourceMipScaling) packedSource = std::move(scaled);
    }
    else if(scale>1)
    {
        bool transparent=false;
        binaryAlpha=TextureHasBinaryAlpha(width,height,pixels.data(),255,&transparent);
        gpuAlphaMips=!sourceMipScaling&&filtered&&TextureFilter.MipmapAlphaHandling&&binaryAlpha&&transparent&&
            (!TextureFilter.TopologyAwareMipHandling||!TextureMipShouldUseConservativeAtlasFallback(width,height,pixels.data()));
        // The alpha path retains packed and RGBA planes in one storage range.
        if (gpuAlphaMips && VkDeviceSize(scaledWidth)*scaledHeight*2*sizeof(u32)>MaxTextureBufferBytes)
            return unsupported();
        if(binaryAlpha&&transparent&&!legacyAlpha)
            TextureMipPadTransparentRGB(width,height,pixels.data(),QualityAlphaHandling);
    }
    auto texture = std::make_unique<TextureResource>();
    texture->FrequentChangeFallback=frequentFallback;
    bool hasTransparent=false;
    if(filtered&&(scale==1||packedTop))binaryAlpha=TextureHasBinaryAlpha(scaledWidth,scaledHeight,pixels.data(),31,&hasTransparent);
    texture->BinaryAlpha=binaryAlpha;
    if (!texture->Source.Capture(layout,TextureMemory->Texture,TextureMemory->Palette)) return nullptr;
    if (FrequentChangePolicy)
        texture->ContentHashes = reused ? shared.SourceHashes : SourceContentHashes(*TextureMemory, resourceKey);
    const u32 mipMinimum = RendererSettings::GetTextureFilterMipMinDimension(TextureFilter.MipDepth);
    if(filtered)texture->MipLevels=TextureMipmapLevelCount(scaledWidth,scaledHeight,mipMinimum);
    if(filtered&&(NativeMipFloor||sourceMipScaling)&&scale>1)texture->MipLevels=TextureNativeMipmapLevelCount(scaledWidth,scaledHeight,scale,mipMinimum);
    TexcacheMipChain alphaChain;
    if(filtered&&!sourceMipScaling&&(scale==1||packedTop)&&TextureFilter.MipmapAlphaHandling&&binaryAlpha&&hasTransparent)
    {
        std::vector<u32> preview(scaledWidth*scaledHeight);
        ConvertOutputBufferToPreviewRGBA8<outputFmt_RGB6A5>(scaledWidth,scaledHeight,pixels.data(),preview.data());
        const bool conservative=!cropped&&TextureFilter.TopologyAwareMipHandling&&
            TextureMipShouldUseConservativeAtlasFallback(scaledWidth,scaledHeight,preview.data());
        if(!conservative)
        {
            TextureMipPadTransparentRGB(scaledWidth,scaledHeight,preview.data(),QualityAlphaHandling);
            NativeTextureMipPolicy policy{mipMinimum,QualityAlphaHandling,NativeMipFloor};
            TextureMipBuildAlphaAwareChain(alphaChain,policy,scaledWidth,scaledHeight,scale,preview.data(),
                RGB6RepackPolicy::PreserveExpandedRGB6,outputFmt_RGB6A5,false);
            texture->MipLevels=u32(alphaChain.Levels.size());
        }
    }
    const u32 texels=TextureMipmapTexels(scaledWidth,scaledHeight,texture->MipLevels);
    // Promotion replaces an existing key: add its image texels, but do not
    // evict another key to reserve an extra entry for the same placeholder.
    const bool replacingFallback=!inserting&&found->second->FrequentChangeFallback;
    const u64 incomingTexels=texels-(replacingFallback?std::min(texels,found->second->Texels):0u);
    // Invalidation retires immutable content after both raster submissions
    // finish. The next upload can discard and overwrite a compatible image.
    auto spare = std::find_if(RecycledImages.begin(), RecycledImages.end(), [&](const TextureImage& image) {
        return image.Width == scaledWidth && image.Height == scaledHeight &&
               image.Filtered == filtered && image.MipLevels == texture->MipLevels;
    });
    if (spare != RecycledImages.end())
    {
        static_cast<TextureImage&>(*texture) = *spare;
        RecycledTexels -= spare->Texels;
        RecycledImages.erase(spare);
    }
    texture->Width = scaledWidth;
    texture->Height = scaledHeight;
    texture->Filtered = filtered;
    TrimTextureCache(incomingTexels,inserting);
    TextureUploadSettings upload;
    upload.Scale=packedTop?1:scale;upload.BinaryAlpha=binaryAlpha;upload.Algorithm=textureAlgorithm;upload.Alpha=textureAlpha;
    upload.PreserveTransparentRGB=!legacyAlpha;
    upload.CPUChain=alphaChain.Levels.empty()?nullptr:&alphaChain;upload.AlphaMips=gpuAlphaMips;
    upload.SourceMips=sourceMipScaling&&!gpuAlphaMips;
    upload.NativeMipPixels=packedSource.empty()?nullptr:packedSource.data();upload.SourceScale=scale;
    const auto allocate = [&] {
        return CreateImage(scaledWidth, scaledHeight, filtered ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R8G8B8A8_UINT,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | (filtered ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0),
            texture->Image, texture->Memory, texture->View, VK_IMAGE_VIEW_TYPE_2D_ARRAY, 1,
            texture->MipLevels, &texture->Slice);
    };
    if (!texture->Image)
    {
        const auto failures = TextureMemory->Images.Counters.Failures;
        if (!allocate())
        {
            DestroyTextureResource(*texture);
            // Only retry actual memory exhaustion, never a binding or format error.
            if (TextureMemory->Images.Counters.Failures == failures ||
                !TextureMemory->Images.Counters.FailedRequestBytes || !ReleaseUnusedTextures(true))
                return nullptr;
            ++TextureMemory->Stats.RecoveryRetries;
            if (!allocate())
            {
                DestroyTextureResource(*texture);
                return nullptr;
            }
        }
    }
    if (!UploadTexture(*texture, scaledWidth, scaledHeight, pixels.data(),upload))
    {
        DestroyTextureResource(*texture);
        return nullptr;
    }
    texture->LastUsedFrame = TextureMemory->Frame;
    if (batch && !filtered && scale == 1 && !cropped && !extended &&
        pixels.size() <= NativeDecodeBatch::Limit - batch->Texels)
    {
        batch->Texels += pixels.size();
        batch->Images.emplace(sourceKey, NativeDecodeBatch::Image{std::move(pixels), texture->ContentHashes});
    }
    texture->Texels = texels;
    if(replacingFallback)
    {
        TextureMemory->RetainedTexels-=found->second->Texels;
        DestroyTextureResource(*found->second);
    }
    TextureMemory->RetainedTexels += texture->Texels;
    ++TextureMemory->Stats.Uploads;
    if(frequentFallback)++TextureMemory->Stats.FrequentFallbackUploads;
    if(legacyAlpha&&TextureMemory->Stats.LegacyAlphaUploads++==0)
        Log(LogLevel::Info,"Vulkan: legacy unpadded texture alpha active\n");
    if (Context.GPUProfiling && upload.Scale > 1 && !TextureMemory->LoggedScaledUpload)
    {
        TextureMemory->LoggedScaledUpload = true;
        Log(LogLevel::Info, "Vulkan: texture scaled to %ux%u (%s)\n",
            scaledWidth, scaledHeight, VulkanNativeReconstruction::Name(upload.Algorithm));
    }
    if (Context.GPUProfiling && texture->MipLevels > 1 && !TextureMemory->Stats.MipUploads)
        Log(LogLevel::Info, "Vulkan: uploaded %ux%u texture with %u mip levels\n",
            scaledWidth, scaledHeight, texture->MipLevels);
    if(texture->MipLevels>1)++TextureMemory->Stats.MipUploads;
    if(!alphaChain.Levels.empty()&&TextureMemory->Stats.AlphaMipUploads++==0)
        Log(LogLevel::Info,"Vulkan: shared alpha-aware native-source mip chain active\n");
    if(gpuAlphaMips&&TextureMemory->Stats.AlphaMipUploads++==0)
        Log(LogLevel::Info,"Vulkan: GPU-resident alpha-aware scaled-source mip chain active\n");
    if(cropped&&TextureMemory->Stats.SubrectUploads++==0)
        Log(LogLevel::Info,"Vulkan: bounds-keyed atlas texture crop active\n");
    if(extended&&TextureMemory->Stats.MarginUploads++==0)
        Log(LogLevel::Info,"Vulkan: retained unused texture margin extension active\n");
    if(sourceMipScaling&&TextureMemory->Stats.SourceMipUploads++==0)
        Log(LogLevel::Info,"Vulkan: native-source mip scaling active\n");
    TextureResource* result = texture.get();
    TextureCache.insert_or_assign(key, std::move(texture));
    if(extended&&!TrimTextureMarginVariants(TextureMarginBase(key),TextureMemory->Frame))
        TextureMemory->OverBudgetMarginBases.insert(TextureMarginBase(key));
    return result;
}

void VulkanRenderer3D::ProcessTexturePromotions()
{
    if (!TextureMemory || !DeferredTextureScaling || !RequestedTextureScaling) return;
    auto queue = std::move(TextureMemory->PromotionQueue);
    TextureMemory->PromotionQueue.clear();
    std::vector<VulkanTextureCacheKey> retries;
    u32 attempts = 0;
    for (const auto& key : queue)
    {
        const auto found = TextureCache.find(key);
        if (found == TextureCache.end() || !found->second->Promotion || !found->second->Promotion->Queued) continue;
        auto& pending = *found->second->Promotion;
        const auto history=TextureMemory->ChangeHistory.find(u32(key.Resource));
        if(FrequentChangePolicy && history!=TextureMemory->ChangeHistory.end() &&
            history->second.IsHot(TextureMemory->Frame))
        {
            TextureMemory->PromotionQueue.push_back(key);
            continue;
        }
        // Settings can change while work is queued. Unused old variants stay
        // bounded by the normal cache budget and can be queued when used again.
        const u64 resource=key.Resource;
        constexpr u64 policyMask=~((1ull<<45)-1);
        const bool filtered=(resource&(1ull<<60))!=0;
        const auto alpha=RequestedTextureAlpha;
        if (pending.Scale != u32(std::min(RequestedScale,RendererSettings::MaxVulkanTextureScale))||(filtered&&!TextureFilter.Filtered())||
            (resource&policyMask)!=TextureResourcePolicy(pending.Scale,filtered,RequestedTextureAlgorithm,alpha))
        {
            pending.Queued = false;
            continue;
        }
        if (pending.RetryFrame > TextureMemory->Frame || attempts >= TexturePromotion::Budget)
        {
            TextureMemory->PromotionQueue.push_back(key);
            continue;
        }
        ++attempts;
        // Protect the placeholder during allocation/retention trimming. Failed
        // reconstruction leaves native fallback available through the ordinary
        // cache (including its normal eviction/rebuild rules).
        found->second->LastUsedFrame = TextureMemory->Frame;
        const u32 param = pending.RawParam, palette = pending.Palette, scale = pending.Scale;
        if (GetTexture(param, palette, scale, true,(key.Resource&(1ull<<60))!=0)) ++TextureMemory->Stats.Promotions;
        else
        {
            ++TextureMemory->Stats.FailedPromotions;
            // Reacquire after allocation and cache trimming.
            const auto current=TextureCache.find(key);
            if (current==TextureCache.end() || !current->second->Promotion) continue;
            auto& retry=*current->second->Promotion;
            if (retry.ExceedsLimits)
            {
                retry.Queued=false;
                continue;
            }
            retry.RetryFrame=TextureMemory->Frame+TexturePromotion::RetryDelay(++retry.Failures);
            retries.push_back(key);
        }
    }
    // Never let a rejected allocation monopolize the next frame's budget.
    auto& next = TextureMemory->PromotionQueue;
    next.insert(next.end(), retries.begin(), retries.end());
}

bool VulkanRenderer3D::PrepareTextures(std::vector<Variant>& variants, VulkanRenderer3D& textureSource)
{
    const auto& captures = textureSource.CaptureTextures;
    const bool captureReady = CaptureTextureSampling && captures.Scale == u32(RasterScale) && captures.Pixels.buffer;
    std::array<VkDescriptorBufferInfo, 2> captureBuffers {};
    if (captureReady)
    {
        std::copy(captures.Pages.begin(), captures.Pages.end(), static_cast<u32*>(CaptureTexturePages.Mapped));
        captureBuffers[0] = captures.Pixels;
        captureBuffers[1] = {CaptureTexturePages.Handle, 0, CaptureTexturePages.Size};
    }

    std::vector<VkDescriptorImageInfo> imageInfos(variants.size());
    std::vector<VkWriteDescriptorSet> writes(variants.size());
    textureSource.CollectTextureUploads = true;
    bool complete = true;
    for (u32 i = 0; i < variants.size(); i++)
    {
        Variant& variant = variants[i];
        variant.CaptureTexture = UsesCaptureTexture(variant,textureSource);
        const u32 effectiveClamp = (FilteredTextures() && !variant.CaptureTexture && !variant.ForceNearest)
            ? variant.ClampWrapMask : 0u;
        const u32 wrapS = ((variant.TexParam >> 16) & 1) & ~(effectiveClamp & 1u);
        const u32 wrapT = ((variant.TexParam >> 17) & 1) & ~((effectiveClamp >> 1) & 1u);
        const u32 mirrorS = (variant.TexParam >> 18) & 1;
        const u32 mirrorT = (variant.TexParam >> 19) & 1;
        const u32 sampler=(wrapS?(mirrorS?2:1):0)+(wrapT?(mirrorT?2:1):0)*3;
        variant.Sampler=FilteredTextures()&&(variant.CaptureTexture||variant.ForceNearest)?
            NearestTextureSamplers[sampler]:TextureSamplers[sampler];
        if (variant.UsesTexture&&!variant.Reconstructed)
        {
            // A partially retained capture must keep its physical subpixel
            // phase and native-page fallback; never run it through artwork scaling.
            const u32 textureScale = RequestedTextureScaling && RasterScale > 1 && !variant.Native2D && !variant.CaptureTexture && variant.BlendMode != 4
                ? u32(std::min(RasterScale,RendererSettings::MaxVulkanTextureScale)) : 1;
            const bool filtered=FilteredTextures()&&!variant.CaptureTexture&&variant.BlendMode!=4;
            const auto acquire = [&](u32 scale) {
                return textureSource.GetTexture(variant.TexParam, variant.TexPalette, scale, false,
                    filtered, &variant.SamplingBounds, variant.ArtworkSheet);
            };
            variant.Texture = acquire(textureScale);
            // Native detail uses the same normalized UVs and sampler format.
            if (!variant.Texture && textureScale>1)
                variant.Texture = acquire(1);
            if (!variant.Texture)
            {
                complete = false;
                break;
            }
            if (variant.ArtworkSheet)
            {
                const bool borrowed = variant.Texture->Width == variant.Width &&
                    variant.Texture->Height == TextureHeight(variant.ArtworkSheet);
                variant.Height = TextureHeight(borrowed ? variant.ArtworkSheet : variant.TexParam);
            }
        }
        imageInfos[i] = {variant.Sampler, variant.Texture ? variant.Texture->View : DummyIntegerView,
                         VK_IMAGE_LAYOUT_GENERAL};
        writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, RasterTextureSets[i], 0,
            0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &imageInfos[i], nullptr, nullptr};
        if (variant.CaptureTexture)
        {
            for (u32 binding = 0; binding < captureBuffers.size(); ++binding)
                writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, RasterTextureSets[i], binding + 1,
                    0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &captureBuffers[binding], nullptr});
        }
    }
    // Even a failed lookup may have populated earlier cache entries. Submit
    // their copies on the raster queue before any consumer can sample them.
    textureSource.CollectTextureUploads = false;
    if (!textureSource.FlushTextureUploads() || !complete) return false;
    if (!writes.empty())
        vkUpdateDescriptorSets(Context.GetDevice(), writes.size(), writes.data(), 0, nullptr);
    return true;
}

VulkanRenderer3D::TextureResource* VulkanRenderer3D::GetMovieTexture(const MoviePicture& p, u32 scale, bool filtered)
{
    // Both the current and the previous decoded RAM picture can be sampled in
    // a single raster. Keep their descriptors valid throughout the submission.
    const u32 frame=GPU.NDS.NumFrames, w=p.width*scale, h=p.height*scale;
    const size_t count=size_t(p.width)*p.height;
    static const bool trace=std::getenv("MELONDS_MOVIE_TRACE")!=nullptr;
    MovieTexture* slot=nullptr;
    for (auto& entry:MovieTextures) {
        const auto& t=entry.Texture;
        if (entry.Mode==MovieScaler && t.Width==w && t.Height==h && t.Filtered==filtered &&
            entry.Pixels.size()==count && std::equal(entry.Pixels.begin(),entry.Pixels.end(),p.pixels) &&
            (p.rgba888 ? entry.Color.size()==count && std::equal(entry.Color.begin(),entry.Color.end(),p.rgba888)
                       : entry.Color.empty())) {
            if (trace && entry.LastFrame!=frame)
                std::fprintf(stderr,"movie-scale polygon %u %ux%u %llu reuse\n",frame,p.width,p.height,(unsigned long long)p.generation);
            entry.LastFrame=frame;
            return &entry.Texture;
        }
        if (!slot || entry.Pixels.empty() || (entry.LastFrame<slot->LastFrame && !slot->Pixels.empty())) slot=&entry;
    }
    if (!slot->Pixels.empty() && slot->LastFrame==frame) return nullptr;
    auto& texture=slot->Texture;
    if (texture.Image && (texture.Width!=w || texture.Height!=h || texture.Filtered!=filtered))
        DestroyTextureResource(texture);
    slot->Pixels.clear();
    texture.Width=w; texture.Height=h; texture.Filtered=filtered;
    std::vector<u32> rgba(count);
    for (size_t i=0;i<count;++i) {
        const u32 c=p.pixels[i];
        const u32 rgb=((c&31)<<3)|((c&0x3e0)<<6)|((c&0x7c00)<<9);
        rgba[i]=p.rgba888 ? p.rgba888[i] : rgb|((rgb>>5)&0x070707)|((c&0x8000)?0xff000000u:0u);
    }
    TextureUploadSettings upload;
    upload.Scale=scale;
    upload.Algorithm=RendererSettings::CutsceneAlgorithm(MovieScaler);
    if ((!texture.Image && !CreateImage(w,h,filtered?VK_FORMAT_R8G8B8A8_UNORM:VK_FORMAT_R8G8B8A8_UINT,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT,texture.Image,texture.Memory,texture.View,VK_IMAGE_VIEW_TYPE_2D_ARRAY,1,1)) ||
        !UploadTexture(texture,w,h,rgba.data(),upload)) {
        DestroyTextureResource(texture);
        return nullptr;
    }
    slot->Pixels.assign(p.pixels,p.pixels+count);
    if (p.rgba888) slot->Color = std::move(rgba);
    else slot->Color.clear();
    slot->Mode=MovieScaler; slot->LastFrame=frame;
    if (trace) std::fprintf(stderr,"movie-scale polygon %u %ux%u %llu build\n",frame,p.width,p.height,(unsigned long long)p.generation);
    return &texture;
}

void VulkanRenderer3D::ResetTextureCache()
{
    if (!WaitForTextureUpload()) return;
    TextureUploadFailed = false;
    ResetTextureReconstruction();
    for (auto& m : MovieTextures) {
        DestroyTextureResource(m.Texture);
        m.Pixels.clear();
    }
    Native2DDraws=0;
    for (auto& [key, texture] : TextureCache)
    {
        (void)key;
        DestroyTextureResource(*texture);
    }
    TextureCache.clear();
    for (auto& image : RecycledImages) DestroyTextureResource(image);
    RecycledImages.clear();
    RecycledTexels = 0;
    TextureMemory.reset();
}

void VulkanRenderer3D::DestroyTextureResource(TextureImage& texture)
{
    if (texture.Image && std::find(TextureUploadImages.begin(), TextureUploadImages.end(),
                                   texture.Image) != TextureUploadImages.end())
    {
        FlushTextureUploads();
        if (!WaitForTextureUpload()) return;
    }
    if (texture.View) vkDestroyImageView(Context.GetDevice(),texture.View,nullptr);
    if (texture.Image) vkDestroyImage(Context.GetDevice(),texture.Image,nullptr);
    if (texture.Slice.Bytes)
    {
        TextureMemory->Images.Release(Context.GetDevice(), texture.Memory, texture.Slice);
        texture.Slice = {};
    }
    else if (texture.Memory) vkFreeMemory(Context.GetDevice(),texture.Memory,nullptr);
    texture.View = VK_NULL_HANDLE;
    texture.Image = VK_NULL_HANDLE;
    texture.Memory = VK_NULL_HANDLE;
}

void VulkanRenderer3D::InvalidateTextureSources()
{
    std::unordered_set<u32> invalidated;
    std::unordered_map<u64,std::array<u64,3>> content;
    for (auto it = TextureCache.begin(); it != TextureCache.end();)
    {
        // A pending promotion must be requalified against the current source.
        // Only completed images can be reactivated by their original palette.
        const bool retainSource = !it->second->Promotion && !it->first.Palette.empty() &&
            (!it->first.Texels.empty() || it->second->Source.MatchesTexture(TextureMemory->Texture));
        if ((retainSource && it->second->InactiveSource) ||
            it->second->Source.Matches(TextureMemory->Texture,TextureMemory->Palette)) { ++it; continue; }
        const u32 base=u32(it->first.Resource);
        bool sourceChanged=false;
        if(FrequentChangePolicy && !it->second->InactiveSource)
        {
            const u64 source=it->first.Resource&((1ull<<45)-1);
            auto [hash,inserted]=content.try_emplace(source);
            if(inserted)hash->second=SourceContentHashes(*TextureMemory,source);
            sourceChanged=it->second->ContentHashes!=hash->second;
        }
        if(sourceChanged && invalidated.insert(base).second)
        {
            auto& history=TextureMemory->ChangeHistory;
            if(!history.count(base) && history.size()>=std::max(1u,CacheLimits.Entries))
            {
                auto oldest=std::min_element(history.begin(),history.end(),[](const auto& a,const auto& b){
                    return a.second.LastInvalidationFrame<b.second.LastInvalidationFrame;});
                history.erase(oldest);
            }
            auto& entry=history[base];
            entry.RecordInvalidation(TextureMemory->Frame);
            // Animated artwork may be overwritten between uses and uploaded
            // again with identical bytes. Such entries never get a stable
            // second cache hit for promotion. Recognize consecutive returns
            // of the same source, as GL does on a secondary-cache hit.
            // This only changes quality selection, never cache identity.
            const u64 source=it->first.Resource&((1ull<<45)-1);
            if (entry.LastSource==source && entry.LastRetired==it->second->ContentHashes)
                entry.SecondaryCacheReuseSeen=true;
            entry.LastSource=source;
            entry.LastRetired=it->second->ContentHashes;
        }
        if (!it->second->InactiveSource) ++TextureMemory->Stats.Invalidations;
        if (retainSource)
        {
            it->second->InactiveSource = true;
            ++it;
            continue;
        }
        TextureMemory->RetainedTexels -= it->second->Texels;
        if (it->second->Image)
        {
            RecycledImages.push_back(*it->second);
            RecycledImages.back().RetiredFrame = TextureMemory->Frame;
            RecycledTexels += it->second->Texels;
        }
        it = TextureCache.erase(it);
    }
}

u32 VulkanRenderer3D::CountTextureMarginVariants(u64 base)const
{
    u32 count=0;
    for(const auto& [key,texture]:TextureCache)count+=TextureMarginBase(key)==base;
    return count;
}

bool VulkanRenderer3D::TrimTextureMarginVariants(u64 base,u64 keepFrame)
{
    u32 count=CountTextureMarginVariants(base);
    while(count>TextureMarginChurnEntry::VariantsPerBase)
    {
        auto oldest=TextureCache.end();
        for(auto it=TextureCache.begin();it!=TextureCache.end();++it)
        {
            if(TextureMarginBase(it->first)!=base||it->second->LastUsedFrame>=keepFrame)continue;
            if(oldest==TextureCache.end()||it->second->LastUsedFrame<oldest->second->LastUsedFrame)oldest=it;
        }
        // Never retire a product referenced by this frame or the previous
        // frame's reusable working set at the start-of-frame trim.
        if(oldest==TextureCache.end())return false;
        TextureMemory->RetainedTexels-=oldest->second->Texels;
        ++TextureMemory->Stats.Evictions;
        DestroyTextureResource(*oldest->second);
        TextureCache.erase(oldest);--count;
    }
    return true;
}

// Called after the previous raster has completed. During preparation, hits
// and promotions are pinned by LastUsedFrame before any new allocations.
bool VulkanRenderer3D::ReleaseUnusedTextures(bool pressure)
{
    const auto frame = TextureMemory->Frame;
    const auto& counters = TextureMemory->Images.Counters;
    const auto before = counters.Used;
    const auto reserved = counters.Reserved;
    auto first = std::remove_if(RecycledImages.begin(), RecycledImages.end(), [&](TextureImage& spare) {
        if (!pressure && !TextureIsCold(spare.RetiredFrame, frame, frame)) return false;
        RecycledTexels -= spare.Texels;
        DestroyTextureResource(spare);
        return true;
    });
    RecycledImages.erase(first, RecycledImages.end());
    if (pressure && reserved - counters.Reserved < counters.FailedRequestBytes)
    {
        // A stranded range in a partially occupied block can also satisfy
        // the retry. Keep the previous frame and outstanding promotions.
        for (auto it = TextureCache.begin(); it != TextureCache.end();)
        {
            auto& image = *it->second;
            if (!image.Image || image.LastUsedFrame >= frame - 1) { ++it; continue; }
            TextureMemory->RetainedTexels -= image.Texels;
            DestroyTextureResource(image);
            it = TextureCache.erase(it);
            ++TextureMemory->Stats.Evictions;
            if (reserved - counters.Reserved >= counters.FailedRequestBytes) break;
        }
    }
    return counters.Used < before;
}

void VulkanRenderer3D::TrimTextureCache(u64 incomingTexels, bool inserting)
{
    while (!RecycledImages.empty() &&
           (TextureCache.size() + RecycledImages.size() + u32(inserting) > CacheLimits.Entries ||
            TextureMemory->RetainedTexels + RecycledTexels + incomingTexels > CacheLimits.Texels))
    {
        auto& spare = RecycledImages.back();
        RecycledTexels -= spare.Texels;
        DestroyTextureResource(spare);
        RecycledImages.pop_back();
    }
    while (TextureMemory && (TextureCache.size() + u32(inserting) > CacheLimits.Entries ||
           TextureMemory->RetainedTexels + incomingTexels > CacheLimits.Texels))
    {
        auto oldest = TextureCache.end();
        for (auto it = TextureCache.begin(); it != TextureCache.end(); ++it)
        {
            if (it->second->LastUsedFrame >= TextureMemory->Frame) continue;
            if (oldest == TextureCache.end() || it->second->LastUsedFrame < oldest->second->LastUsedFrame) oldest = it;
        }
        // A frame's live working set may exceed the retention budget. Never
        // retire an image already referenced by its prepared command stream.
        if (oldest == TextureCache.end()) break;
        TextureMemory->RetainedTexels -= oldest->second->Texels;
        ++TextureMemory->Stats.Evictions;
        DestroyTextureResource(*oldest->second);
        TextureCache.erase(oldest);
    }
}

VulkanRenderer3D::TextureCacheStats VulkanRenderer3D::GetTextureCacheStats() const
{
    auto stats = TextureMemory ? TextureMemory->Stats : TextureCacheStats{};
    if (TextureMemory) stats.ImageMemory = TextureMemory->Images.Counters;
    stats.Entries = u32(TextureCache.size());
    stats.RecycledTexels = RecycledTexels;
    stats.ChangeHistories=TextureMemory?u32(TextureMemory->ChangeHistory.size()):0;
    for (const auto& [key, texture] : TextureCache)
    {
        stats.FrequentFallbackEntries+=texture->FrequentChangeFallback;
        stats.PendingPromotions+=bool(texture->Promotion);
    }
    stats.RetainedTexels = TextureMemory ? TextureMemory->RetainedTexels : 0;
    stats.Native2DDraws=Native2DDraws+(ScaledRaster?ScaledRaster->Native2DDraws:0);
    stats.ReconstructionUploads=ReconstructionUploads;stats.ReconstructionHits=ReconstructionHits;
    for(const auto& entry:ReconstructionTextures)stats.ReconstructionRetainedTexels+=entry->Texture.Texels;
    return stats;
}

u64 VulkanRenderer3D::CurrentTextureFrame()const
{
    return TextureMemory?TextureMemory->Frame:1;
}

void VulkanRenderer3D::PrepareBitmapClear()
{
    auto* output = static_cast<u32*>(ClearUploadBuffer.Mapped);
    u32* colorOutput = output;
    u32* depthOutput = output + 256 * 256;
    for (u32 i = 0; i < 256 * 256; i++)
    {
        const u16 colorValue = GPU.ReadVRAMFlat_Texture<u16>(0x40000 + i * 2);
        const u16 depthValue = GPU.ReadVRAMFlat_Texture<u16>(0x60000 + i * 2);
        u32 red = (colorValue << 1) & 0x3E;
        u32 green = (colorValue >> 4) & 0x3E;
        u32 blue = (colorValue >> 9) & 0x3E;
        if (red) red++;
        if (green) green++;
        if (blue) blue++;
        const u32 alpha = (colorValue & 0x8000) ? 0x1F : 0;
        colorOutput[i] = red | (green << 8) | (blue << 16) | (alpha << 24);
        depthOutput[i] = ((depthValue & 0x7FFF) * 0x200) + 0x1FF |
                         ((depthValue & 0x8000) << 9);
    }
}

bool VulkanRenderer3D::SubmitFrame(bool bitmapClear, const VulkanRenderer3D& owner)
{
    MetaUniform meta = {};
    meta.NumPolygons = FramePolygonCount;
    meta.NumVariants = FrameVariants.size();
    meta.AlphaRef = GPU3D.RenderAlphaRef;
    meta.DispCnt = GPU3D.RenderDispCnt;
    meta.SetupCount = FrameSetupIndexCount;
    meta.HighPrecisionUV = RasterScale > 1 && HighPrecisionTexcoords;
    meta.UseWBuffer = FrameWBuffer;
    meta.SSAOStrength = SSAOStrength;
    {
        u32 red = (GPU3D.RenderClearAttr1 << 1) & 0x3E;
        u32 green = (GPU3D.RenderClearAttr1 >> 4) & 0x3E;
        u32 blue = (GPU3D.RenderClearAttr1 >> 9) & 0x3E;
        if (red) red++;
        if (green) green++;
        if (blue) blue++;
        meta.ClearColor = red | (green << 8) | (blue << 16) |
                          (((GPU3D.RenderClearAttr1 >> 16) & 0x1F) << 24);
        meta.ClearDepth = ((GPU3D.RenderClearAttr2 & 0x7FFF) * 0x200) + 0x1FF;
        meta.ClearAttr = GPU3D.RenderClearAttr1 & 0x3F008000;
        meta.ClearBitmapOffset[0] = float((GPU3D.RenderClearAttr2 >> 16) & 0xFF) / 256.0f;
        meta.ClearBitmapOffset[1] = float((GPU3D.RenderClearAttr2 >> 24) & 0xFF) / 256.0f;
    }
    for (u32 i = 0; i < 32; i++)
    {
        const u32 color = GPU3D.RenderToonTable[i];
        u32 red = (color << 1) & 0x3E;
        u32 green = (color >> 4) & 0x3E;
        u32 blue = (color >> 9) & 0x3E;
        if (red) red++;
        if (green) green++;
        if (blue) blue++;
        meta.ToonTable[i][0] = red | (green << 8) | (blue << 16);
    }
    for (u32 i = 0; i < 34; i++)
        meta.ToonTable[i][1] = GPU3D.RenderFogDensityTable[i];
    for (u32 i = 0; i < 8; i++)
    {
        const u32 color = GPU3D.RenderEdgeTable[i];
        u32 red = (color << 1) & 0x3E;
        u32 green = (color >> 4) & 0x3E;
        u32 blue = (color >> 9) & 0x3E;
        if (red) red++;
        if (green) green++;
        if (blue) blue++;
        meta.ToonTable[i][2] = red | (green << 8) | (blue << 16);
    }
    meta.FogOffset = GPU3D.RenderFogOffset;
    meta.FogShift = GPU3D.RenderFogShift;
    {
        const u32 color = GPU3D.RenderFogColor;
        u32 red = (color << 1) & 0x3E;
        u32 green = (color >> 4) & 0x3E;
        u32 blue = (color >> 9) & 0x3E;
        if (red) red++;
        if (green) green++;
        if (blue) blue++;
        meta.FogColor = red | (green << 8) | (blue << 16) |
                        (((color >> 16) & 0x1F) << 24);
    }
    std::memcpy(MetaBuffer.Mapped, &meta, sizeof(meta));

    if (!BeginCommands())
        return false;

    VkMemoryBarrier hostWriteBarrier = {};
    hostWriteBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    hostWriteBarrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    hostWriteBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                     VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(CommandBuffer, VK_PIPELINE_STAGE_HOST_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &hostWriteBarrier, 0, nullptr, 0, nullptr);

    RecordScratchInitialization();

    if (CaptureTextureSampling &&
        std::any_of(FrameVariants.begin(), FrameVariants.end(), [](const auto& variant) { return variant.CaptureTexture; }))
    {
        const VkMemoryBarrier capturesReady {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
        vkCmdPipelineBarrier(CommandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &capturesReady, 0, nullptr, 0, nullptr);
    }

    const bool uploadClear = bitmapClear || ClearImageLayouts[0] == VK_IMAGE_LAYOUT_UNDEFINED;
    if (uploadClear)
    {
        for (u32 i = 0; i < 2; i++)
        {
            VkImageMemoryBarrier toTransfer = {};
            toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            toTransfer.srcAccessMask = ClearImageLayouts[i] == VK_IMAGE_LAYOUT_UNDEFINED ? 0 :
                                       VK_ACCESS_SHADER_READ_BIT;
            toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            toTransfer.oldLayout = ClearImageLayouts[i];
            toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toTransfer.image = ClearImages[i];
            toTransfer.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            toTransfer.subresourceRange.levelCount = 1;
            toTransfer.subresourceRange.layerCount = 1;
            vkCmdPipelineBarrier(CommandBuffer,
                ClearImageLayouts[i] == VK_IMAGE_LAYOUT_UNDEFINED ?
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toTransfer);

            VkBufferImageCopy upload = {};
            upload.bufferOffset = i * 256 * 256 * sizeof(u32);
            upload.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            upload.imageSubresource.layerCount = 1;
            upload.imageExtent = {256, 256, 1};
            vkCmdCopyBufferToImage(CommandBuffer, ClearUploadBuffer.Handle, ClearImages[i],
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &upload);

            VkImageMemoryBarrier toSample = toTransfer;
            toSample.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            toSample.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            toSample.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            toSample.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            vkCmdPipelineBarrier(CommandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr,
                                 0, nullptr, 1, &toSample);
        }
    }

    const bool initializeDummy = DummyImageLayout == VK_IMAGE_LAYOUT_UNDEFINED;
    if (initializeDummy)
    {
        VkImageMemoryBarrier toSample = {};
        toSample.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toSample.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        toSample.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toSample.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        toSample.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toSample.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toSample.image = DummyIntegerImage;
        toSample.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        toSample.subresourceRange.levelCount = 1;
        toSample.subresourceRange.layerCount = 1;
        vkCmdPipelineBarrier(CommandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &toSample);
    }

    VkPipelineStageFlags previousStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    VkAccessFlags previousAccess = 0;
    if (ColorLayout != VK_IMAGE_LAYOUT_UNDEFINED)
    {
        const bool transferred = ColorLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        previousStage = transferred ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        previousAccess = transferred ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_SHADER_READ_BIT;
    }
    RecordColorBarrier(ColorLayout, previousStage, previousAccess, VK_IMAGE_LAYOUT_GENERAL,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);

    const VkDescriptorSet baseSets[] = {RasterBufferSet, UniformSet};
    vkCmdBindPipeline(CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, ClearCoarseBinPipeline);
    vkCmdBindDescriptorSets(CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                            BasePipelineLayout, 0, 2, baseSets, 0, nullptr);
    vkCmdDispatch(CommandBuffer, Layout.TilesPerLine() * Layout.TileLines() / Layout.ClearBinLocalSize, 1, 1);

    VkMemoryBarrier computeBarrier = {};
    computeBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    computeBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    computeBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(CommandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &computeBarrier,
                         0, nullptr, 0, nullptr);

    if (FrameYSpanCount > 0)
    {
        vkCmdBindPipeline(CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                          ClearIndirectWorkPipeline);
        vkCmdBindDescriptorSets(CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                BasePipelineLayout, 0, 2, baseSets, 0, nullptr);
        vkCmdDispatch(CommandBuffer, (FrameVariants.size() + 31) / 32, 1, 1);

        const VkDescriptorSet spanSets[] = {SpanBufferSet, UniformSet, SpanImageSet};
        vkCmdBindPipeline(CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                          InterpSpanPipelines[FrameWBuffer ? 1 : 0]);
        vkCmdBindDescriptorSets(CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                SpanPipelineLayout, 0, 3, spanSets, 0, nullptr);
        vkCmdDispatch(CommandBuffer, (FrameSetupIndexCount + 31) / 32, 1, 1);
        vkCmdPipelineBarrier(CommandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &computeBarrier,
                             0, nullptr, 0, nullptr);

        vkCmdBindPipeline(CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                          BinPipeline);
        vkCmdBindDescriptorSets(CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                BasePipelineLayout, 0, 2, baseSets, 0, nullptr);
        vkCmdDispatch(CommandBuffer, (FramePolygonCount + 31) / 32,
                      Layout.Width / Layout.CoarseWidth(), Layout.Height / Layout.CoarseHeight());
        vkCmdPipelineBarrier(CommandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &computeBarrier,
                             0, nullptr, 0, nullptr);

        vkCmdBindPipeline(CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                          WorkOffsetPipeline);
        vkCmdDispatch(CommandBuffer, (FrameVariants.size() + 31) / 32, 1, 1);

        VkMemoryBarrier indirectBarrier = computeBarrier;
        indirectBarrier.dstAccessMask |= VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
        vkCmdPipelineBarrier(CommandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                 VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                             0, 1, &indirectBarrier, 0, nullptr, 0, nullptr);

        vkCmdBindPipeline(CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                          SortWorkPipeline);
        vkCmdDispatchIndirect(CommandBuffer, BinResultBuffer.Handle,
                              offsetof(RasterBinResultHeader, SortWorkWorkCount));
        vkCmdPipelineBarrier(CommandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                 VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                             0, 1, &indirectBarrier, 0, nullptr, 0, nullptr);

        const bool highlight = (GPU3D.RenderDispCnt & (1 << 1)) != 0;
        struct RasterPushConstants
        {
            u32 Variant;
            u32 ReconstructionTexelScale;
            float InverseTextureSize[2];
            u32 CaptureTextureParameters;
        };
        static_assert(sizeof(RasterPushConstants) == 20);
        for (u32 i = 0; i < FrameVariants.size(); i++)
        {
            const Variant& variant = FrameVariants[i];
            const u32 depth = FrameWBuffer ? 1 : 0;
            VkPipeline rasterPipeline = UntexturedPipelines[depth];
            if (variant.BlendMode == 4)
                rasterPipeline = ShadowPipelines[depth];
            else if (variant.UsesTexture)
            {
                // Decal, modulate, toon and highlight each have Z/W variants.
                const u32 mode = variant.BlendMode == 0 ? 1 :
                    variant.BlendMode == 2 ? (highlight ? 3 : 2) : 0;
                const auto& pipelines = variant.CaptureTexture ? CaptureTexturePipelines : TexturedPipelines;
                rasterPipeline = pipelines[2 * mode + depth];
            }
            else if (variant.BlendMode == 2)
                rasterPipeline = UntexturedPipelines[(highlight ? 4 : 2) + depth];

            RasterPushConstants constants = {};
            constants.Variant = i;
            constants.ReconstructionTexelScale=variant.Reconstructed&&!FilteredTextures()?
                std::min(RasterScale,RendererSettings::MaxVulkanTextureScale):0;
            constants.InverseTextureSize[0] = 1.0f / variant.Width;
            constants.InverseTextureSize[1] = 1.0f / variant.Height;
            if(FilteredTextures()&&TextureFilter.BinaryAlphaHandling&&variant.Texture&&variant.Texture->BinaryAlpha)
                constants.CaptureTextureParameters=1;
            if (variant.CaptureTexture)
            {
                // DS wrapping occupies the low bits; the upper bits hold
                // the base native texel address.
                const u32 wrap = (variant.TexParam >> 16) & 15;
                const u32 base = (variant.TexParam & 0xFFFF) * 8 / sizeof(u16);
                constants.CaptureTextureParameters = (wrap << VulkanCaptureTextureSource::WrapShift) |
                    (base << VulkanCaptureTextureSource::BaseShift);
            }
            vkCmdBindPipeline(CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, rasterPipeline);
            const VkDescriptorSet rasterSets[] = {
                RasterBufferSet, UniformSet, RasterTextureSets[i]};
            vkCmdBindDescriptorSets(CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                    RasterPipelineLayout, 0, 3, rasterSets, 0, nullptr);
            vkCmdPushConstants(CommandBuffer, RasterPipelineLayout,
                               VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
            vkCmdDispatchIndirect(CommandBuffer, BinResultBuffer.Handle, i * 16);
        }
        vkCmdPipelineBarrier(CommandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &computeBarrier,
                             0, nullptr, 0, nullptr);
    }

    const VkDescriptorSet clearSets[] = {RasterBufferSet, UniformSet, ClearTextureSet};
    vkCmdBindPipeline(CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                      DepthBlendPipelines[FrameWBuffer ? 1 : 0]);
    vkCmdBindDescriptorSets(CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                            ClearPipelineLayout, 0, 3, clearSets, 0, nullptr);
    vkCmdDispatch(CommandBuffer, Layout.TilesPerLine(), Layout.TileLines(), 1);
    vkCmdPipelineBarrier(CommandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &computeBarrier,
                         0, nullptr, 0, nullptr);

    u32 finalPass = 0;
    if (ForceDSAntiAliasing || (GPU3D.RenderDispCnt & (1 << 4))) finalPass |= 4;
    if (GPU3D.RenderDispCnt & (1 << 7)) finalPass |= 2;
    if (GPU3D.RenderDispCnt & (1 << 5)) finalPass |= 1;
    const VkDescriptorSet outputSets[] = {RasterBufferSet, UniformSet, OutputImageSet};
    vkCmdBindPipeline(CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                      FinalPassPipelines[finalPass]);
    vkCmdBindDescriptorSets(CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                            OutputPipelineLayout, 0, 3, outputSets, 0, nullptr);
    vkCmdDispatch(CommandBuffer, Layout.Width / 32, Layout.Height, 1);
    // Enhanced rows can switch to CPU/capture consumers during scanout. Keep
    // their exact native copy ahead of the child even with GPU presentation.
    const bool readback = owner.EagerReadbackAllowed && RasterScale == 1 &&
        (!owner.NativePresentationEnabled || owner.RequestedScale > 1);
    const VkImageLayout copyLayout = readback ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
                                               : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    RecordColorBarrier(VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_SHADER_WRITE_BIT, copyLayout,
                       readback ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       readback ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_SHADER_READ_BIT);
    if (readback)
        RecordColorReadback();
    const auto finalLayout=owner.NativePresentationEnabled||owner.NativeRasterSampled?VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:copyLayout;
    if(finalLayout!=copyLayout)
        RecordColorBarrier(copyLayout,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_READ_BIT,
            finalLayout,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT);

    // Both rasters finish input preparation before either is submitted. Their
    // descriptors and writable buffers are separate, and shared textures stay
    // pinned by this frame's cache usage until both submissions retire. GPU
    // consumers follow on the same queue; CPU readers wait in EnsureReadback.
    const bool deferWait = owner.NativePresentationEnabled || owner.ScaledRaster;
    if (!SubmitCommands(deferWait))
        return false;
    if (deferWait) ++RasterStats.Deferred;
    ScratchNeedsClear = false;
    XSpansNeedClear = false;
    if (uploadClear)
        ClearImageLayouts[0] = ClearImageLayouts[1] = VK_IMAGE_LAYOUT_GENERAL;
    if (initializeDummy)
        DummyImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    ColorLayout = finalLayout;
    ReadbackReady = readback;
    return true;
}

void VulkanRenderer3D::RecordColorBarrier(VkImageLayout oldLayout, VkPipelineStageFlags sourceStage,
                                          VkAccessFlags sourceAccess, VkImageLayout newLayout,
                                          VkPipelineStageFlags destStage, VkAccessFlags destAccess)
{
    VkImageMemoryBarrier barrier {};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcAccessMask = sourceAccess;
    barrier.dstAccessMask = destAccess;
    barrier.oldLayout = oldLayout;
    barrier.newLayout = newLayout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    std::array<VkImageMemoryBarrier, std::tuple_size_v<decltype(Outputs)>> barriers;
    for (u32 i = 0; i < OutputCount(); ++i)
    {
        barriers[i] = barrier;
        barriers[i].image = Outputs[i].Image;
    }
    vkCmdPipelineBarrier(CommandBuffer, sourceStage, destStage, 0, 0, nullptr, 0, nullptr, OutputCount(), barriers.data());
}

void VulkanRenderer3D::RecordColorReadback()
{
    ++RasterStats.ReadbackCopies;
    VkBufferImageCopy copy {};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {NativeWidth*u32(RasterScale),NativeHeight*u32(RasterScale),1};
    vkCmdCopyImageToBuffer(CommandBuffer, Outputs[OutputIndex(true, true)].Image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           Readback.Handle, 1, &copy);
    const VkMemoryBarrier barrier {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(CommandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &barrier, 0, nullptr, 0, nullptr);
}

bool VulkanRenderer3D::BeginCommands()
{
    if (SubmissionPending || vkResetCommandBuffer(CommandBuffer, 0) != VK_SUCCESS)
        return false;
    VkCommandBufferBeginInfo begin {};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    return vkBeginCommandBuffer(CommandBuffer, &begin) == VK_SUCCESS;
}

bool VulkanRenderer3D::SubmitCommands(bool deferWait)
{
    const auto device = Context.GetDevice();
    VkResult result = vkEndCommandBuffer(CommandBuffer);
    if (result != VK_SUCCESS)
        return false;

    result = vkResetFences(device, 1, &Fence);
    if (result != VK_SUCCESS)
        return false;

    VkSubmitInfo submitInfo = {};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &CommandBuffer;
    result = vkQueueSubmit(Context.GetQueue(), 1, &submitInfo, Fence);
    if (result != VK_SUCCESS)
        return false;

    SubmissionPending = true;
    return deferWait || WaitForSubmission();
}

bool VulkanRenderer3D::WaitForSubmission()
{
    if (!SubmissionPending)
        return true;
    if (vkWaitForFences(Context.GetDevice(), 1, &Fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS)
        return false;
    SubmissionPending = false;
    return true;
}

bool VulkanRenderer3D::WaitForRendering()
{
    return WaitForSubmission() && WaitForTextureUpload() &&
        (!NativeLighting || (NativeLighting->WaitForSubmission() && NativeLighting->WaitForTextureUpload())) &&
        (!ScaledRaster || (ScaledRaster->WaitForSubmission() && ScaledRaster->WaitForTextureUpload()));
}

bool VulkanRenderer3D::EnsureTextureUploadCommands()
{
    const auto device=Context.GetDevice();
    if (!TextureUploadCommand)
    {
        const VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,
            Context.GetCommandPool(),VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
        if (vkAllocateCommandBuffers(device,&info,&TextureUploadCommand)!=VK_SUCCESS) return false;
    }
    if (!TextureUploadFence)
    {
        const VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (vkCreateFence(device,&info,nullptr,&TextureUploadFence)!=VK_SUCCESS) return false;
    }
    return true;
}

bool VulkanRenderer3D::FlushTextureUploads()
{
    if (TextureUploadPending || TextureUploadImages.empty()) return !TextureUploadFailed;
    VkSubmitInfo info {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.commandBufferCount = 1;
    info.pCommandBuffers = &TextureUploadCommand;
    TextureUploadBytes = 0;
    BatchHasScaler = BatchHasMips = false;
    if (vkEndCommandBuffer(TextureUploadCommand) != VK_SUCCESS ||
        vkResetFences(Context.GetDevice(), 1, &TextureUploadFence) != VK_SUCCESS ||
        vkQueueSubmit(Context.GetQueue(), 1, &info, TextureUploadFence) != VK_SUCCESS)
    {
        // Earlier lookups in this batch may already have published cache
        // entries. Prevent both rasters from using them until cache reset.
        TextureUploadImages.clear();
        TextureUploadFailed = true;
        return false;
    }
    TextureUploadPending = true;
    if (TextureMemory)
    {
        TextureMemory->Stats.QueuedUploads += TextureUploadImages.size();
        ++TextureMemory->Stats.UploadSubmissions;
    }
    return true;
}

bool VulkanRenderer3D::WaitForTextureUpload()
{
    if (!TextureUploadPending) return true;
    if (TextureMemory) ++TextureMemory->Stats.UploadWaits;
    if (vkWaitForFences(Context.GetDevice(),1,&TextureUploadFence,VK_TRUE,UINT64_MAX)!=VK_SUCCESS) return false;
    TextureUploadPending=false;TextureUploadImages.clear();
    return true;
}

void VulkanRenderer3D::RenderFrame()
{
    if (!WaitForRendering())
        return;
    // Keep the last guest image readable across a settings change until
    // scanout has queued all consumers and the next raster can replace it.
    if (NativeLighting && NativeLighting->SSAOStrength == 0.0f)
    {
        RasterStats = GetRasterFrameStats();
        NativeLighting.reset();
    }
    if (TextureUploadFailed) ResetTextureCache();
    auto textureDirty = GPU.VRAMDirty_Texture.DeriveState(GPU.VRAMMap_Texture, GPU);
    auto paletteDirty = GPU.VRAMDirty_TexPal.DeriveState(GPU.VRAMMap_TexPal, GPU);
    const bool textureChanged = GPU.MakeVRAMFlat_TextureCoherent(textureDirty);
    const bool paletteChanged = GPU.MakeVRAMFlat_TexPalCoherent(paletteDirty);
    // Match GL's unchanged-scene reuse for the native producer. Keep enhanced
    // products conservative: retained capture textures and deferred texture
    // promotions have additional dependencies beyond the guest byte views.
    const auto expectedLayout = NativePresentationEnabled || NativeRasterSampled ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                                          : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const u32 widePolicy = u32(WideMelon::ExtendWindows) | (u32(WideMelon::ExpandNarrowBorders) << 1);
    auto& native = NativeLighting ? *NativeLighting : *this;
    const bool sameGuestInputs = native.FrameValid && NativeReuseValid && GPU3D.RenderFrameIdentical &&
        !textureChanged && !paletteChanged && RasterWidePolicy == widePolicy;
    const bool reuseNative = RequestedScale == 1 && sameGuestInputs && native.ColorLayout == expectedLayout;
    if (reuseNative)
    {
        ++native.RasterStats.Reused;
        if(!ScaledRaster)return;
    }
    if (TextureMemory)
    {
        ++TextureMemory->Frame;
        if (!RecycledImages.empty() && TextureMemory->Frame % TextureIdleFrames == 0)
            ReleaseUnusedTextures(false);
        TextureMemory->FrequentPromotions=0;TextureMemory->FrequentPromotionTexels=0;
        if(ResetChangePolicy)
        {
            TextureMemory->ChangeHistory.clear();
            for(auto it=TextureCache.begin();it!=TextureCache.end();)
                if(it->second->FrequentChangeFallback)
                {
                    TextureMemory->RetainedTexels-=it->second->Texels;
                    DestroyTextureResource(*it->second);it=TextureCache.erase(it);
                }
                else
                {
                    // These snapshots still contain the old coherent bytes;
                    // Observe below commits this frame's new source afterward.
                    if(FrequentChangePolicy)it->second->ContentHashes=SourceContentHashes(*TextureMemory,it->first.Resource);
                    ++it;
                }
        }
        for(auto it=TextureMemory->ChangeHistory.begin();it!=TextureMemory->ChangeHistory.end();)
            if(it->second.Expired(TextureMemory->Frame))it=TextureMemory->ChangeHistory.erase(it);
            else ++it;
        TextureMemory->NewMarginVariants=0;
        for(auto it=TextureMemory->MarginChurn.begin();it!=TextureMemory->MarginChurn.end();)
        {
            if(it->second.Expired(TextureMemory->Frame))it=TextureMemory->MarginChurn.erase(it);
            else ++it;
        }
        for(auto it=TextureMemory->OverBudgetMarginBases.begin();it!=TextureMemory->OverBudgetMarginBases.end();)
        {
            if(TrimTextureMarginVariants(*it,TextureMemory->Frame-1))it=TextureMemory->OverBudgetMarginBases.erase(it);
            else ++it;
        }
        bool changed = false;
        if (textureChanged) changed |= TextureMemory->Texture.Observe(GPU.VRAMFlat_Texture,512*1024,textureDirty);
        if (paletteChanged && !TextureMemory->Palette.UploadedBytes().empty())
            changed |= TextureMemory->Palette.Observe(GPU.VRAMFlat_TexPal,128*1024,paletteDirty);
        if (changed) InvalidateTextureSources();
    }
    ResetChangePolicy=false;

    ProcessTexturePromotions();

    // Decode/prove the cutout once for native and enhanced producers. Copies
    // affect presentation margins only; guest polygons/vertices stay untouched.
    const auto masks=BuildWideTransitionMaskScene(GPU3D.PresentationPolygons(), GPU3D.PresentationCount(),
        Expanded()&&WideMelon::ExtendWindows&&(GPU3D.RenderDispCnt&1),ViewExtent.width,ViewExtent.height,
        [&](const Polygon& polygon,std::vector<u32>& pixels){
            pixels.resize(TextureWidth(polygon.TexParam)*TextureHeight(polygon.TexParam));
            const u32 format=(polygon.TexParam>>26)&7;
            const u32 palette=(polygon.TexPalette*16>>(format==2?1:0))&0x1FFFF;
            TextureScaleDecodeSourceRGBA8(format,TextureWidth(polygon.TexParam),TextureHeight(polygon.TexParam),
                pixels.data(),(polygon.TexParam&0xFFFF)*8,0,palette,(polygon.TexParam&(1u<<29))!=0,
                {GPU.VRAMFlat_Texture,GPU.VRAMFlat_TexPal});
            return true;
        });
    // A 1x filtered presentation has separate capture/texture dependencies.
    // Reuse only the proven native product; keep its child conservative.
    // Texture uploads have an independent command buffer but share the cache.
    // Queue all uploads and finish cache mutation before either raster reads it.
    // Current-frame cache entries are protected by LastUsedFrame; each raster
    // owns its own span, uniform, clear and descriptor storage.
    // Limit the lifetime to texture preparation for this guest frame.
    if (TextureMemory && !reuseNative && ScaledRaster &&
        (ScaledRaster->FilteredTextures() || RequestedTextureScaling))
        TextureMemory->Decodes.emplace();
    // Preparation can promote or replace a texture independently of the
    // guest scene. Compare the bindings against the last submitted raster,
    // after texture preparation and any pending cache work.
    const bool sameScaledInputs = sameGuestInputs && ScaledRaster && ScaledRaster->FrameValid &&
        ScaledRaster->LastRasterTexturesValid;
    const bool nativePrepared = !reuseNative && native.PrepareRasterFrame(*this,masks);
    const bool scaledReadbackReady = sameScaledInputs && ScaledRaster->ReadbackReady;
    const bool scaledPrepared = ScaledRaster && ScaledRaster->PrepareRasterFrame(*this,masks);
    if (TextureMemory) TextureMemory->Decodes.reset();
    if (NativeLighting) FrameValid = false;
    if (nativePrepared) native.RenderRasterFrame(*this);
    NativeReuseValid = native.FrameValid;
    RasterWidePolicy = widePolicy;
    if (scaledPrepared)
    {
        if (sameScaledInputs && ScaledRaster->RasterTexturesUnchanged() &&
            ScaledRaster->ColorLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        {
            ScaledRaster->FrameValid = true;
            ScaledRaster->ReadbackReady = scaledReadbackReady;
            ++ScaledRaster->RasterStats.Reused;
        }
        else
            ScaledRaster->RenderRasterFrame(*ScaledRaster);
    }
    if(!masks.Copies.empty()&&native.FrameValid&&(!ScaledRaster||ScaledRaster->FrameValid)&&!TransitionMaskUsed)
    {
        TransitionMaskUsed=true;
        Log(LogLevel::Info,"Vulkan: proved textured widescreen transition active\n");
    }
    TrimTextureCache(0,false);
}

bool VulkanRenderer3D::PrepareRasterFrame(VulkanRenderer3D& textureSource,const WideTransitionMaskScene& scene)
{
    FrameValid = false;
    ReadbackReady = false;
    if (SubmissionPending)
        return false;

    const bool bitmapClear = (GPU3D.RenderDispCnt & (1 << 14)) != 0;
    if (bitmapClear)
        PrepareBitmapClear();

    FramePolygonCount=scene.Polygons.size();
    static_assert(sizeof(RenderPolygon)==84,"Vulkan std430 polygon layout");
    if (FramePolygonCount>RenderPolygons.size()||!PreparePolygons(scene,textureSource,FrameYSpanCount, FrameSetupIndexCount, FrameVariants,
                         FrameWBuffer))
    {
        Log(LogLevel::Error, "Vulkan: polygon setup exceeded renderer limits\n");
        return false;
    }
    if (!EnsureSpanBuffers(FrameSetupIndexCount) || !PrepareTextures(FrameVariants, textureSource))
    {
        Log(LogLevel::Error, "Vulkan: failed to prepare polygon textures\n");
        return false;
    }
    if (FrameYSpanCount > 0)
    {
        std::memcpy(YSpanBuffer.Mapped, YSpanSetups.data(),
                    FrameYSpanCount * sizeof(SpanSetupY));
        std::memcpy(SetupIndicesBuffer.Mapped, YSpanIndices.data(),
                    FrameSetupIndexCount * sizeof(SetupIndices));
        std::memcpy(PolygonBuffer.Mapped, RenderPolygons.data(),
                    FramePolygonCount * sizeof(RenderPolygon));
        if (SSAO)
        {
            auto* planes = reinterpret_cast<SSAODepthPlane*>(
                static_cast<u8*>(PolygonBuffer.Mapped) + sizeof(RenderPolygons));
            for (u32 i = 0; i < FramePolygonCount; ++i)
                planes[i] = FitSSAODepthPlane(*scene.Polygons[i], RasterScale, HiresCoordinates,
                                              ViewExtent.width, ViewExtent.height);
        }
    }

    return true;
}

std::optional<VulkanRenderer3D::RasterTextureBinding> VulkanRenderer3D::ReusableTextureBinding(const Variant& variant)
{
    // External capture/movies and assembled artwork can change geometry or
    // sampling independently of the guest scene. Keep those on the redraw path.
    if (variant.CaptureTexture || variant.Reconstructed || variant.ArtworkSheet)
        return std::nullopt;
    if (const auto* texture = variant.Texture)
    {
        if (!texture->ContentRevision)
            return std::nullopt;
        return RasterTextureBinding{texture->ContentRevision, variant.Sampler};
    }
    if (variant.UsesTexture)
        return std::nullopt;
    return RasterTextureBinding{};
}

bool VulkanRenderer3D::RasterTexturesUnchanged() const
{
    return LastRasterTexturesValid && LastRasterTextures.size() == FrameVariants.size() &&
        std::equal(LastRasterTextures.begin(), LastRasterTextures.end(), FrameVariants.begin(),
            [](const RasterTextureBinding& previous, const Variant& variant) {
                const auto current = ReusableTextureBinding(variant);
                return current && *current == previous;
            });
}

void VulkanRenderer3D::RecordRasterTextureBindings()
{
    LastRasterTexturesValid = false;
    LastRasterTextures.clear();
    if (Expanded()) return;
    for (const auto& variant : FrameVariants)
    {
        const auto binding = ReusableTextureBinding(variant);
        if (!binding) return;
        LastRasterTextures.push_back(*binding);
    }
    LastRasterTexturesValid = true;
}

void VulkanRenderer3D::RenderRasterFrame(const VulkanRenderer3D& owner)
{
    FrameValid = SubmitFrame((GPU3D.RenderDispCnt & (1 << 14)) != 0, owner);
    if (FrameValid)
    {
        // Keep this proof with the submitted image across reuse. The next
        // polygon list and clear registers can change before scanout.
        TransparentRaster = !FramePolygonCount && !(GPU3D.RenderClearAttr1 & (31u << 16)) &&
            !(GPU3D.RenderDispCnt & ((1u << 14) | (1u << 7))); // bitmap clear or fog
        ++RasterStats.Rendered;
        RasterRevision = Context.NextContentRevision();
        if (PresentationRaster) RecordRasterTextureBindings();
    }
    if (FrameValid && CaptureTextureSampling && !CaptureTextureUsed &&
        std::any_of(FrameVariants.begin(), FrameVariants.end(), [](const auto& variant) { return variant.CaptureTexture; }))
    {
        CaptureTextureUsed = true;
        Log(LogLevel::Info, "Vulkan: high-resolution capture texture sampling active\n");
    }
    if (!FrameValid)
        Log(LogLevel::Error, "Vulkan: failed to submit 3D frame\n");
}

u32* VulkanRenderer3D::GetLine(int line)
{
    auto& native = NativeRaster();
    if (GPU3D.AbortFrame || line < 0 || line >= NativeHeight || RasterScale != 1 || !native.EnsureReadback())
    {
        ScrolledLine.fill(0);
        return ScrolledLine.data();
    }

    u32* rawLine = static_cast<u32*>(native.Readback.Mapped) + line * NativeWidth;
    const u16 xPosition = GPU3D.RenderXPos;
    if (xPosition == 0)
        return rawLine;

    if (xPosition & 0x100)
    {
        int destination = 0;
        int source = xPosition;
        for (; source < 512; destination++, source++)
            ScrolledLine[destination] = 0;
        for (source = 0; destination < static_cast<int>(NativeWidth); destination++, source++)
            ScrolledLine[destination] = rawLine[source];
    }
    else
    {
        int destination = 0;
        int source = xPosition;
        for (; source < static_cast<int>(NativeWidth); destination++, source++)
            ScrolledLine[destination] = rawLine[source];
        for (; destination < static_cast<int>(NativeWidth); destination++)
            ScrolledLine[destination] = 0;
    }
    return ScrolledLine.data();
}

void VulkanRenderer3D::DestroyBuffer(Buffer& buffer)
{
    Vulkan::DestroyBuffer(Context.GetDevice(), buffer);
}

void VulkanRenderer3D::DestroyResources()
{
    VkDevice device = Context.GetDevice();
    if (device == VK_NULL_HANDLE)
        return;

    vkDeviceWaitIdle(device);
    TextureUploadPending=false;TextureUploadImages.clear();
    ResetTextureCache();
    if (TextureUploadCommand) vkFreeCommandBuffers(device,Context.GetCommandPool(),1,&TextureUploadCommand);
    if (TextureUploadFence) vkDestroyFence(device,TextureUploadFence,nullptr);
    TextureUploadCommand=VK_NULL_HANDLE;TextureUploadFence=VK_NULL_HANDLE;
    if (DescriptorPool != VK_NULL_HANDLE)
        vkDestroyDescriptorPool(device, DescriptorPool, nullptr);
    if (ClearSampler != VK_NULL_HANDLE)
        vkDestroySampler(device, ClearSampler, nullptr);
    for (VkSampler sampler : TextureSamplers)
    {
        if (sampler != VK_NULL_HANDLE)
            vkDestroySampler(device, sampler, nullptr);
    }
    for(VkSampler sampler:NearestTextureSamplers)if(sampler)vkDestroySampler(device,sampler,nullptr);
    if (DummyIntegerView != VK_NULL_HANDLE)
        vkDestroyImageView(device, DummyIntegerView, nullptr);
    if (DummyIntegerImage != VK_NULL_HANDLE)
        vkDestroyImage(device, DummyIntegerImage, nullptr);
    if (DummyIntegerMemory != VK_NULL_HANDLE)
        vkFreeMemory(device, DummyIntegerMemory, nullptr);
    if (SetupIndicesView != VK_NULL_HANDLE)
        vkDestroyBufferView(device, SetupIndicesView, nullptr);
    for (u32 i = 0; i < 2; i++)
    {
        if (ClearImageViews[i] != VK_NULL_HANDLE)
            vkDestroyImageView(device, ClearImageViews[i], nullptr);
        if (ClearImages[i] != VK_NULL_HANDLE)
            vkDestroyImage(device, ClearImages[i], nullptr);
        if (ClearImageMemory[i] != VK_NULL_HANDLE)
            vkFreeMemory(device, ClearImageMemory[i], nullptr);
    }
    DestroyBuffer(CaptureTexturePages);
    DestroyBuffer(TextureUploadBuffer);
    DestroyBuffer(ClearUploadBuffer);
    DestroyBuffer(MetaBuffer);
    DestroyBuffer(WorkBuffer);
    DestroyBuffer(BinResultBuffer);
    DestroyBuffer(ResultBuffer);
    DestroyBuffer(AttrTileBuffer);
    DestroyBuffer(DepthTileBuffer);
    DestroyBuffer(ColorTileBuffer);
    DestroyBuffer(SetupIndicesBuffer);
    DestroyBuffer(YSpanBuffer);
    DestroyBuffer(XSpanBuffer);
    DestroyBuffer(PolygonBuffer);
    DestroyBuffer(Readback);
    for (auto& output : Outputs)
    {
        if (output.View) vkDestroyImageView(device, output.View, nullptr);
        if (output.Image) vkDestroyImage(device, output.Image, nullptr);
        if (output.Memory) vkFreeMemory(device, output.Memory, nullptr);
        output = {};
    }
    if (Fence != VK_NULL_HANDLE)
        vkDestroyFence(device, Fence, nullptr);
    if (CommandBuffer != VK_NULL_HANDLE)
        vkFreeCommandBuffers(device, Context.GetCommandPool(), 1, &CommandBuffer);
    const auto destroyPipelines = [device](const auto& pipelines) {
        for (auto pipeline : pipelines)
            if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
    };
    destroyPipelines(InterpSpanPipelines);
    destroyPipelines(DepthBlendPipelines);
    destroyPipelines(UntexturedPipelines);
    destroyPipelines(TexturedPipelines);
    destroyPipelines(CaptureTexturePipelines);
    destroyPipelines(ShadowPipelines);
    destroyPipelines(FinalPassPipelines);
    for (auto pipeline : {BinPipeline, ClearCoarseBinPipeline, ClearIndirectWorkPipeline,
                          WorkOffsetPipeline, SortWorkPipeline})
        if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
    if (OutputPipelineLayout != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(device, OutputPipelineLayout, nullptr);
    if (ClearPipelineLayout != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(device, ClearPipelineLayout, nullptr);
    if (RasterPipelineLayout != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(device, RasterPipelineLayout, nullptr);
    if (SpanPipelineLayout != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(device, SpanPipelineLayout, nullptr);
    if (BasePipelineLayout != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(device, BasePipelineLayout, nullptr);
    if (OutputImageSetLayout != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(device, OutputImageSetLayout, nullptr);
    if (TextureSetLayout != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(device, TextureSetLayout, nullptr);
    if (ClearTextureSetLayout != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(device, ClearTextureSetLayout, nullptr);
    if (SpanImageSetLayout != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(device, SpanImageSetLayout, nullptr);
    if (UniformSetLayout != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(device, UniformSetLayout, nullptr);
    if (BufferSetLayout != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(device, BufferSetLayout, nullptr);

    Fence = VK_NULL_HANDLE;
    CommandBuffer = VK_NULL_HANDLE;
}

}
