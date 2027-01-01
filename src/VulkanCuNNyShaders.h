// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <string>
#include "types.h"

namespace melonDS::VulkanCuNNyShaders
{
std::string Pass(u32 pass, u32 scale, u32 width = 256, u32 height = 192, bool artwork = false, bool nativeLayerAlpha = false, bool fp16 = false, bool expandVectors = false);
}
