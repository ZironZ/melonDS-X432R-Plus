// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>

namespace melonDS
{
inline std::string WithOBJSourceSampling(std::string source)
{
#include "OpenGL_shaders/Spline36Weights.h"
#include "OpenGL_shaders/OBJSourceSpline36.h"
#include "OpenGL_shaders/OBJSourceContour.h"
    const auto replace = [&](const char* marker, const char* body) {
        const auto offset = source.find(marker);
        if (offset != std::string::npos) source.replace(offset, std::char_traits<char>::length(marker), body);
    };
    replace("// SHARED_SPLINE36_WEIGHTS", kSpline36Weights);
    replace("// SHARED_OBJ_SOURCE_SPLINE36", kOBJSourceSpline36);
    replace("// SHARED_OBJ_SOURCE_CONTOUR", kOBJSourceContour);
    return source;
}
}
