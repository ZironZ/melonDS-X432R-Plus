// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "VulkanWindowPresenter.h"

namespace melonDS
{
class VulkanWindowSource
{
public:
    virtual ~VulkanWindowSource() = default;
    virtual Vulkan::Context& GetContext() = 0;
    virtual Vulkan::WindowPresenter* FindWindowPresenter(u64 window) = 0;
    virtual bool AddWindowPresenter(u64 window, VkSurfaceKHR surface) = 0;
    virtual void ReleaseWindowPresenter(u64 window) = 0;
    // A renderer may be between reset/load and its first completed LCD frame.
    virtual bool HasPresentableFrame() const { return true; }
    virtual bool GetWindowPixels(std::vector<Vulkan::WindowPixels>& sources) = 0;
};
}
