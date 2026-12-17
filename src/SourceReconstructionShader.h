// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>

namespace melonDS
{
inline std::string WithTransparentRGBPadding(std::string source)
{
#include "OpenGL_shaders/TransparentRGBPadding.h"
    const std::string marker = "// SHARED_TRANSPARENT_RGB_PADDING";
    const auto offset = source.find(marker);
    if (offset != std::string::npos) source.replace(offset, marker.size(), kTransparentRGBPadding);
    return source;
}
}
