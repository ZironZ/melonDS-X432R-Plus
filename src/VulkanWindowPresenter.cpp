// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanWindowPresenter.h"
#include "Platform.h"
#include <algorithm>
#include <cstring>
#include <chrono>
#include <cmath>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#include <dwmapi.h>
#endif

namespace melonDS::Vulkan
{

WindowPresenter::~WindowPresenter()
{
    Wait();
#ifdef _WIN32
    if (PacingTimer) CloseHandle(PacingTimer);
#endif
    RetireSwapchain();
    const auto device = Ctx.GetDevice();
    if (Command) vkFreeCommandBuffers(device, Ctx.GetCommandPool(), 1, &Command);
    if (DrawFence) vkDestroyFence(device, DrawFence, nullptr);
    if (Acquired) vkDestroySemaphore(device, Acquired, nullptr);
    if (Surface) vkDestroySurfaceKHR(Ctx.GetInstance(), Surface, nullptr);
}

bool WindowPresenter::Init(VkSurfaceKHR surface, uintptr_t window)
{
    NativeWindow = window;
    Surface = surface;
    if (!surface || !Ctx.SupportsWindowPresentation()) return false;
    VkBool32 supported = false;
    if (vkGetPhysicalDeviceSurfaceSupportKHR(Ctx.GetPhysicalDevice(), Ctx.GetQueueFamily(), surface, &supported) != VK_SUCCESS || !supported)
        return false;
    if (!Compositor.Init()) return false;
    const auto device = Ctx.GetDevice();
    VkCommandBufferAllocateInfo allocation {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocation.commandPool = Ctx.GetCommandPool(); allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; allocation.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(device, &allocation, &Command) != VK_SUCCESS) return false;
    VkFenceCreateInfo fence {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkSemaphoreCreateInfo semaphore {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    return vkCreateFence(device, &fence, nullptr, &DrawFence) == VK_SUCCESS &&
           vkCreateSemaphore(device, &semaphore, nullptr, &Acquired) == VK_SUCCESS;
}

bool WindowPresenter::Wait()
{
    if (!DrawPending) return true;
    if (vkWaitForFences(Ctx.GetDevice(), 1, &DrawFence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) return false;
    DrawPending = false;
    return true;
}

void WindowPresenter::RetireSwapchain()
{
    Wait();
    const auto device = Ctx.GetDevice();
    // A draw fence / queue-idle alone does not retire presentation-engine uses.
    // Maintenance1 fences also cover failed out-of-date/surface-lost presents.
    for (auto& image : Images) {
        if (image.Pending) vkWaitForFences(device, 1, &image.Fence, VK_TRUE, UINT64_MAX);
        if (image.Finished) vkDestroySemaphore(device, image.Finished, nullptr);
        if (image.Fence) vkDestroyFence(device, image.Fence, nullptr);
    }
    Images.clear();
    if (Swapchain) vkDestroySwapchainKHR(device, Swapchain, nullptr);
    Swapchain = VK_NULL_HANDLE; HasFrame = false;
}

bool WindowPresenter::Recreate(u32 width, u32 height, bool vsync)
{
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(Ctx.GetPhysicalDevice(), Surface, &caps) != VK_SUCCESS) return false;
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) extent = {
        std::clamp(width, caps.minImageExtent.width, caps.maxImageExtent.width),
        std::clamp(height, caps.minImageExtent.height, caps.maxImageExtent.height)};
    // Minimized windows have no drawable surface. Keep the previous resources.
    if (!extent.width || !extent.height) { RecreateNeeded = true; return true; }
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return false;
    u32 count = 0;
    if (vkGetPhysicalDeviceSurfaceFormatsKHR(Ctx.GetPhysicalDevice(), Surface, &count, nullptr) != VK_SUCCESS || !count) return false;
    std::vector<VkSurfaceFormatKHR> formats(count);
    if (vkGetPhysicalDeviceSurfaceFormatsKHR(Ctx.GetPhysicalDevice(), Surface, &count, formats.data()) != VK_SUCCESS) return false;
    auto chosen = formats.end();
    for (VkFormat format : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB}) {
        chosen = std::find_if(formats.begin(), formats.end(), [&](auto f) {
            return f.format == format && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        });
        if (chosen != formats.end()) break;
    }
    if (chosen == formats.end()) return false;
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!vsync) {
        if (vkGetPhysicalDeviceSurfacePresentModesKHR(Ctx.GetPhysicalDevice(), Surface, &count, nullptr) != VK_SUCCESS) return false;
        std::vector<VkPresentModeKHR> modes(count);
        if (vkGetPhysicalDeviceSurfacePresentModesKHR(Ctx.GetPhysicalDevice(), Surface, &count, modes.data()) != VK_SUCCESS) return false;
        if (std::find(modes.begin(),modes.end(),VK_PRESENT_MODE_IMMEDIATE_KHR) != modes.end()) mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
        else if (std::find(modes.begin(),modes.end(),VK_PRESENT_MODE_MAILBOX_KHR) != modes.end()) mode = VK_PRESENT_MODE_MAILBOX_KHR;
    }
    RetireSwapchain();
    VkSwapchainCreateInfoKHR info {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    info.surface = Surface; info.minImageCount = std::max(2u, caps.minImageCount);
    if (caps.maxImageCount) info.minImageCount = std::min(info.minImageCount,caps.maxImageCount);
    info.imageFormat = chosen->format; info.imageColorSpace = chosen->colorSpace;
    info.imageExtent = extent; info.imageArrayLayers = 1; info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.preTransform = caps.currentTransform;
    info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & info.compositeAlpha))
        info.compositeAlpha = static_cast<VkCompositeAlphaFlagBitsKHR>(caps.supportedCompositeAlpha & (~caps.supportedCompositeAlpha + 1));
    info.presentMode = mode; info.clipped = VK_TRUE;
    const auto device = Ctx.GetDevice();
    if (vkCreateSwapchainKHR(device, &info, nullptr, &Swapchain) != VK_SUCCESS) return false;
    if (vkGetSwapchainImagesKHR(device, Swapchain, &count, nullptr) != VK_SUCCESS) return false;
    std::vector<VkImage> images(count);
    if (vkGetSwapchainImagesKHR(device, Swapchain, &count, images.data()) != VK_SUCCESS) return false;
    Images.resize(count);
    VkSemaphoreCreateInfo semaphore {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fence {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    for (u32 i=0;i<count;++i) {
        Images[i].Image = images[i];
        if (vkCreateSemaphore(device,&semaphore,nullptr,&Images[i].Finished) != VK_SUCCESS ||
            vkCreateFence(device,&fence,nullptr,&Images[i].Fence) != VK_SUCCESS) return false;
    }
    // Rendering always uses UNORM. Copying compatible bytes to an SRGB swapchain
    // avoids an extra gamma conversion relative to the existing Qt/GL windows.
    VkFormat targetFormat = chosen->format == VK_FORMAT_R8G8B8A8_UNORM || chosen->format == VK_FORMAT_R8G8B8A8_SRGB ?
                            VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_UNORM;
    if (!Compositor.Resize(extent.width,extent.height,targetFormat)) return false;
    Platform::Log(Platform::LogLevel::Info,"Vulkan window: %ux%u, format %u, present mode %u, %u images\n",
                  extent.width,extent.height,chosen->format,mode,count);
    RequestedWidth = width; RequestedHeight = height; VSync=vsync; LastInterval=0; RecreateNeeded = false;
    return true;
}

void WindowPresenter::WaitUntil(std::chrono::steady_clock::time_point deadline)
{
    const auto now=std::chrono::steady_clock::now();
    if (deadline<=now) return;
#ifdef _WIN32
    // The default Windows sleep quantum can span most of a refresh. A local
    // high-resolution waitable timer avoids changing the system timer period.
    if (!PacingTimer && !TimerUnavailable)
    {
        PacingTimer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,SYNCHRONIZE|TIMER_MODIFY_STATE);
        TimerUnavailable=PacingTimer==nullptr;
    }
    if (PacingTimer)
    {
        LARGE_INTEGER relative;
        relative.QuadPart=-std::chrono::ceil<std::chrono::duration<s64,std::ratio<1,10000000>>>(deadline-now).count();
        if (SetWaitableTimer(PacingTimer,&relative,0,nullptr,nullptr,FALSE) &&
            WaitForSingleObject(PacingTimer,INFINITE)==WAIT_OBJECT_0) return;
    }
#endif
    std::this_thread::sleep_until(deadline);
}

bool WindowPresenter::Present(u32 width, u32 height, int interval,
                              const std::vector<WindowPixels>& sources, const std::vector<WindowQuad>& quads, double refreshHz)
{
    Presented = false; PresentUS = 0;
    if (interval<0 || interval>20 || (interval>1 && (!std::isfinite(refreshHz) || refreshHz<1))) return false;
    if (!Wait()) return false;
    if (!width || !height) {LastInterval=0;return true;}
    if (RecreateNeeded || width != RequestedWidth || height != RequestedHeight || (interval>0) != VSync)
        if (!Recreate(width,height,interval>0)) return false;
    if (RecreateNeeded) return true;
    const auto device=Ctx.GetDevice();
    const auto extent = Compositor.GetExtent();
    auto adjusted = quads;
    for (auto& quad : adjusted) for (u32 i=0;i<4;++i) {
        quad.Corners[i*2] *= float(extent.width)/width; quad.Corners[i*2+1] *= float(extent.height)/height;
    }
    for(const auto& quad:adjusted)if(quad.Sharpen>0&&
        (quad.Source>=sources.size()||!WindowCompositor::SupportsSharpen(sources[quad.Source],quad)))
    {
        Platform::Log(Platform::LogLevel::Warn,"Vulkan window: sharpening requires a finite rectangular screen transform; retaining Qt/OpenGL presentation\n");
        return false;
    }
    if (!Compositor.Prepare(sources)) return false;
    u32 index;
    VkResult result = vkAcquireNextImageKHR(device,Swapchain,100000000,Acquired,VK_NULL_HANDLE,&index);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) { RecreateNeeded = true; return true; }
    if (result == VK_TIMEOUT || result == VK_NOT_READY) return true;
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) return false;
    RecreateNeeded = result == VK_SUBOPTIMAL_KHR;
    auto& image = Images[index];
    if (image.Pending) {
        if (vkWaitForFences(device,1,&image.Fence,VK_TRUE,UINT64_MAX) != VK_SUCCESS) return false;
        image.Pending = false;
    }
    vkResetFences(device,1,&image.Fence);
    vkResetCommandBuffer(Command,0);
    VkCommandBufferBeginInfo begin {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(Command,&begin) != VK_SUCCESS) return false;
    Compositor.Record(Command,adjusted);
    VkImageMemoryBarrier barrier {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image.Image; barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    // Chain the layout transition after the acquire semaphore's TRANSFER wait.
    vkCmdPipelineBarrier(Command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
    VkImageCopy copy {};
    copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,0,0,1}; copy.extent = {extent.width,extent.height,1};
    vkCmdCopyImage(Command,Compositor.GetImage(),VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,image.Image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; barrier.dstAccessMask = 0;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    vkCmdPipelineBarrier(Command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,0,0,nullptr,0,nullptr,1,&barrier);
    if (vkEndCommandBuffer(Command) != VK_SUCCESS) return false;
    vkResetFences(device,1,&DrawFence);
    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submit {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount = 1; submit.pWaitSemaphores = &Acquired; submit.pWaitDstStageMask = &waitStage;
    submit.commandBufferCount = 1; submit.pCommandBuffers = &Command;
    submit.signalSemaphoreCount = 1; submit.pSignalSemaphores = &image.Finished;
    if (vkQueueSubmit(Ctx.GetQueue(),1,&submit,DrawFence) != VK_SUCCESS) return false;
    DrawPending = true;
    VkSwapchainPresentFenceInfoEXT presentFence {VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT};
    presentFence.swapchainCount = 1; presentFence.pFences = &image.Fence;
    VkPresentInfoKHR present {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR}; present.pNext = &presentFence;
    present.waitSemaphoreCount = 1; present.pWaitSemaphores = &image.Finished;
    present.swapchainCount = 1; present.pSwapchains = &Swapchain; present.pImageIndices = &index;
    // Schedule one FIFO present on the refresh grid of the window's current
    // monitor. An accumulated deadline avoids adding rendering time to each
    // interval. A missed refresh starts a new cadence without catch-up.
    const auto presentStart = std::chrono::steady_clock::now();
    if (interval > 1)
    {
        using Clock = std::chrono::steady_clock;
        const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(interval / refreshHz));
        if (interval!=LastInterval || refreshHz!=LastRefreshHz || presentStart>=NextPresent+period/interval)
        {
            NextPresent=presentStart;
#ifdef _WIN32
            // DWM reports timing for the primary monitor. Aim between latches
            // there when its measured period agrees with the window's display.
            MONITORINFO monitor{sizeof(monitor)};
            DWM_TIMING_INFO timing{}; timing.cbSize=sizeof(timing);
            LARGE_INTEGER frequency{},ticks{};
            if (NativeWindow && GetMonitorInfoW(MonitorFromWindow(reinterpret_cast<HWND>(NativeWindow),MONITOR_DEFAULTTONULL),&monitor) &&
                (monitor.dwFlags&MONITORINFOF_PRIMARY) && SUCCEEDED(DwmGetCompositionTimingInfo(nullptr,&timing)) &&
                timing.qpcRefreshPeriod && QueryPerformanceFrequency(&frequency) && QueryPerformanceCounter(&ticks) &&
                std::abs(double(frequency.QuadPart)/timing.qpcRefreshPeriod-refreshHz)<0.2)
            {
                const s64 refresh=static_cast<s64>(timing.qpcRefreshPeriod);
                const s64 offset=(static_cast<s64>(timing.qpcVBlank)+refresh/2-ticks.QuadPart)%refresh;
                NextPresent=Clock::now()+std::chrono::duration_cast<Clock::duration>(
                    std::chrono::duration<double>(double(offset<0?offset+refresh:offset)/frequency.QuadPart));
            }
#endif
        }
        WaitUntil(NextPresent);
        NextPresent+=period;
    }
    const bool intervalChanged=interval!=LastInterval || refreshHz!=LastRefreshHz;
    result = vkQueuePresentKHR(Ctx.GetQueue(),&present);
    if (interval>1 && intervalChanged && (result==VK_SUCCESS || result==VK_SUBOPTIMAL_KHR))
        Platform::Log(Platform::LogLevel::Info,"Vulkan window: native VSync interval %d (%.3f Hz)\n",interval,refreshHz);
    LastInterval=interval;
    LastRefreshHz=refreshHz;
    PresentUS += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-presentStart).count();
    Presented = result==VK_SUCCESS || result==VK_SUBOPTIMAL_KHR;
    if(!SharpenReported&&(result==VK_SUCCESS||result==VK_SUBOPTIMAL_KHR)&&
       std::any_of(adjusted.begin(),adjusted.end(),[](const auto& quad){return quad.Sharpen>0;}))
    {
        SharpenReported=true;
        Platform::Log(Platform::LogLevel::Info,"Vulkan window: native sharpening active\n");
    }
    // Even OUT_OF_DATE / SURFACE_LOST enqueues the semaphore waits and fence.
    image.Pending = result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR ||
                    result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_ERROR_SURFACE_LOST_KHR;
    if (result == VK_SUBOPTIMAL_KHR || result == VK_ERROR_OUT_OF_DATE_KHR) RecreateNeeded = true;
    else if (result != VK_SUCCESS) return false;
    HasFrame = true;
    // The caller retains source buffers until Wait(). Completed renderer slots
    // allow the following emulation frame to overlap these fragment reads. Like
    // GL swap, returning from presentation does not mean scanout has completed.
    return true;
}

bool WindowPresenter::Readback(std::vector<u32>& bgra, u32& width, u32& height)
{
    if (!HasFrame || !Wait()) return false;
    const auto extent = Compositor.GetExtent(); width = extent.width; height = extent.height;
    Buffer output;
    if (!CreateHostBuffer(Ctx,output,VkDeviceSize(width)*height*4,VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return false;
    const auto device = Ctx.GetDevice();
    vkResetCommandBuffer(Command,0);
    VkCommandBufferBeginInfo begin {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bool ok = vkBeginCommandBuffer(Command,&begin) == VK_SUCCESS;
    if (ok) {
        VkBufferImageCopy copy {}; copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,0,0,1}; copy.imageExtent = {width,height,1};
        vkCmdCopyImageToBuffer(Command,Compositor.GetImage(),VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,output.Handle,1,&copy);
        VkMemoryBarrier host {VK_STRUCTURE_TYPE_MEMORY_BARRIER}; host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(Command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&host,0,nullptr,0,nullptr);
        ok = vkEndCommandBuffer(Command) == VK_SUCCESS;
    }
    if (ok) {
        vkResetFences(device,1,&DrawFence);
        VkSubmitInfo submit {VK_STRUCTURE_TYPE_SUBMIT_INFO}; submit.commandBufferCount = 1; submit.pCommandBuffers = &Command;
        ok = vkQueueSubmit(Ctx.GetQueue(),1,&submit,DrawFence) == VK_SUCCESS;
        DrawPending = ok; ok = ok && Wait();
    }
    if (ok) {
        bgra.resize(size_t(width)*height); std::memcpy(bgra.data(),output.Mapped,bgra.size()*4);
        if (Compositor.GetFormat() == VK_FORMAT_R8G8B8A8_UNORM)
            for (auto& pixel : bgra) pixel = (pixel & 0xff00ff00) | ((pixel & 0xff) << 16) | ((pixel >> 16) & 0xff);
    }
    DestroyBuffer(device,output);
    return ok;
}
}
