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

#include "VulkanSupport.h"
#include "VulkanPipelineCache.h"
#include "GraphicsPreparation.h"
#include "RendererSettings.h"
#include "ShaderCache.h"
#include "VulkanShaderPrograms.h"
#include "VulkanScanoutOBJShader.h"
#include "VulkanArtCNNShaders.h"
#include "VulkanCuNNyShaders.h"
#include "VulkanCNN.h"

#include <shaderc/shaderc.h>

#include <cstring>
#include <cstdio>
#ifdef MELONDS_PACK_ZSTD
#include <zstd.h>
#endif
#include <algorithm>
#include "xxhash/xxhash.h"
#include <vector>

#include "Platform.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#define VULKAN_ENTRY(name) PFN_##name name = nullptr;
#include "VulkanEntryPoints.inc"
#undef VULKAN_ENTRY
#endif

namespace melonDS::Vulkan
{

using Platform::Log;
using Platform::LogLevel;

namespace
{

#ifdef _WIN32
#ifdef MELONDS_SHADERC_DLL
#define SHADERC_ENTRIES(X) \
    X(shaderc_compile_into_spv) \
    X(shaderc_compile_options_initialize) \
    X(shaderc_compile_options_release) \
    X(shaderc_compile_options_set_optimization_level) \
    X(shaderc_compile_options_set_target_env) \
    X(shaderc_compile_options_set_target_spirv) \
    X(shaderc_compiler_initialize) \
    X(shaderc_compiler_release) \
    X(shaderc_result_get_bytes) \
    X(shaderc_result_get_compilation_status) \
    X(shaderc_result_get_error_message) \
    X(shaderc_result_get_length) \
    X(shaderc_result_release)
#define DECLARE_SHADERC(name) decltype(&::name) name = nullptr;
SHADERC_ENTRIES(DECLARE_SHADERC)
#undef DECLARE_SHADERC
#endif

template<typename T>
bool Resolve(HMODULE module, const char* name, T& entry)
{
    auto address = GetProcAddress(module, name);
    if (!address)
    {
        Log(LogLevel::Warn, "Vulkan unavailable: missing %s\n", name);
        return false;
    }
    static_assert(sizeof(entry) == sizeof(address));
    std::memcpy(&entry, &address, sizeof(entry));
    return true;
}

bool LoadRuntime()
{
    // Load the system loader, never a DLL from the working directory. Keep
    // modules alive through all instances and thread-local compiler teardown.
    static const bool ready = [] {
        HMODULE loader = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!loader && GetLastError() == ERROR_INVALID_PARAMETER)
            loader = LoadLibraryW(L"vulkan-1.dll");
        if (!loader)
        {
            Log(LogLevel::Warn, "Vulkan unavailable: cannot load vulkan-1.dll (%lu)\n", GetLastError());
            return false;
        }
#define VULKAN_ENTRY(name) if (!Resolve(loader, #name, name)) return false;
#include "VulkanEntryPoints.inc"
#undef VULKAN_ENTRY
#ifdef MELONDS_SHADERC_DLL
        HMODULE compiler = LoadLibraryExW(MELONDS_SHADERC_DLL, nullptr,
            LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!compiler && GetLastError() == ERROR_INVALID_PARAMETER)
            compiler = LoadLibraryW(MELONDS_SHADERC_DLL);
        if (!compiler)
        {
            Log(LogLevel::Warn, "Vulkan unavailable: cannot load shaderc (%lu)\n", GetLastError());
            return false;
        }
#define LOAD_SHADERC(name) if (!Resolve(compiler, #name, name)) return false;
        SHADERC_ENTRIES(LOAD_SHADERC)
#undef LOAD_SHADERC
#undef SHADERC_ENTRIES
#endif
        return true;
    }();
    return ready;
}
#endif

bool HasExtension(const std::vector<VkExtensionProperties>& extensions, const char* name)
{
    for (const VkExtensionProperties& extension : extensions)
    {
        if (std::strcmp(extension.extensionName, name) == 0)
            return true;
    }
    return false;
}

std::vector<VkExtensionProperties> EnumerateInstanceExtensions()
{
    u32 count = 0;
    if (vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr) != VK_SUCCESS)
        return {};

    std::vector<VkExtensionProperties> extensions(count);
    if (vkEnumerateInstanceExtensionProperties(nullptr, &count, extensions.data()) != VK_SUCCESS)
        return {};
    extensions.resize(count);
    return extensions;
}

std::vector<VkExtensionProperties> EnumerateDeviceExtensions(VkPhysicalDevice device)
{
    u32 count = 0;
    if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr) != VK_SUCCESS)
        return {};

    std::vector<VkExtensionProperties> extensions(count);
    if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, extensions.data()) != VK_SUCCESS)
        return {};
    extensions.resize(count);
    return extensions;
}

}

static bool CreateBuffer(const Context& context, Buffer& buffer, VkDeviceSize size,
                         VkBufferUsageFlags usage, VkMemoryPropertyFlags properties,
                         VkMemoryPropertyFlags preferred = 0)
{
    VkBufferCreateInfo info = {};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult result = vkCreateBuffer(context.GetDevice(), &info, nullptr, &buffer.Handle);
    if (result != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: failed to create buffer: %s (%d)\n",
            Vulkan::ResultName(result), result);
        return false;
    }

    VkMemoryRequirements requirements = {};
    vkGetBufferMemoryRequirements(context.GetDevice(), buffer.Handle, &requirements);
    u32 memoryType = 0;
    if (!context.FindMemoryType(requirements.memoryTypeBits, properties | preferred, memoryType) &&
        (!preferred || !context.FindMemoryType(requirements.memoryTypeBits, properties, memoryType)))
    {
        Log(LogLevel::Error, "Vulkan: no compatible memory for buffer (flags 0x%x)\n", properties);
        return false;
    }

    VkMemoryAllocateInfo allocation = {};
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memoryType;
    result = vkAllocateMemory(context.GetDevice(), &allocation, nullptr, &buffer.Memory);
    if (result != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: failed to allocate buffer memory: %s (%d)\n",
            Vulkan::ResultName(result), result);
        return false;
    }
    result = vkBindBufferMemory(context.GetDevice(), buffer.Handle, buffer.Memory, 0);
    if (result != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: failed to bind buffer memory: %s (%d), requested %llu bytes, "
            "required %llu bytes, alignment %llu, usage 0x%x, memory type %u\n",
            Vulkan::ResultName(result), result, static_cast<unsigned long long>(size),
            static_cast<unsigned long long>(requirements.size),
            static_cast<unsigned long long>(requirements.alignment), usage, memoryType);
        return false;
    }
    buffer.Size = size;
    if (!(properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
        return true;

    result = vkMapMemory(context.GetDevice(), buffer.Memory, 0, size, 0, &buffer.Mapped);
    if (result != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: failed to map buffer memory: %s (%d)\n",
            Vulkan::ResultName(result), result);
        return false;
    }
    std::memset(buffer.Mapped, 0, size);
    return true;
}

bool CreateHostBuffer(const Context& context, Buffer& buffer, VkDeviceSize size,
                      VkBufferUsageFlags usage, VkMemoryPropertyFlags preferred)
{
    constexpr VkMemoryPropertyFlags properties = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                 VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    return CreateBuffer(context, buffer, size, usage, properties, preferred);
}

bool CreateDeviceBuffer(const Context& context, Buffer& buffer, VkDeviceSize size, VkBufferUsageFlags usage)
{
    return CreateBuffer(context, buffer, size, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
}

void DestroyBuffer(VkDevice device, Buffer& buffer)
{
    if (buffer.Mapped)
        vkUnmapMemory(device, buffer.Memory);
    if (buffer.Handle != VK_NULL_HANDLE)
        vkDestroyBuffer(device, buffer.Handle, nullptr);
    if (buffer.Memory != VK_NULL_HANDLE)
        vkFreeMemory(device, buffer.Memory, nullptr);
    buffer = {};
}

VkShaderModule CompileComputeShader(const Context& context, const std::string& shaderSource,
                                    const char* name)
{
    return CompileShader(context, shaderSource, VK_SHADER_STAGE_COMPUTE_BIT, name);
}

namespace
{
// Bump the recipe when changing the entry point, target, or compiler options.
// SPIR-V is portable across devices. VkPipeline and VkShaderModule are not.
constexpr char ShaderRecipe[] = "1/main/vulkan1.1/spv1.3/performance/shaderc-" MELONDS_SHADERC_VERSION;

class ShaderCompiler
{
public:
    shaderc_compiler_t Handle = shaderc_compiler_initialize();
    shaderc_compile_options_t Options = shaderc_compile_options_initialize();

    ShaderCompiler()
    {
        if (!Options) return;
        shaderc_compile_options_set_target_env(Options, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_1);
        shaderc_compile_options_set_target_spirv(Options, shaderc_spirv_version_1_3);
        shaderc_compile_options_set_optimization_level(Options, shaderc_optimization_level_performance);
    }
    ~ShaderCompiler()
    {
        if (Options) shaderc_compile_options_release(Options);
        if (Handle) shaderc_compiler_release(Handle);
    }
};

VkShaderModule CreateModule(VkDevice device, const u32* code, size_t bytes, const char* name = nullptr)
{
    const VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, bytes, code};
    VkShaderModule module = VK_NULL_HANDLE;
    const VkResult result = vkCreateShaderModule(device, &info, nullptr, &module);
    if (result == VK_SUCCESS) return module;
    if (name)
        Log(LogLevel::Error, "Vulkan: failed to create %s module: %s (%d)\n", name, Vulkan::ResultName(result), result);
    return VK_NULL_HANDLE;
}

shaderc_shader_kind ShaderKind(VkShaderStageFlagBits stage)
{
    switch (stage)
    {
    case VK_SHADER_STAGE_VERTEX_BIT: return shaderc_vertex_shader;
    case VK_SHADER_STAGE_FRAGMENT_BIT: return shaderc_fragment_shader;
    case VK_SHADER_STAGE_COMPUTE_BIT: return shaderc_compute_shader;
    default: return shaderc_glsl_infer_from_source;
    }
}

#ifdef MELONDS_VULKAN_SHADER_PACK
struct BuiltinShader { u64 High, Low; u32 Offset, Bytes, Words; };
#include "VulkanShaderPack.h"

const BuiltinShader* FindBuiltinShader(const std::string& source, VkShaderStageFlagBits stage)
{
    const auto hash = XXH3_128bits_withSeed(source.data(), source.size(), ShaderKind(stage));
    const std::pair key{u64(hash.high64), u64(hash.low64)};
    auto shader = std::lower_bound(std::begin(BuiltinShaders), std::end(BuiltinShaders), key,
        [](const BuiltinShader& entry, const auto& id) { return std::pair{entry.High,entry.Low} < id; });
    return shader != std::end(BuiltinShaders) && shader->High == key.first && shader->Low == key.second ? shader : nullptr;
}
#endif

}

bool HasBuiltinShader(const std::string& source, VkShaderStageFlagBits stage)
{
#ifdef MELONDS_VULKAN_SHADER_PACK
    return FindBuiltinShader(source, stage) != nullptr;
#else
    return false;
#endif
}

VkShaderModule CompileShader(const Context& context, const std::string& shaderSource,
                             VkShaderStageFlagBits stage, const char* name)
{
    NotifyGraphicsPreparation();
#ifdef MELONDS_VULKAN_SHADER_PACK
    if (auto builtin = FindBuiltinShader(shaderSource, stage))
    {
        std::vector<u32> words(builtin->Words);
        const size_t bytes = words.size()*sizeof(u32);
#ifdef MELONDS_PACK_ZSTD
        if (ZSTD_decompress(words.data(), bytes, BuiltinBytes + builtin->Offset, builtin->Bytes) != bytes)
            return VK_NULL_HANDLE;
#else
        std::memcpy(words.data(), BuiltinBytes + builtin->Offset, bytes);
#endif
        return CreateModule(context.GetDevice(), words.data(), bytes, name);
    }
#endif
    static const u64 recipe = XXH3_64bits(ShaderRecipe, sizeof(ShaderRecipe));
    const auto key = XXH3_128bits_withSeed(shaderSource.data(), shaderSource.size(), recipe ^ u64(stage));
    const ShaderCache::Key id{key.low64, key.high64};
    const auto cached = ShaderCache::Read(ShaderCache::Backend::Vulkan, id);
    if (cached.size() >= 5*sizeof(u32) && cached.size() % sizeof(u32) == 0)
    {
        std::vector<u32> words(cached.size() / sizeof(u32));
        std::memcpy(words.data(), cached.data(), cached.size());
        if (words.front() == 0x07230203)
        {
            if (auto module = CreateModule(context.GetDevice(), words.data(), cached.size())) return module;
        }
    }

    // Serialize shaderc/glslang access across threads while keeping the compiler
    // instance alive between misses.
    static std::mutex shadercMutex;
    std::lock_guard shadercLock(shadercMutex);
    static ShaderCompiler compiler;
    if (!compiler.Handle || !compiler.Options) return VK_NULL_HANDLE;
    const auto result = shaderc_compile_into_spv(compiler.Handle, shaderSource.c_str(), shaderSource.size(),
        ShaderKind(stage), name, "main", compiler.Options);
    if (!result || shaderc_result_get_compilation_status(result) != shaderc_compilation_status_success)
    {
        Log(LogLevel::Error, "Vulkan: failed to compile %s:\n%s\n", name,
            result ? shaderc_result_get_error_message(result) : "shaderc returned no result");
        if (result) shaderc_result_release(result);
        return VK_NULL_HANDLE;
    }

    const auto* code = reinterpret_cast<const u32*>(shaderc_result_get_bytes(result));
    const size_t bytes = shaderc_result_get_length(result);
    const auto module = CreateModule(context.GetDevice(), code, bytes, name);
    if (module) ShaderCache::Write(ShaderCache::Backend::Vulkan, id, code, bytes);
    shaderc_result_release(result);
    return module;
}

VkPipeline CreateComputePipeline(const Context& context, VkPipelineLayout layout,
                                 const std::string& source, const char* name, VkPipelineCreateFlags flags,
                                 const VkSpecializationInfo* specialization)
{
    auto module = CompileComputeShader(context, source, name);
    if (!module) return VK_NULL_HANDLE;
    const auto device = context.GetDevice();
    const auto pipeline = CreateComputePipeline(context, layout, module, flags, specialization);
    vkDestroyShaderModule(device, module, nullptr);
    return pipeline;
}

VkPipeline CreateComputePipeline(const Context& context, VkPipelineLayout layout, VkShaderModule module,
                                 VkPipelineCreateFlags flags, const VkSpecializationInfo* specialization)
{
    VkComputePipelineCreateInfo info {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.flags = flags;
    info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                  VK_SHADER_STAGE_COMPUTE_BIT, module, "main", specialization};
    info.layout = layout;
    VkPipeline pipeline = VK_NULL_HANDLE;
    const auto result = vkCreateComputePipelines(context.GetDevice(), context.GetPipelineCache(),
                                                 1, &info, nullptr, &pipeline);
    return result == VK_SUCCESS ? pipeline : VK_NULL_HANDLE;
}

void CopyLCD(VkCommandBuffer command, VkDescriptorBufferInfo source, VkBuffer output, u32 screen)
{
    const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &ready, 0, nullptr, 0, nullptr);
    const VkBufferCopy region {source.offset, screen * source.range, source.range};
    vkCmdCopyBuffer(command, source.buffer, output, 1, &region);
    const VkMemoryBarrier visible {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        0, 1, &visible, 0, nullptr, 0, nullptr);
}

const char* ResultName(VkResult result) noexcept
{
    switch (result)
    {
    case VK_SUCCESS: return "VK_SUCCESS";
    case VK_NOT_READY: return "VK_NOT_READY";
    case VK_TIMEOUT: return "VK_TIMEOUT";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
    case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
    case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
    case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
    case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
    default: return "VK_ERROR_UNKNOWN";
    }
}

static bool EnsureStorageLayouts(VkDevice device, u32 bindingCount, u32 pushBytes,
                               VkDescriptorSetLayout& set, VkPipelineLayout& layout)
{
    if (bindingCount > 5) return false;
    if (!set)
    {
        VkDescriptorSetLayoutBinding bindings[5]{};
        for (u32 i = 0; i < bindingCount; ++i)
            bindings[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        const VkDescriptorSetLayoutCreateInfo info {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            nullptr, 0, bindingCount, bindings};
        VkDescriptorSetLayout created {};
        if (vkCreateDescriptorSetLayout(device, &info, nullptr, &created) != VK_SUCCESS) return false;
        set = created;
    }
    if (!layout)
    {
        const VkPushConstantRange constants {VK_SHADER_STAGE_COMPUTE_BIT, 0, pushBytes};
        const VkPipelineLayoutCreateInfo info {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            nullptr, 0, 1, &set, 1, &constants};
        VkPipelineLayout created {};
        if (vkCreatePipelineLayout(device, &info, nullptr, &created) != VK_SUCCESS) return false;
        layout = created;
    }
    return true;
}

void Context::PipelineWarmupJob::Compile(const Context& context)
{
    if (!Module) return;
    if (Target != Kind::Artwork)
        Pipeline = CreateComputePipeline(context, Layout, Module, Flags, nullptr);
    else if (ArtworkKey.IsMerge())
        Pipeline = CreateSizedComputePipeline(context, Layout, Module,
            std::array{ArtworkKey.ScaleOrRadius, ArtworkKey.Background ? 8u : 0u});
    else
        Pipeline = CreateSizedComputePipeline(context, Layout, Module, std::array{ArtworkKey.ScaleOrRadius});
}

// Both lazy creation and startup use the same module, layout and specialization.
bool Context::PrepareArtworkJob(ArtworkPipelineKey key, ArtworkPipeline& target, PipelineWarmupJob& job) const
{
    using Program = ArtworkPipelineKey::Program;
    const auto prepare = [&](u32 bindings, u32 pushWords, const char* name, const std::string& source) {
        if (!EnsureStorageLayouts(Device, bindings, pushWords * sizeof(u32), target.SetLayout, target.Layout))
            return false;
        job.Target = PipelineWarmupJob::Kind::Artwork;
        job.ArtworkKey = key;
        job.Layout = target.Layout;
        job.Name = name;
        job.Module = CompileComputeShader(*this, source, name);
        return job.Module != VK_NULL_HANDLE;
    };
    switch (key.Shader)
    {
    case Program::RGB:
    case Program::Coverage:
        return prepare(2, 9, "ArtworkTransparentRGBPadding",
                       VulkanShaders::ArtworkPadding(key.Background, key.Shader == Program::Coverage));
    case Program::Merge:
    case Program::NativeMerge:
    case Program::BilinearMerge:
        return prepare(2, 7, "ArtworkCoverageMerge",
                       VulkanShaders::ArtworkMask(!key.UsesReconstructedMask(), key.Shader == Program::BilinearMerge));
    case Program::MapCopy:
    case Program::ContourCopy:
        return prepare(key.Shader == Program::ContourCopy ? 3 : 2, 4, "BGFullMapCopy",
                       VulkanShaders::BGFullMapCopy(key.Shader == Program::ContourCopy));
    case Program::OrdinaryOBJ:
        return prepare(3, 1, "ScanoutOrdinaryOBJ", ScanoutOrdinaryOBJShader());
    }
    return false;
}

Context::ArtworkPipeline Context::GetArtworkPipeline(ArtworkPipelineKey key) const
{
    std::lock_guard lock(NeuralMutex);
    auto& target = ArtworkPipelines[key];
    if (!target.Pipeline)
    {
        PipelineWarmupJob job;
        if (!PrepareArtworkJob(key, target, job)) return {};
        job.Compile(*this);
        vkDestroyShaderModule(Device, job.Module, nullptr);
        target.Pipeline = job.Pipeline;
    }
    return target;
}

void Context::CollectArtworkWarmupJobs(const std::vector<ArtworkPipelineKey>& keys,
                                       std::vector<PipelineWarmupJob>& jobs) const
{
    std::lock_guard lock(NeuralMutex);
    for (const auto& key : keys)
    {
        auto& target = ArtworkPipelines[key];
        if (target.Pipeline || std::any_of(jobs.begin(), jobs.end(), [&](const auto& job) {
            return job.Target == PipelineWarmupJob::Kind::Artwork && job.ArtworkKey == key;
        })) continue;
        PipelineWarmupJob job;
        if (PrepareArtworkJob(key, target, job)) jobs.push_back(std::move(job));
    }
}

bool Context::GetNNEDI3Layouts(VkDescriptorSetLayout& set, VkPipelineLayout& layout) const
{
    std::lock_guard lock(NeuralMutex);
    if (!EnsureStorageLayouts(Device, 2, NeuralPushBytes, NNEDI3SetLayout, NNEDI3Layout)) return false;
    set = NNEDI3SetLayout;
    layout = NNEDI3Layout;
    return true;
}

bool Context::GetCuNNyArtworkLayouts(VkDescriptorSetLayout& set, VkPipelineLayout& layout) const
{
    std::lock_guard lock(NeuralMutex);
    if (!EnsureStorageLayouts(Device, 3, CuNNyArtworkPushBytes, CuNNyArtworkSetLayout, CuNNyArtworkLayout)) return false;
    set = CuNNyArtworkSetLayout;
    layout = CuNNyArtworkLayout;
    return true;
}

VkPipeline Context::GetCuNNyArtworkPipeline(u32 pass, u32 scale) const
{
    std::lock_guard lock(NeuralMutex);
    if (!CuNNyArtworkLayout || pass > 6) return VK_NULL_HANDLE;
    // All extents and both RGBA input conventions share the convolution passes.
    auto& pipeline = CuNNyArtworkPipelines[{pass, pass == 6 ? scale : 0}];
    if (!pipeline)
    {
        const auto name = "CuNNy4x32Pass" + std::to_string(pass);
        pipeline = CreateCNNPipeline(*this, CuNNyArtworkLayout, name.c_str(), pass < 6,
            [&](bool fp16) { return VulkanCuNNyShaders::Pass(pass, scale, 1, 1, true, false, fp16, CuNNyVectors); });
    }
    return pipeline;
}

bool Context::GetCuNNyHalfLayouts(bool nativeLayer, VkDescriptorSetLayout& set, VkPipelineLayout& layout) const
{
    if (!SupportsCNNHalf() || !Device) return false;
    std::lock_guard lock(NeuralMutex);
    auto& programs = CuNNyHalf[nativeLayer];
    if (!EnsureStorageLayouts(Device, nativeLayer ? 4 : 3, (nativeLayer ? 4 : 2) * sizeof(u32),
                             programs.SetLayout, programs.Layout))
        return false;
    set = programs.SetLayout;
    layout = programs.Layout;
    return true;
}

static std::string CuNNyConvolutionSource(u32 pass, bool nativeLayer, bool fp16, bool expandVectors)
{
    // The layer variant receives its dimensions from push constants.
    return VulkanCuNNyShaders::Pass(pass, 2, 256, 192, nativeLayer, nativeLayer, fp16, expandVectors);
}

static std::string CuNNyConvolutionName(u32 pass, bool nativeLayer)
{
    return std::string(nativeLayer ? "CuNNyLayerPass" : "CuNNyScreenPass") + std::to_string(pass);
}

VkPipeline Context::GetCuNNyHalfPipeline(bool nativeLayer, u32 pass) const
{
    std::lock_guard lock(NeuralMutex);
    auto& programs = CuNNyHalf[nativeLayer];
    if (!programs.Layout || pass >= programs.Pipelines.size()) return VK_NULL_HANDLE;
    auto& pipeline = programs.Pipelines[pass];
    if (!pipeline)
    {
        const auto name = CuNNyConvolutionName(pass, nativeLayer);
        pipeline = CreateCNNPipeline(*this, programs.Layout, name.c_str(), true,
            [&](bool fp16) { return CuNNyConvolutionSource(pass, nativeLayer, fp16, CuNNyVectors); });
    }
    return pipeline;
}

void Context::CollectCuNNyHalfWarmupJobs(bool nativeLayer, std::vector<PipelineWarmupJob>& jobs) const
{
    VkDescriptorSetLayout set{};
    VkPipelineLayout layout{};
    if (!GetCuNNyHalfLayouts(nativeLayer, set, layout)) return;
    const auto& programs = CuNNyHalf[nativeLayer];
    for (u32 pass = 0; pass < programs.Pipelines.size(); ++pass)
    {
        {
            std::lock_guard lock(NeuralMutex);
            if (programs.Pipelines[pass]) continue;
        }
        if (std::any_of(jobs.begin(), jobs.end(), [&](const PipelineWarmupJob& job) {
                return job.Target == PipelineWarmupJob::Kind::CuNNyHalf && job.Key0 == nativeLayer && job.Key1 == pass;
            })) continue;
        PipelineWarmupJob job{};
        job.Target = PipelineWarmupJob::Kind::CuNNyHalf;
        job.Key0 = nativeLayer;
        job.Key1 = pass;
        job.Layout = layout;
        job.Name = CuNNyConvolutionName(pass, nativeLayer);
        job.Module = CompileComputeShader(*this, CuNNyConvolutionSource(pass, nativeLayer, true, CuNNyVectors), job.Name.c_str());
        if (job.Module) jobs.push_back(std::move(job));
    }
}

VkPipeline Context::GetNNEDI3Pipeline(NeuralProgram program) const
{
    std::lock_guard lock(NeuralMutex);
    if (!NNEDI3Layout) return VK_NULL_HANDLE;
    auto& pipeline = NNEDI3Pipelines[static_cast<size_t>(program)];
    if (pipeline) return pipeline;
    const auto flags = DispatchBase ? VK_PIPELINE_CREATE_DISPATCH_BASE_BIT : 0;
    switch (program)
    {
    case NeuralProgram::Vertical:
    case NeuralProgram::Horizontal:
    {
        const bool vertical = program == NeuralProgram::Vertical;
        pipeline = CreateComputePipeline(*this, NNEDI3Layout, VulkanShaders::NeuralPass(vertical),
            vertical ? "NNEDI3Vertical" : "NNEDI3Horizontal", flags);
        break;
    }
    case NeuralProgram::ArtworkResolve:
        pipeline = CreateComputePipeline(*this, NNEDI3Layout, VulkanShaders::NeuralResolve(), "NNEDI3ArtworkResolve", flags);
        break;
    case NeuralProgram::ScreenResolve:
        pipeline = CreateComputePipeline(*this, NNEDI3Layout, VulkanShaders::NeuralScreenResolve(), "NNEDI3ScreenResolve", flags);
        break;
    }
    return pipeline;
}

bool Context::GetTextureRepackLayouts(VkDescriptorSetLayout& set, VkPipelineLayout& layout) const
{
    std::lock_guard lock(NeuralMutex);
    if (!EnsureStorageLayouts(Device, 4, TextureRepackPushBytes, TextureRepackSetLayout, TextureRepackLayout)) return false;
    set = TextureRepackSetLayout;
    layout = TextureRepackLayout;
    return true;
}

VkPipeline Context::GetTextureRepackPipeline(bool splineRGB) const
{
    std::lock_guard lock(NeuralMutex);
    if (!EnsureStorageLayouts(Device, 4, TextureRepackPushBytes, TextureRepackSetLayout, TextureRepackLayout))
        return VK_NULL_HANDLE;
    auto& pipeline = TextureRepackPipelines[splineRGB ? 1u : 0u];
    if (!pipeline)
    {
        const auto source = VulkanShaders::TextureModelAlphaRepack(splineRGB);
        if (!source.empty())
            pipeline = CreateComputePipeline(*this, TextureRepackLayout, source, "TextureModelAlphaRepack");
    }
    return pipeline;
}

bool Context::GetCutsceneCompositeLayouts(VkDescriptorSetLayout& set, VkPipelineLayout& layout) const
{
    std::lock_guard lock(NeuralMutex);
    if (!EnsureStorageLayouts(Device, 5, CutsceneCompositePushBytes, CutsceneCompositeSetLayout, CutsceneCompositeLayout)) return false;
    set = CutsceneCompositeSetLayout;
    layout = CutsceneCompositeLayout;
    return true;
}

VkPipeline Context::GetCutsceneCompositePipeline() const
{
    std::lock_guard lock(NeuralMutex);
    if (!EnsureStorageLayouts(Device, 5, CutsceneCompositePushBytes, CutsceneCompositeSetLayout, CutsceneCompositeLayout))
        return VK_NULL_HANDLE;
    if (!CutsceneCompositePipeline)
        CutsceneCompositePipeline = CreateComputePipeline(*this, CutsceneCompositeLayout,
            VulkanShaders::CutsceneComposite(), "CutsceneComposite");
    return CutsceneCompositePipeline;
}

bool Context::HasCachedCutsceneCompositePipeline() const
{
    std::lock_guard lock(NeuralMutex);
    return CutsceneCompositePipeline != VK_NULL_HANDLE;
}

bool Context::HasCachedTextureRepackPipeline(bool splineRGB) const
{
    std::lock_guard lock(NeuralMutex);
    return TextureRepackPipelines[splineRGB ? 1u : 0u] != VK_NULL_HANDLE;
}

static Context::ArtCNNPipelineKey MakeArtCNNPipelineKey(u32 pass, u32 scale, bool denoise, bool artwork,
                                                        bool preserveAlpha, bool textureRGBA8)
{
    scale = std::clamp(scale, 2u, u32(RendererSettings::MaxVulkanRasterScale));
    const u32 canonicalScale = pass == 11 ? scale : (pass == 10 && scale == 2 ? 2u : 0u);
    const bool canonicalDenoise = pass >= 1 && pass <= 8 ? denoise : false;
    const bool canonicalPreserveAlpha = artwork && (pass == 11 || (pass == 10 && scale == 2)) ? preserveAlpha : false;
    const bool canonicalTextureRGBA8 = pass != 9 ? textureRGBA8 : false;
    return {pass, canonicalScale, canonicalDenoise, artwork, canonicalPreserveAlpha, canonicalTextureRGBA8};
}

bool Context::GetArtCNNLayouts(bool artwork, VkDescriptorSetLayout& set, VkPipelineLayout& layout) const
{
    std::lock_guard lock(NeuralMutex);
    auto& targetSet = artwork ? ArtCNNArtworkSetLayout : ArtCNNScreenSetLayout;
    auto& targetLayout = artwork ? ArtCNNArtworkLayout : ArtCNNScreenLayout;
    const u32 pushBytes = artwork ? ArtCNNArtworkPushBytes : ArtCNNScreenPushBytes;
    if (!EnsureStorageLayouts(Device, 3, pushBytes, targetSet, targetLayout)) return false;
    set = targetSet;
    layout = targetLayout;
    return true;
}

VkPipeline Context::GetArtCNNPipeline(u32 pass, u32 scale, bool denoise, bool artwork,
                                      bool preserveAlpha, bool textureRGBA8) const
{
    if (Device == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    scale = std::clamp(scale, 2u, u32(RendererSettings::MaxVulkanRasterScale));
    if (pass >= (scale == 2 ? 11u : 12u)) return VK_NULL_HANDLE;
    const auto key = MakeArtCNNPipelineKey(pass, scale, denoise, artwork, preserveAlpha, textureRGBA8);
    VkPipelineLayout layout = VK_NULL_HANDLE;
    {
        std::lock_guard lock(NeuralMutex);
        auto& targetSet = artwork ? ArtCNNArtworkSetLayout : ArtCNNScreenSetLayout;
        auto& targetLayout = artwork ? ArtCNNArtworkLayout : ArtCNNScreenLayout;
        const u32 pushBytes = artwork ? ArtCNNArtworkPushBytes : ArtCNNScreenPushBytes;
        if (!EnsureStorageLayouts(Device, 3, pushBytes, targetSet, targetLayout)) return VK_NULL_HANDLE;
        if (const auto it = ArtCNNPipelines.find(key); it != ArtCNNPipelines.end() && it->second != VK_NULL_HANDLE)
            return it->second;
        layout = targetLayout;
    }

    const std::string name = std::string(key.Denoise ? "ArtCNNDN" : "ArtCNN") + std::to_string(pass);
    // Precision is fixed for the device lifetime. A failed FP16 pass can keep
    // its FP32 fallback in the same slot until Reset() drops the entire cache.
    VkPipeline created = CreateCNNPipeline(*this, layout, name.c_str(), pass >= 1 && pass <= 7,
        [&](bool fp16) { return VulkanArtCNNShaders::Pass(pass, scale, denoise, artwork,
            artwork && preserveAlpha, textureRGBA8, fp16); });
    if (!created) return VK_NULL_HANDLE;

    std::lock_guard lock(NeuralMutex);
    if (Device == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    auto& slot = ArtCNNPipelines[key];
    if (!slot)
        slot = created;
    else
        vkDestroyPipeline(Device, created, nullptr);
    return slot;
}

bool Context::HasCachedArtCNNPipeline(u32 pass, u32 scale, bool denoise, bool artwork,
                                      bool preserveAlpha, bool textureRGBA8) const
{
    scale = std::clamp(scale, 2u, u32(RendererSettings::MaxVulkanRasterScale));
    if (pass >= (scale == 2 ? 11u : 12u)) return false;
    const auto key = MakeArtCNNPipelineKey(pass, scale, denoise, artwork, preserveAlpha, textureRGBA8);
    std::lock_guard lock(NeuralMutex);
    const auto it = ArtCNNPipelines.find(key);
    return it != ArtCNNPipelines.end() && it->second != VK_NULL_HANDLE;
}

void Context::CollectArtCNNWarmupJobs(u32 scale, bool denoise, bool artwork, bool preserveAlpha, bool textureRGBA8,
                                      std::vector<PipelineWarmupJob>& jobs) const
{
    if (Device == VK_NULL_HANDLE || scale < 2) return;
    scale = std::clamp(scale, 2u, u32(RendererSettings::MaxVulkanRasterScale));
    const u32 passCount = scale == 2 ? 11u : 12u;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    {
        std::lock_guard lock(NeuralMutex);
        auto& targetSet = artwork ? ArtCNNArtworkSetLayout : ArtCNNScreenSetLayout;
        auto& targetLayout = artwork ? ArtCNNArtworkLayout : ArtCNNScreenLayout;
        const u32 pushBytes = artwork ? ArtCNNArtworkPushBytes : ArtCNNScreenPushBytes;
        if (!EnsureStorageLayouts(Device, 3, pushBytes, targetSet, targetLayout)) return;
        layout = targetLayout;
    }

    for (u32 pass = 0; pass < passCount; ++pass)
    {
        const auto key = MakeArtCNNPipelineKey(pass, scale, denoise, artwork, preserveAlpha, textureRGBA8);
        bool cached = false;
        {
            std::lock_guard lock(NeuralMutex);
            const auto it = ArtCNNPipelines.find(key);
            cached = it != ArtCNNPipelines.end() && it->second != VK_NULL_HANDLE;
        }
        if (cached) continue;
        const bool queued = std::any_of(jobs.begin(), jobs.end(), [&](const PipelineWarmupJob& job) {
            return job.Target == PipelineWarmupJob::Kind::ArtCNN && job.ArtCNNKey == key;
        });
        if (queued) continue;

        const std::string name = std::string(key.Denoise ? "ArtCNNDN" : "ArtCNN") + std::to_string(pass);
        // A failed warmup leaves the slot empty for GetArtCNNPipeline's per-pass retry.
        const bool fp16 = SupportsCNNHalf() && pass >= 1 && pass <= 7;
        const auto source = VulkanArtCNNShaders::Pass(pass, scale, denoise, artwork,
            artwork && preserveAlpha, textureRGBA8, fp16);
        if (source.empty()) continue;
        if (VkShaderModule module = CompileComputeShader(*this, source, name.c_str()))
        {
            PipelineWarmupJob job{};
            job.Target = PipelineWarmupJob::Kind::ArtCNN;
            job.ArtCNNKey = key;
            job.Layout = layout;
            job.Module = module;
            job.Name = name;
            jobs.push_back(std::move(job));
        }
    }
}

void Context::CollectMovieWarmupJobs(int cutsceneMode, u32 scale, std::vector<PipelineWarmupJob>& jobs) const
{
    if (cutsceneMode <= 0 || Device == VK_NULL_HANDLE) return;
    const auto algorithm = RendererSettings::CutsceneAlgorithm(cutsceneMode);
    const bool splineRGB = algorithm == RendererSettings::GLScaleAlgorithm::Spline36;
    const u32 repackSlot = splineRGB ? 1u : 0u;

    // Schedule ArtCNN first when selected so its heavier SPIR-V/pipeline compiles
    // run at the front of the parallel worker pool.
    if (RendererSettings::IsGLArtCNNAlgorithm(algorithm) && scale >= 2)
    {
        CollectArtCNNWarmupJobs(scale, algorithm == RendererSettings::GLScaleAlgorithm::ArtCNNDN,
                                /*artwork=*/true, /*preserveAlpha=*/false, /*textureRGBA8=*/true, jobs);
    }

    // Schedule TextureModelAlphaRepack first so its pipeline build overlaps the
    // raster batch rather than becoming the tail of the worker pool.
    {
        VkPipelineLayout layout = VK_NULL_HANDLE;
        bool needed = false;
        {
            std::lock_guard lock(NeuralMutex);
            if (!TextureRepackPipelines[repackSlot] &&
                EnsureStorageLayouts(Device, 4, TextureRepackPushBytes, TextureRepackSetLayout, TextureRepackLayout))
            {
                layout = TextureRepackLayout;
                needed = true;
            }
        }
        if (needed)
        {
            const auto source = VulkanShaders::TextureModelAlphaRepack(splineRGB);
            if (!source.empty())
            {
                if (VkShaderModule module = CompileComputeShader(*this, source, "TextureModelAlphaRepack"))
                {
                    PipelineWarmupJob job{};
                    job.Target = PipelineWarmupJob::Kind::TextureRepack;
                    job.Key0 = repackSlot;
                    job.Layout = layout;
                    job.Module = module;
                    job.Name = "TextureModelAlphaRepack";
                    jobs.push_back(std::move(job));
                }
            }
        }
    }

    {
        VkPipelineLayout layout = VK_NULL_HANDLE;
        bool needed = false;
        {
            std::lock_guard lock(NeuralMutex);
            if (!CutsceneCompositePipeline &&
                EnsureStorageLayouts(Device, 5, CutsceneCompositePushBytes, CutsceneCompositeSetLayout, CutsceneCompositeLayout))
            {
                layout = CutsceneCompositeLayout;
                needed = true;
            }
        }
        if (needed)
        {
            const auto source = VulkanShaders::CutsceneComposite();
            if (!source.empty())
            {
                if (VkShaderModule module = CompileComputeShader(*this, source, "CutsceneComposite"))
                {
                    PipelineWarmupJob job{};
                    job.Target = PipelineWarmupJob::Kind::CutsceneComposite;
                    job.Layout = layout;
                    job.Module = module;
                    job.Name = "CutsceneComposite";
                    jobs.push_back(std::move(job));
                }
            }
        }
    }

    if (splineRGB) return;

    if (algorithm == RendererSettings::GLScaleAlgorithm::NNEDI3)
    {
        const VkPipelineCreateFlags flags = DispatchBase ? VK_PIPELINE_CREATE_DISPATCH_BASE_BIT : 0;
        constexpr NeuralProgram programs[] = {
            NeuralProgram::Vertical, NeuralProgram::Horizontal, NeuralProgram::ArtworkResolve
        };
        for (const auto program : programs)
        {
            const u32 idx = static_cast<u32>(program);
            VkPipelineLayout layout = VK_NULL_HANDLE;
            bool needed = false;
            {
                std::lock_guard lock(NeuralMutex);
                if (!NNEDI3Pipelines[idx] &&
                    EnsureStorageLayouts(Device, 2, NeuralPushBytes, NNEDI3SetLayout, NNEDI3Layout))
                {
                    layout = NNEDI3Layout;
                    needed = true;
                }
            }
            if (!needed) continue;
            std::string source;
            const char* name = nullptr;
            if (program == NeuralProgram::Vertical) { source = VulkanShaders::NeuralPass(true); name = "NNEDI3Vertical"; }
            else if (program == NeuralProgram::Horizontal) { source = VulkanShaders::NeuralPass(false); name = "NNEDI3Horizontal"; }
            else { source = VulkanShaders::NeuralResolve(); name = "NNEDI3ArtworkResolve"; }
            if (VkShaderModule module = CompileComputeShader(*this, source, name))
            {
                PipelineWarmupJob job{};
                job.Target = PipelineWarmupJob::Kind::NNEDI3;
                job.Key0 = idx;
                job.Layout = layout;
                job.Module = module;
                job.Flags = flags;
                job.Name = name;
                jobs.push_back(std::move(job));
            }
        }
    }
    else if (algorithm == RendererSettings::GLScaleAlgorithm::CuNNy4x32 && scale >= 2)
    {
        for (u32 pass = 0; pass <= 6; ++pass)
        {
            const u32 keyScale = pass == 6 ? scale : 0u;
            // Only opted-in FP16 convolutions may incur a shaderc cache miss
            // here. Keep the existing pack-only policy for FP32 and the resolve.
            const bool fp16 = SupportsCNNHalf() && pass < 6;
            const auto source = VulkanCuNNyShaders::Pass(pass, scale, 1, 1, true, false, fp16, CuNNyVectors);
            if (!fp16 && !HasBuiltinComputeShader(source)) continue;
            VkPipelineLayout layout = VK_NULL_HANDLE;
            bool needed = false;
            {
                std::lock_guard lock(NeuralMutex);
                if (!CuNNyArtworkPipelines[{pass, keyScale}] &&
                    EnsureStorageLayouts(Device, 3, CuNNyArtworkPushBytes, CuNNyArtworkSetLayout, CuNNyArtworkLayout))
                {
                    layout = CuNNyArtworkLayout;
                    needed = true;
                }
            }
            if (!needed) continue;
            const std::string name = "CuNNy4x32Pass" + std::to_string(pass);
            if (VkShaderModule module = CompileComputeShader(*this, source, name.c_str()))
            {
                PipelineWarmupJob job{};
                job.Target = PipelineWarmupJob::Kind::CuNNyArtwork;
                job.Key0 = pass;
                job.Key1 = keyScale;
                job.Layout = layout;
                job.Module = module;
                job.Name = name;
                jobs.push_back(std::move(job));
            }
        }
    }
}

void Context::CommitWarmupJobs(std::vector<PipelineWarmupJob>& jobs) const
{
    if (Device == VK_NULL_HANDLE)
    {
        jobs.clear();
        return;
    }
    for (auto& job : jobs)
    {
        if (job.Module)
        {
            vkDestroyShaderModule(Device, job.Module, nullptr);
            job.Module = VK_NULL_HANDLE;
        }
    }
    std::lock_guard lock(NeuralMutex);
    for (auto& job : jobs)
    {
        if (!job.Pipeline)
        {
            Log(LogLevel::Warn, "Vulkan: startup warmup skipped %s; retaining lazy creation\n", job.Name.c_str());
            continue;
        }
        VkPipeline* slot = nullptr;
        switch (job.Target)
        {
        case PipelineWarmupJob::Kind::CutsceneComposite:
            slot = &CutsceneCompositePipeline;
            break;
        case PipelineWarmupJob::Kind::TextureRepack:
            if (job.Key0 < TextureRepackPipelines.size()) slot = &TextureRepackPipelines[job.Key0];
            break;
        case PipelineWarmupJob::Kind::NNEDI3:
            if (job.Key0 < NNEDI3Pipelines.size()) slot = &NNEDI3Pipelines[job.Key0];
            break;
        case PipelineWarmupJob::Kind::CuNNyArtwork:
            slot = &CuNNyArtworkPipelines[{job.Key0, job.Key1}];
            break;
        case PipelineWarmupJob::Kind::CuNNyHalf:
            if (job.Key0 < CuNNyHalf.size() && job.Key1 < CuNNyHalf[job.Key0].Pipelines.size())
                slot = &CuNNyHalf[job.Key0].Pipelines[job.Key1];
            break;
        case PipelineWarmupJob::Kind::Artwork:
            slot = &ArtworkPipelines[job.ArtworkKey].Pipeline;
            break;
        case PipelineWarmupJob::Kind::ArtCNN:
            slot = &ArtCNNPipelines[job.ArtCNNKey];
            break;
        }
        if (slot && !*slot)
            *slot = job.Pipeline;
        else
            vkDestroyPipeline(Device, job.Pipeline, nullptr);
        job.Pipeline = VK_NULL_HANDLE;
    }
    jobs.clear();
}

Context::~Context()
{
    Reset();
}

static bool CopyBufferAndWait(const Context& context, const Buffer& source, const Buffer& target,
                              const VkBufferCopy& region, bool hostRead)
{
    if (!region.size || ((region.srcOffset | region.dstOffset | region.size) & 3) ||
        region.srcOffset > source.Size || region.size > source.Size-region.srcOffset ||
        region.dstOffset > target.Size || region.size > target.Size-region.dstOffset)
        return false;
    const auto device = context.GetDevice();
    VkCommandBuffer command = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo allocation {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocation.commandPool = context.GetCommandPool(); allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; allocation.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(device,&allocation,&command) != VK_SUCCESS) return false;
    VkFenceCreateInfo fenceInfo {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    bool ok = vkCreateFence(device,&fenceInfo,nullptr,&fence) == VK_SUCCESS;
    VkCommandBufferBeginInfo begin {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    ok = ok && vkBeginCommandBuffer(command,&begin) == VK_SUCCESS;
    if (ok) {
        VkMemoryBarrier barrier {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
                                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&barrier,0,nullptr,0,nullptr);
        vkCmdCopyBuffer(command,source.Handle,target.Handle,1,&region);
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = hostRead ? VK_ACCESS_HOST_READ_BIT : VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
        const VkPipelineStageFlags consumer = hostRead ? VK_PIPELINE_STAGE_HOST_BIT :
            VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,consumer,0,1,&barrier,0,nullptr,0,nullptr);
        ok = vkEndCommandBuffer(command) == VK_SUCCESS;
    }
    if (ok) {
        VkSubmitInfo submit {VK_STRUCTURE_TYPE_SUBMIT_INFO}; submit.commandBufferCount = 1; submit.pCommandBuffers = &command;
        ok = vkQueueSubmit(context.GetQueue(),1,&submit,fence) == VK_SUCCESS &&
             vkWaitForFences(device,1,&fence,VK_TRUE,UINT64_MAX) == VK_SUCCESS;
    }
    if (fence) vkDestroyFence(device,fence,nullptr);
    vkFreeCommandBuffers(device,context.GetCommandPool(),1,&command);
    return ok;
}

bool ReadbackBuffer(const Context& context, const Buffer& source, const Buffer& target,VkDeviceSize offset,VkDeviceSize size,
                    VkDeviceSize targetOffset)
{
    if (!target.Mapped || offset>source.Size) return false;
    return CopyBufferAndWait(context,source,target,{offset,targetOffset,size==VK_WHOLE_SIZE ? source.Size-offset : size},true);
}

bool CopyDeviceBuffer(const Context& context, const Buffer& source, const Buffer& target,
                      const VkBufferCopy& region)
{
    return CopyBufferAndWait(context,source,target,region,false);
}

bool Context::Init()
{
    Reset();

#ifdef _WIN32
    if (!LoadRuntime()) return false;
#endif
    u32 loaderVersion = VK_API_VERSION_1_0;
    const auto enumerateInstanceVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
    // All renderer programs target Vulkan 1.1 / SPIR-V 1.3.
    if (!enumerateInstanceVersion || enumerateInstanceVersion(&loaderVersion) != VK_SUCCESS ||
        loaderVersion < VK_API_VERSION_1_1)
    {
        Log(LogLevel::Warn, "Vulkan unavailable: requires a Vulkan 1.1 loader\n");
        return false;
    }

    VkApplicationInfo applicationInfo = {};
    applicationInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    applicationInfo.pApplicationName = "melonDS";
    applicationInfo.applicationVersion = VK_MAKE_VERSION(1, 1, 0);
    applicationInfo.pEngineName = "melonDS";
    applicationInfo.engineVersion = VK_MAKE_VERSION(1, 1, 0);
    applicationInfo.apiVersion = VK_API_VERSION_1_1;

    const std::vector<VkExtensionProperties> instanceExtensions = EnumerateInstanceExtensions();
    std::vector<const char*> enabledInstanceExtensions;
    VkInstanceCreateFlags instanceFlags = 0;
    if (HasExtension(instanceExtensions, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME))
    {
        enabledInstanceExtensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        instanceFlags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }
    const bool surface = HasExtension(instanceExtensions, VK_KHR_SURFACE_EXTENSION_NAME);
    if (surface)
    {
        enabledInstanceExtensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
        for (const char* name : {"VK_KHR_win32_surface", "VK_KHR_xlib_surface", "VK_KHR_xcb_surface",
                                 "VK_KHR_wayland_surface", "VK_EXT_metal_surface"})
            if (HasExtension(instanceExtensions, name)) enabledInstanceExtensions.push_back(name);
    }
    const bool surfaceQueries = surface && HasExtension(instanceExtensions, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
    bool surfaceMaintenanceKHR = false, surfaceMaintenanceEXT = false;
    if (surfaceQueries)
    {
        enabledInstanceExtensions.push_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
        surfaceMaintenanceKHR = HasExtension(instanceExtensions, "VK_KHR_surface_maintenance1");
        surfaceMaintenanceEXT = HasExtension(instanceExtensions, VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
        if (surfaceMaintenanceKHR) enabledInstanceExtensions.push_back("VK_KHR_surface_maintenance1");
        if (surfaceMaintenanceEXT) enabledInstanceExtensions.push_back(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
    }

    VkInstanceCreateInfo instanceInfo = {};
    instanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instanceInfo.flags = instanceFlags;
    instanceInfo.pApplicationInfo = &applicationInfo;
    instanceInfo.enabledExtensionCount = static_cast<u32>(enabledInstanceExtensions.size());
    instanceInfo.ppEnabledExtensionNames = enabledInstanceExtensions.data();

    VkResult result = vkCreateInstance(&instanceInfo, nullptr, &Instance);
    if (result != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: failed to create instance: %s (%d)\n",
            ResultName(result), result);
        Reset();
        return false;
    }

    u32 deviceCount = 0;
    result = vkEnumeratePhysicalDevices(Instance, &deviceCount, nullptr);
    if (result != VK_SUCCESS || deviceCount == 0)
    {
        Log(LogLevel::Error, "Vulkan: no physical device available: %s (%d)\n",
            ResultName(result), result);
        Reset();
        return false;
    }

    std::vector<VkPhysicalDevice> devices(deviceCount);
    result = vkEnumeratePhysicalDevices(Instance, &deviceCount, devices.data());
    if (result != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: failed to enumerate physical devices: %s (%d)\n",
            ResultName(result), result);
        Reset();
        return false;
    }

    for (VkPhysicalDevice device : devices)
    {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(device, &properties);
        if (properties.apiVersion < VK_API_VERSION_1_1) continue;
        u32 familyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(device, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(device, &familyCount, families.data());

        for (u32 family = 0; family < familyCount; family++)
        {
            const VkQueueFlags required = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
            if ((families[family].queueFlags & required) == required)
            {
                PhysicalDevice = device;
                QueueFamily = family;
                break;
            }
        }
        if (PhysicalDevice != VK_NULL_HANDLE)
            break;
    }

    if (PhysicalDevice == VK_NULL_HANDLE)
    {
        Log(LogLevel::Error, "Vulkan: no Vulkan 1.1 device with a graphics and compute queue is available\n");
        Reset();
        return false;
    }

    const float queuePriority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo = {};
    queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueInfo.queueFamilyIndex = QueueFamily;
    queueInfo.queueCount = 1;
    queueInfo.pQueuePriorities = &queuePriority;

    const std::vector<VkExtensionProperties> deviceExtensions = EnumerateDeviceExtensions(PhysicalDevice);
    std::vector<const char*> enabledDeviceExtensions;
    static constexpr const char* PortabilitySubsetExtension = "VK_KHR_portability_subset";
    if (HasExtension(deviceExtensions, PortabilitySubsetExtension))
        enabledDeviceExtensions.push_back(PortabilitySubsetExtension);

    // KHR and EXT maintenance1 structures are aliases. Use the older spelling
    // so a recent driver does not require the newest Vulkan headers to build.
    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT};
    if (surface && HasExtension(deviceExtensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
    {
        enabledDeviceExtensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
        const bool khr = surfaceMaintenanceKHR && HasExtension(deviceExtensions, "VK_KHR_swapchain_maintenance1");
        const bool ext = surfaceMaintenanceEXT && HasExtension(deviceExtensions, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
        if (khr || ext)
        {
            VkPhysicalDeviceFeatures2 features {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &maintenance};
            vkGetPhysicalDeviceFeatures2(PhysicalDevice, &features);
            if (maintenance.swapchainMaintenance1)
            {
                enabledDeviceExtensions.push_back(khr ? "VK_KHR_swapchain_maintenance1" :
                                                         VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
                WindowPresentation = true;
            }
        }
    }

    VkDeviceCreateInfo deviceInfo = {};
    deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    deviceInfo.pNext = WindowPresentation ? &maintenance : nullptr;
    deviceInfo.queueCreateInfoCount = 1;
    deviceInfo.pQueueCreateInfos = &queueInfo;
    deviceInfo.enabledExtensionCount = static_cast<u32>(enabledDeviceExtensions.size());
    deviceInfo.ppEnabledExtensionNames = enabledDeviceExtensions.data();

    VkPhysicalDeviceFeatures2 supported {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    vkGetPhysicalDeviceFeatures2(PhysicalDevice, &supported);
    VkPhysicalDeviceFeatures enabled {};
    enabled.samplerAnisotropy = supported.features.samplerAnisotropy;
    deviceInfo.pEnabledFeatures = &enabled;
    // Target Vulkan 1.1 with KHR float16 arithmetic. Buffers retain packed uint storage.
    CNNHalf = false;
    VkPhysicalDeviceShaderFloat16Int8Features half {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES};
    if (RequestCNNHalf && HasExtension(deviceExtensions, VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME))
    {
        VkPhysicalDeviceFeatures2 caps {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &half};
        vkGetPhysicalDeviceFeatures2(PhysicalDevice, &caps);
        if (half.shaderFloat16)
        {
            half.shaderInt8 = VK_FALSE;
            half.pNext = WindowPresentation ? &maintenance : nullptr;
            deviceInfo.pNext = &half;
            enabledDeviceExtensions.push_back(VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME);
            deviceInfo.enabledExtensionCount = u32(enabledDeviceExtensions.size());
            deviceInfo.ppEnabledExtensionNames = enabledDeviceExtensions.data();
            CNNHalf = true;
        }
    }
    result = vkCreateDevice(PhysicalDevice, &deviceInfo, nullptr, &Device);
    if (result != VK_SUCCESS && CNNHalf)
    {
        CNNHalf = false;
        deviceInfo.pNext = half.pNext;
        --deviceInfo.enabledExtensionCount;
        Device = VK_NULL_HANDLE;
        result = vkCreateDevice(PhysicalDevice, &deviceInfo, nullptr, &Device);
    }
    if (RequestCNNHalf && !CNNHalf)
        Log(LogLevel::Info, "Vulkan CNN FP16 unavailable, using FP32\n");
    if (result != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: failed to create device: %s (%d)\n",
            ResultName(result), result);
        Reset();
        return false;
    }
    vkGetDeviceQueue(Device, QueueFamily, 0, &Queue);

    VkCommandPoolCreateInfo commandPoolInfo = {};
    commandPoolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    commandPoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    commandPoolInfo.queueFamilyIndex = QueueFamily;
    result = vkCreateCommandPool(Device, &commandPoolInfo, nullptr, &CommandPool);
    if (result != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: failed to create command pool: %s (%d)\n",
            ResultName(result), result);
        Reset();
        return false;
    }

    VkPhysicalDeviceProperties properties = {};
    vkGetPhysicalDeviceProperties(PhysicalDevice, &properties);
    SamplerLimit = enabled.samplerAnisotropy ? properties.limits.maxSamplerAnisotropy : 1.0f;
    if (applicationInfo.apiVersion >= VK_API_VERSION_1_1 && properties.apiVersion >= VK_API_VERSION_1_1)
        DispatchBase = reinterpret_cast<PFN_vkCmdDispatchBase>(vkGetDeviceProcAddr(Device, "vkCmdDispatchBase"));
    Log(LogLevel::Info, "Vulkan: using %s (API %u.%u.%u)\n",
        properties.deviceName,
        VK_API_VERSION_MAJOR(properties.apiVersion),
        VK_API_VERSION_MINOR(properties.apiVersion),
        VK_API_VERSION_PATCH(properties.apiVersion));
    return true;
}

VkPipelineCache Context::GetPipelineCache() const
{
    // Several raster workers can arrive together. Only initialization needs
    // our lock. A cache created with flags=0 is synchronized by Vulkan.
    std::lock_guard lock(PipelineCacheMutex);
    if (!Device || PipelineCacheInitialized) return PipelineCache;
    PipelineCacheInitialized = true;

    const auto create = reinterpret_cast<PFN_vkCreatePipelineCache>(
        vkGetDeviceProcAddr(Device, "vkCreatePipelineCache"));
    if (!create || !vkGetDeviceProcAddr(Device, "vkDestroyPipelineCache") ||
        !vkGetDeviceProcAddr(Device, "vkGetPipelineCacheData")) return VK_NULL_HANDLE;

    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(PhysicalDevice, &properties);
    const PipelineCacheIdentity id(properties);
    VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    try
    {
        const auto data = ShaderCache::Read(ShaderCache::Backend::VulkanPipeline, id.Key());
        if (id.Accepts(data))
        {
            info.initialDataSize = data.size();
            info.pInitialData = data.data();
            if (create(Device, &info, nullptr, &PipelineCache) == VK_SUCCESS)
            {
                InitialPipelineCacheHash = XXH3_64bits(data.data(), data.size());
                return PipelineCache;
            }
            // A driver can reject a structurally valid entry. Start clean.
            info.initialDataSize = 0;
            info.pInitialData = nullptr;
        }
    }
    catch (const std::exception&)
    {
        // Disk access and cache allocation are optional.
    }
    if (create(Device, &info, nullptr, &PipelineCache) != VK_SUCCESS)
        PipelineCache = VK_NULL_HANDLE;
    return PipelineCache;
}

void Context::ReleasePipelineCache(bool save)
{
    // All pipeline workers have joined by teardown. Never serialize or wait
    // for the device on a frame, a swapchain rebuild or a settings change.
    if (PipelineCache && save)
    {
        const auto get = reinterpret_cast<PFN_vkGetPipelineCacheData>(
            vkGetDeviceProcAddr(Device, "vkGetPipelineCacheData"));
        size_t size = 0;
        if (get(Device, PipelineCache, &size, nullptr) == VK_SUCCESS &&
            size > sizeof(VkPipelineCacheHeaderVersionOne) && size <= ShaderCache::MaxEntryBytes)
        {
            try
            {
                std::vector<u8> data(size);
                if (get(Device, PipelineCache, &size, data.data()) == VK_SUCCESS && size == data.size() &&
                    XXH3_64bits(data.data(), size) != InitialPipelineCacheHash)
                {
                    VkPhysicalDeviceProperties properties;
                    vkGetPhysicalDeviceProperties(PhysicalDevice, &properties);
                    const PipelineCacheIdentity id(properties);
                    if (id.Accepts(data))
                        ShaderCache::Write(ShaderCache::Backend::VulkanPipeline, id.Key(), data.data(), size);
                }
            }
            catch (const std::exception&)
            {
                // Preserve the previous file if the snapshot cannot be saved.
            }
        }
    }
    if (PipelineCache)
    {
        const auto destroy = reinterpret_cast<PFN_vkDestroyPipelineCache>(
            vkGetDeviceProcAddr(Device, "vkDestroyPipelineCache"));
        destroy(Device, PipelineCache, nullptr);
        PipelineCache = VK_NULL_HANDLE;
    }
    InitialPipelineCacheHash = 0;
    PipelineCacheInitialized = false;
}

void Context::Reset()
{
    if (Device != VK_NULL_HANDLE)
    {
        const auto idle = vkDeviceWaitIdle(Device);
        ReleasePipelineCache(idle == VK_SUCCESS);
        for (const auto& [key, program] : ArtworkPipelines)
        {
            if (program.Pipeline) vkDestroyPipeline(Device, program.Pipeline, nullptr);
            if (program.Layout) vkDestroyPipelineLayout(Device, program.Layout, nullptr);
            if (program.SetLayout) vkDestroyDescriptorSetLayout(Device, program.SetLayout, nullptr);
        }
        ArtworkPipelines.clear();
        for (const auto& entry : CuNNyArtworkPipelines)
            if (entry.second) vkDestroyPipeline(Device, entry.second, nullptr);
        CuNNyArtworkPipelines.clear();
        for (auto& programs : CuNNyHalf)
        {
            for (auto pipeline : programs.Pipelines)
                if (pipeline) vkDestroyPipeline(Device, pipeline, nullptr);
            if (programs.Layout) vkDestroyPipelineLayout(Device, programs.Layout, nullptr);
            if (programs.SetLayout) vkDestroyDescriptorSetLayout(Device, programs.SetLayout, nullptr);
            programs = {};
        }
        if (CuNNyArtworkLayout) vkDestroyPipelineLayout(Device, CuNNyArtworkLayout, nullptr);
        if (CuNNyArtworkSetLayout) vkDestroyDescriptorSetLayout(Device, CuNNyArtworkSetLayout, nullptr);
        CuNNyArtworkLayout = VK_NULL_HANDLE;
        CuNNyArtworkSetLayout = VK_NULL_HANDLE;
        for (auto& pipeline : NNEDI3Pipelines)
        {
            if (pipeline) vkDestroyPipeline(Device, pipeline, nullptr);
            pipeline = VK_NULL_HANDLE;
        }
        if (NNEDI3Layout) vkDestroyPipelineLayout(Device, NNEDI3Layout, nullptr);
        if (NNEDI3SetLayout) vkDestroyDescriptorSetLayout(Device, NNEDI3SetLayout, nullptr);
        NNEDI3Layout = VK_NULL_HANDLE;
        NNEDI3SetLayout = VK_NULL_HANDLE;
        for (auto& pipeline : TextureRepackPipelines)
        {
            if (pipeline) vkDestroyPipeline(Device, pipeline, nullptr);
            pipeline = VK_NULL_HANDLE;
        }
        if (TextureRepackLayout) vkDestroyPipelineLayout(Device, TextureRepackLayout, nullptr);
        if (TextureRepackSetLayout) vkDestroyDescriptorSetLayout(Device, TextureRepackSetLayout, nullptr);
        TextureRepackLayout = VK_NULL_HANDLE;
        TextureRepackSetLayout = VK_NULL_HANDLE;
        if (CutsceneCompositePipeline) vkDestroyPipeline(Device, CutsceneCompositePipeline, nullptr);
        if (CutsceneCompositeLayout) vkDestroyPipelineLayout(Device, CutsceneCompositeLayout, nullptr);
        if (CutsceneCompositeSetLayout) vkDestroyDescriptorSetLayout(Device, CutsceneCompositeSetLayout, nullptr);
        CutsceneCompositePipeline = VK_NULL_HANDLE;
        CutsceneCompositeLayout = VK_NULL_HANDLE;
        CutsceneCompositeSetLayout = VK_NULL_HANDLE;
        for (const auto& entry : ArtCNNPipelines)
            if (entry.second) vkDestroyPipeline(Device, entry.second, nullptr);
        ArtCNNPipelines.clear();
        if (ArtCNNScreenLayout) vkDestroyPipelineLayout(Device, ArtCNNScreenLayout, nullptr);
        if (ArtCNNScreenSetLayout) vkDestroyDescriptorSetLayout(Device, ArtCNNScreenSetLayout, nullptr);
        if (ArtCNNArtworkLayout) vkDestroyPipelineLayout(Device, ArtCNNArtworkLayout, nullptr);
        if (ArtCNNArtworkSetLayout) vkDestroyDescriptorSetLayout(Device, ArtCNNArtworkSetLayout, nullptr);
        ArtCNNScreenLayout = VK_NULL_HANDLE;
        ArtCNNScreenSetLayout = VK_NULL_HANDLE;
        ArtCNNArtworkLayout = VK_NULL_HANDLE;
        ArtCNNArtworkSetLayout = VK_NULL_HANDLE;
        if (CommandPool != VK_NULL_HANDLE)
            vkDestroyCommandPool(Device, CommandPool, nullptr);
        vkDestroyDevice(Device, nullptr);
    }
    if (Instance != VK_NULL_HANDLE)
        vkDestroyInstance(Instance, nullptr);

    Instance = VK_NULL_HANDLE;
    DispatchBase = nullptr;
    PhysicalDevice = VK_NULL_HANDLE;
    Device = VK_NULL_HANDLE;
    Queue = VK_NULL_HANDLE;
    CommandPool = VK_NULL_HANDLE;
    QueueFamily = 0;
    WindowPresentation = false;
}

bool Context::FindMemoryType(u32 typeMask, VkMemoryPropertyFlags properties,
                             u32& result) const noexcept
{
    VkPhysicalDeviceMemoryProperties memoryProperties = {};
    vkGetPhysicalDeviceMemoryProperties(PhysicalDevice, &memoryProperties);
    for (u32 i = 0; i < memoryProperties.memoryTypeCount; i++)
    {
        if ((typeMask & (1u << i)) &&
            (memoryProperties.memoryTypes[i].propertyFlags & properties) == properties)
        {
            result = i;
            return true;
        }
    }
    return false;
}

}
