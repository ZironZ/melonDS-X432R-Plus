// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "RendererSettings.h"
#include "VulkanSupport.h"

namespace melonDS::VulkanUpscaleShaders
{

std::string XbrzPreprocess(u32 nativeOffset, u32 infoBinding, u32 nativeBinding = 0);
std::string FinalNative(RendererSettings::GLScaleAlgorithm algorithm, u32 scale);
std::string CaptureFilter(RendererSettings::GLScaleAlgorithm algorithm);
std::string TextureSpline36(bool bilinearAlpha=true);
void DispatchXbrzPreprocess(VkCommandBuffer command, VkPipeline pipeline, u32 layers = 2,
                            VkDescriptorBufferInfo dispatches = {});

}
