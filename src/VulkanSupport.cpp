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
#include "GraphicsPreparation.h"
#include "ShaderCache.h"
#include "VulkanShaderPrograms.h"
#include "VulkanCuNNyShaders.h"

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

#ifdef MELONDS_VULKAN_SHADER_PACK
struct BuiltinShader { u64 High, Low; u32 Offset, Bytes, Words; };
#include "VulkanShaderPack.h"

const BuiltinShader* FindBuiltinShader(const std::string& source)
{
    const auto hash = XXH3_128bits(source.data(), source.size());
    const std::pair key{u64(hash.high64), u64(hash.low64)};
    auto shader = std::lower_bound(std::begin(BuiltinShaders), std::end(BuiltinShaders), key,
        [](const BuiltinShader& entry, const auto& id) { return std::pair{entry.High,entry.Low} < id; });
    return shader != std::end(BuiltinShaders) && shader->High == key.first && shader->Low == key.second ? shader : nullptr;
}
#endif

}

bool HasBuiltinComputeShader(const std::string& source)
{
#ifdef MELONDS_VULKAN_SHADER_PACK
    return FindBuiltinShader(source) != nullptr;
#else
    return false;
#endif
}

VkShaderModule CompileShader(const Context& context, const std::string& shaderSource,
                             VkShaderStageFlagBits stage, const char* name)
{
    NotifyGraphicsPreparation();
#ifdef MELONDS_VULKAN_SHADER_PACK
    if (auto builtin = stage == VK_SHADER_STAGE_COMPUTE_BIT ? FindBuiltinShader(shaderSource) : nullptr)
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

    // Retaining shaderc also retains its GLSL initialization between misses.
    static thread_local ShaderCompiler compiler;
    if (!compiler.Handle || !compiler.Options) return VK_NULL_HANDLE;
    const shaderc_shader_kind kind = stage == VK_SHADER_STAGE_VERTEX_BIT ? shaderc_vertex_shader :
                                     stage == VK_SHADER_STAGE_FRAGMENT_BIT ? shaderc_fragment_shader : shaderc_compute_shader;
    const auto result = shaderc_compile_into_spv(compiler.Handle, shaderSource.c_str(), shaderSource.size(),
        kind, name, "main", compiler.Options);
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
    const auto pipeline = CreateComputePipeline(device, layout, module, flags, specialization);
    vkDestroyShaderModule(device, module, nullptr);
    return pipeline;
}

VkPipeline CreateComputePipeline(VkDevice device, VkPipelineLayout layout, VkShaderModule module,
                                 VkPipelineCreateFlags flags, const VkSpecializationInfo* specialization)
{
    VkComputePipelineCreateInfo info {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.flags = flags;
    info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                  VK_SHADER_STAGE_COMPUTE_BIT, module, "main", specialization};
    info.layout = layout;
    VkPipeline pipeline = VK_NULL_HANDLE;
    const auto result = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);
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

static bool EnsureNeuralLayouts(VkDevice device, u32 bindingCount, u32 pushBytes,
                               VkDescriptorSetLayout& set, VkPipelineLayout& layout)
{
    if (!set)
    {
        VkDescriptorSetLayoutBinding bindings[3]{};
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

bool Context::GetNNEDI3Layouts(VkDescriptorSetLayout& set, VkPipelineLayout& layout) const
{
    std::lock_guard lock(NeuralMutex);
    if (!EnsureNeuralLayouts(Device, 2, NeuralPushBytes, NNEDI3SetLayout, NNEDI3Layout)) return false;
    set = NNEDI3SetLayout;
    layout = NNEDI3Layout;
    return true;
}

bool Context::GetCuNNyArtworkLayouts(VkDescriptorSetLayout& set, VkPipelineLayout& layout) const
{
    std::lock_guard lock(NeuralMutex);
    if (!EnsureNeuralLayouts(Device, 3, CuNNyArtworkPushBytes, CuNNyArtworkSetLayout, CuNNyArtworkLayout)) return false;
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
        pipeline = CreateComputePipeline(*this, CuNNyArtworkLayout,
            VulkanCuNNyShaders::Pass(pass, scale, 1, 1, true, false), name.c_str());
    }
    return pipeline;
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

    result = vkCreateDevice(PhysicalDevice, &deviceInfo, nullptr, &Device);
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
    if (applicationInfo.apiVersion >= VK_API_VERSION_1_1 && properties.apiVersion >= VK_API_VERSION_1_1)
        DispatchBase = reinterpret_cast<PFN_vkCmdDispatchBase>(vkGetDeviceProcAddr(Device, "vkCmdDispatchBase"));
    Log(LogLevel::Info, "Vulkan: using %s (API %u.%u.%u)\n",
        properties.deviceName,
        VK_API_VERSION_MAJOR(properties.apiVersion),
        VK_API_VERSION_MINOR(properties.apiVersion),
        VK_API_VERSION_PATCH(properties.apiVersion));
    return true;
}

void Context::Reset()
{
    if (Device != VK_NULL_HANDLE)
    {
        vkDeviceWaitIdle(Device);
        for (const auto& entry : CuNNyArtworkPipelines)
            if (entry.second) vkDestroyPipeline(Device, entry.second, nullptr);
        CuNNyArtworkPipelines.clear();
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
