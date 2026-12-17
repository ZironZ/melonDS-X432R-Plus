// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "VulkanFinalUpscale.h"
#include <cstring>

namespace melonDS::TestScenes
{
// Feed arbitrary BGRA8 patterns to the same packed LCD input used by scanout.
// Going through guest VRAM here would quantize the independent GL references.
inline bool FilterBothSlots(const Vulkan::Context& context, VulkanFinalUpscale& filter,
                            const u32* first, const u32* second)
{
    constexpr size_t bytes = 256 * 192 * sizeof(u32);
    Vulkan::Buffer input;
    if (!Vulkan::CreateHostBuffer(context, input, 4 * bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT))
        return false;
    auto* data = static_cast<u8*>(input.Mapped);
    std::memcpy(data, first, bytes);
    std::memcpy(data + bytes, second, bytes);
    std::memcpy(data + 2 * bytes, second, bytes);
    std::memcpy(data + 3 * bytes, first, bytes);
    const bool submitted = filter.RenderGPU(0, {input.Handle, 0, 2 * bytes}, false) &&
                           filter.RenderGPU(1, {input.Handle, 2 * bytes, 2 * bytes}, false);
    const bool ready = filter.Wait();
    Vulkan::DestroyBuffer(context.GetDevice(), input);
    return submitted && ready;
}
}
