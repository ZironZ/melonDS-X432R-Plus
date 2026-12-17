// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
namespace melonDS {
inline std::string WithWideBorderRepair(std::string source)
{
#include "OpenGL_shaders/WideBorderRepair.h"
    const std::string marker="// SHARED_WIDE_BORDER_REPAIR";
    const auto at=source.find(marker);
    if(at!=std::string::npos)source.replace(at,marker.size(),kWideBorderRepair);
    return source;
}
}
