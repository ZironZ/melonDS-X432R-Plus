// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
namespace melonDS
{
inline std::string WithPixelCenterSampling(std::string source)
{
#include "OpenGL_shaders/PixelCenterSampling.h"
    const std::string marker="// SHARED_PIXEL_CENTER_SAMPLING";
    const auto offset=source.find(marker);
    if(offset!=std::string::npos)source.replace(offset,marker.size(),kPixelCenterSampling);
    return source;
}
}
