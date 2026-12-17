// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VULKANWINDOWCOMPOSITOR_H
#define VULKANWINDOWCOMPOSITOR_H

#include <array>
#include <vector>
#include <memory>
#include "VulkanSupport.h"

namespace melonDS::Vulkan
{

// Generic window pixels, in top-to-bottom BGRA8 order. A GPU source must remain
// alive and unchanged until the submission containing Record() has completed.
struct WindowPixels
{
    VkDescriptorBufferInfo Buffer {};
    const u32* CPU = nullptr;
    u32 Width = 0, Height = 0;
    u32 FirstPixel = 0;
    u32 RowStride = 0; // pixels; zero means Width. Supports a view into a padded/cropped source.
    u32 TemporalMode = 0, FrameNumber = 0; // optional source-space history; overlays default off
};

struct WindowQuad
{
    // Top-left, top-right, bottom-left, bottom-right, in target pixel coordinates.
    std::array<float, 8> Corners {};
    u32 Source = 0;
    bool Linear = false;
    bool Opaque = true;
    float Sharpen = 0.0f;
};

// Records a graphics pass into a reusable UNORM target. No window-system or
// emulation knowledge lives here. The caller serializes Prepare/Resize/destruction
// against GPU use and submits the recorded commands on the context's queue.
class WindowHistory;
class WindowCompositor
{
public:
    explicit WindowCompositor(Context& context);
    ~WindowCompositor();
    bool Init();
    static bool SupportsSharpen(const WindowPixels& source,const WindowQuad& quad);
    bool Resize(u32 width, u32 height, VkFormat format = VK_FORMAT_B8G8R8A8_UNORM);
    bool Prepare(const std::vector<WindowPixels>& sources);
    void Record(VkCommandBuffer command, const std::vector<WindowQuad>& quads);
    VkImage GetImage() const { return Image; }
    VkExtent2D GetExtent() const { return Extent; }
    VkFormat GetFormat() const { return Format; }

private:
    void DestroyTarget();
    Context& Ctx;
    VkExtent2D Extent {};
    VkFormat Format = VK_FORMAT_UNDEFINED;
    VkImage Image = VK_NULL_HANDLE;
    VkDeviceMemory Memory = VK_NULL_HANDLE;
    VkImageView View = VK_NULL_HANDLE;
    VkFramebuffer Framebuffer = VK_NULL_HANDLE;
    VkRenderPass Pass = VK_NULL_HANDLE;
    VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    VkDescriptorPool Pool = VK_NULL_HANDLE;
    VkPipeline Pipeline[8] {}; // opaque/alpha, sharpening, then temporal variants
    Buffer Upload;
    Buffer DeviceUpload;
    VkDeviceSize UploadBytes = 0;
    VkPhysicalDeviceLimits Limits {};
    std::vector<WindowPixels> Sources;
    std::vector<VkDescriptorSet> Sets;
    std::unique_ptr<WindowHistory> History;
};

}
#endif
