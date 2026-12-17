// Copyright 2026 Zeon
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
namespace melonDS
{
inline std::string WithBGSourceFiltering(std::string source)
{
#include "OpenGL_shaders/Spline36Weights.h"
#include "OpenGL_shaders/BGSourceSpline36.h"
#include "OpenGL_shaders/BGSourceCoverage.h"
    const std::string marker="// SHARED_BG_SOURCE_SPLINE36";
    const auto at=source.find(marker);
    if(at!=std::string::npos) source.replace(at,marker.size(),std::string(kSpline36Weights)+kBGSourceSpline36+kBGSourceCoverage);
    return source;
}
}
