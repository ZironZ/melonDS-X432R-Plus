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

#include "GPU_Soft.h"
#ifdef OGLRENDERER_ENABLED
#include "GPU_OpenGL.h"
#endif
#ifdef VULKANRENDERER_ENABLED
#include "GPU_VulkanScanout.h"
#include "GPU3D_Vulkan.h"
#endif

#include "RendererBackend.h"
#include "WideMelon.h"

namespace RendererBackend
{

std::unique_ptr<melonDS::Renderer> Create(melonDS::NDS& nds, int renderer, bool enhancedCompositor, bool cnnHalf, bool cuNNyVectors)
{
    switch (renderer)
    {
    case renderer3D_Software:
        return std::make_unique<melonDS::SoftRenderer>(nds);

#ifdef OGLRENDERER_ENABLED
    case renderer3D_OpenGL:
        return std::make_unique<melonDS::GLRenderer>(nds, false, enhancedCompositor, cnnHalf, cuNNyVectors);

    case renderer3D_OpenGLCompute:
        return std::make_unique<melonDS::GLRenderer>(nds, true, enhancedCompositor, cnnHalf, cuNNyVectors);
#endif

#ifdef VULKANRENDERER_ENABLED
    case renderer3D_Vulkan:
    {
        auto backend = std::make_unique<melonDS::VulkanScanoutRenderer>(nds);
        backend->GetContext().RequestCNNHalf = cnnHalf;
        backend->GetContext().CuNNyVectors = cuNNyVectors;
        return backend;
    }
#endif

    default:
        return nullptr;
    }
}

#ifdef VULKANRENDERER_ENABLED
namespace
{
struct VulkanCapabilities
{
    bool Available = false;
    bool Window = false;
    VkPhysicalDeviceLimits Limits{};
};

const VulkanCapabilities& ProbeVulkan()
{
    // Probe only on selection or when opening Video Settings. Use the same
    // device and queue requirements as scanout, without retaining a device.
    static const auto capabilities = [] {
        melonDS::Vulkan::Context probe;
        if (!probe.Init()) return VulkanCapabilities{};
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(probe.GetPhysicalDevice(), &properties);
        return VulkanCapabilities{true, probe.SupportsWindowPresentation(), properties.limits};
    }();
    return capabilities;
}
}
#endif

bool VulkanAvailable()
{
#ifdef VULKANRENDERER_ENABLED
    return ProbeVulkan().Available;
#else
    return false;
#endif
}

bool VulkanWindowAvailable()
{
#ifdef VULKANRENDERER_ENABLED
    return ProbeVulkan().Window;
#else
    return false;
#endif
}

int MaxVulkanScale()
{
#ifdef VULKANRENDERER_ENABLED
    if (VulkanAvailable())
        return melonDS::VulkanRenderer3D::MaxRasterScale(ProbeVulkan().Limits, WideMelon::Width(), WideMelon::Height());
#endif
    return 1;
}

int AvailableRenderer(int renderer)
{
    return renderer == renderer3D_Vulkan && !VulkanAvailable() ? renderer3D_Software : renderer;
}

bool RequiresOpenGL(int renderer)
{
#ifdef OGLRENDERER_ENABLED
    return renderer == renderer3D_OpenGL || renderer == renderer3D_OpenGLCompute;
#else
    return false;
#endif
}

bool RequiresOpenGLView(int renderer, const WideMelon::Configuration& view)
{
#ifdef VULKANRENDERER_ENABLED
    if (renderer == renderer3D_Vulkan && view.Method == WideMelon::GamePatch && !view.Enabled()) return false;
    if (renderer == renderer3D_Vulkan && view.Method == WideMelon::Renderer) return false;
#endif
    return view.NeedsPresentation();
}

}
