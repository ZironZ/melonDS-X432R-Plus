// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
namespace melonDS
{
inline std::string WithLayerCompositionRules(std::string source)
{
#include "OpenGL_shaders/LayerCompositionRules.h"
    const std::string marker = "// SHARED_LAYER_COMPOSITION_RULES";
    const auto offset = source.find(marker);
    if (offset != std::string::npos) source.replace(offset, marker.size(), kLayerCompositionRules);
    return source;
}
}
