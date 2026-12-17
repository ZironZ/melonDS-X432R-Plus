// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VULKANWINDOWPRESENTER_H
#define VULKANWINDOWPRESENTER_H

#include "VulkanWindowCompositor.h"
#include <chrono>

namespace melonDS::Vulkan
{

// A surface is supplied by the frontend and owned here from Init() onward.
// All methods run on the rendering thread or with an explicit render borrow.
// Merely pausing emulation does not stop its paused-window redraws.
class WindowPresenter
{
public:
    explicit WindowPresenter(Context& context) : Ctx(context), Compositor(context) {}
    ~WindowPresenter();
    bool Init(VkSurfaceKHR surface, uintptr_t window = 0);
    // Queues drawing/presentation. Source buffers remain owned by the caller and
    // must survive until Wait(), including settings changes and renderer reset.
    bool Present(u32 width, u32 height, int interval,
                 const std::vector<WindowPixels>& sources, const std::vector<WindowQuad>& quads, double refreshHz=0);
    bool Readback(std::vector<u32>& bgra, u32& width, u32& height);
    bool Wait();
    VkExtent2D GetExtent() const { return Compositor.GetExtent(); }
    u64 GetPresentUS() const { return PresentUS; }
    bool DidPresent() const { return Presented; }

private:
    void WaitUntil(std::chrono::steady_clock::time_point deadline);
    bool Recreate(u32 width, u32 height, bool vsync);
    void RetireSwapchain();
    Context& Ctx;
    WindowCompositor Compositor;
    VkSurfaceKHR Surface = VK_NULL_HANDLE;
    VkSwapchainKHR Swapchain = VK_NULL_HANDLE;
    VkCommandBuffer Command = VK_NULL_HANDLE;
    VkFence DrawFence = VK_NULL_HANDLE;
    VkSemaphore Acquired = VK_NULL_HANDLE;
    struct PresentImage
    {
        VkImage Image = VK_NULL_HANDLE;
        VkSemaphore Finished = VK_NULL_HANDLE;
        VkFence Fence = VK_NULL_HANDLE;
        bool Pending = false;
    };
    std::vector<PresentImage> Images;
    u32 RequestedWidth = 0, RequestedHeight = 0;
    bool VSync=false;
    int LastInterval=0;
    double LastRefreshHz=0;
    uintptr_t NativeWindow=0;
#ifdef _WIN32
    void* PacingTimer=nullptr;
    bool TimerUnavailable=false;
#endif
    std::chrono::steady_clock::time_point NextPresent{};
    bool RecreateNeeded = true, DrawPending = false, HasFrame = false;
    bool SharpenReported = false;
    u64 PresentUS = 0;
    bool Presented = false;
};

}
#endif
