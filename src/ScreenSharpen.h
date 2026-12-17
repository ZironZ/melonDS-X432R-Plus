// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>

namespace melonDS::ScreenEffects
{
inline float SharpenAmount(int strength)
{
    switch(strength)
    {
    case 1:return 0.15f;
    case 2:return 0.25f;
    case 3:return 0.35f;
    case 4:return 0.50f;
    default:return 0.0f;
    }
}

// Source sampling and history stay with the presenter. This kernel operates
// on already sampled normalized channel values in their existing color space.
inline std::string WithSharpen(std::string source)
{
    constexpr const char* kernel=R"(
vec3 SharpenScreenColor(vec3 color, vec3 left, vec3 right, vec3 up, vec3 down, float amount)
{
    vec3 edge = color * 4.0 - left - right - up - down;
    return clamp(color + edge * amount, 0.0, 1.0);
}
)";
    const std::string marker="// SHARED_SCREEN_SHARPEN";
    const auto offset=source.find(marker);
    if(offset!=std::string::npos)source.replace(offset,marker.size(),kernel);
    return source;
}
}
