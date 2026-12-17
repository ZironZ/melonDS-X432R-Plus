// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
namespace melonDS
{
inline std::string WithOBJSourceLayout(std::string source)
{
#include "OpenGL_shaders/OBJSourceLayout.h"
    const std::string marker="// SHARED_OBJ_SOURCE_LAYOUT";
    const auto offset=source.find(marker);
    if(offset!=std::string::npos)source.replace(offset,marker.size(),kOBJSourceLayout);
    return source;
}
}
