// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <string>
#include "types.h"

namespace melonDS::VulkanArtCNNShaders
{

// RGB->YUVA, seven convolutions, depth-to-space, chroma spline, RGB resolve,
// and (above 2x) the final spline. Both screens run as separate Z groups.
std::string Pass(u32 pass, u32 scale, bool denoise,bool artwork=false,bool preserveAlpha=false, bool textureRGBA8 = false, bool fp16 = false);

}
