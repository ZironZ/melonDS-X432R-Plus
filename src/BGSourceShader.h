// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
namespace melonDS
{
inline std::string WithBGSourceTexel(std::string source)
{
#include "OpenGL_shaders/BGSourceTexel.h"
    const std::string marker = "// SHARED_BG_SOURCE_TEXEL";
    source.replace(source.find(marker), marker.size(), kBGSourceTexel);
    return source;
}

inline std::string WithBGSourceSpline36(std::string source)
{
#include "OpenGL_shaders/BGSourceSpline36.h"
    const std::string marker = "// SHARED_BG_SOURCE_SPLINE36";
    source.replace(source.find(marker), marker.size(), kBGSourceSpline36);
    return source;
}
}
