// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

namespace melonDS::SSAOShader
{
// Each backend supplies readSSAODepth in DS depth units, the raster extent,
// scale, clear depth and buffer mode. Keep the sampling pattern identical.
inline constexpr char Lighting[] = R"(
// Signed horizon elevation. W is approximately proportional to distance.
// For projected Z, use distance from the far plane as an inverse-depth
// estimate. A DS scene can use several projections, so reject big jumps.
vec2 horizon(ivec2 p, float center, float radius)
{
    if (any(lessThan(p, ivec2(0))) || p.x >= OutputWidth || p.y >= OutputHeight)
        return vec2(0.0);
    float z = readSSAODepth(p);
    if (z == float(ClearDepth) || z == 0.0)
        return vec2(0.0);
    float scale = UseWBuffer != 0u ? center : 16777216.0 - center;
    float dz = (center - z) / max(scale, 2048.0);
    float elevation = dz * inversesqrt(dz * dz + radius * radius);
    return vec2(elevation, 1.0 - smoothstep(0.045, 0.15, abs(dz)));
}

float ssaoLight(ivec2 p, float center)
{
    // Opposite elevations cancel along a plane, even on strongly tilted
    // surfaces. Use fixed offsets in DS pixels to avoid temporal noise.
    const vec2 axes[12] = vec2[12](
        vec2(1,0),vec2(0.707,0.707),vec2(0,1),vec2(-0.707,0.707),
        vec2(0.924,0.383),vec2(0.383,0.924),vec2(-0.383,0.924),vec2(-0.924,0.383),
        vec2(0.981,0.195),vec2(0.556,0.831),vec2(-0.195,0.981),vec2(-0.831,0.556));
    const float radii[3] = float[3](0.9, 2.2, 4.2);
    const float weights[3] = float[3](0.45, 0.35, 0.20);
    float occlusion = 0.0;
    for (int a = 0; a < 12; ++a)
    {
        float radius = radii[a / 4];
        ivec2 delta = ivec2(round(axes[a] * (radius * float(RasterScale))));
        vec2 left = horizon(p + delta, center, radius / 192.0);
        vec2 right = horizon(p - delta, center, radius / 192.0);
        // A missing half of a pair would shadow the screen border and
        // silhouettes on sloping ground. Fade both samples together.
        occlusion += max(0.0, left.x + right.x - 0.08)
                   * min(left.y, right.y) * weights[a / 4];
    }
    // Scale after the cap so even the darkest contacts respond linearly.
    return 1.0 - SSAOStrength * min(0.26, occlusion * (0.63 / 4.0));
}
)";

inline const std::string PackedLighting = std::string(R"(
float readSSAODepth(ivec2 p)
{
    return uintBitsToFloat(ResultValue[ResultSSAODepthStart + p.y * ScreenWidth + p.x]);
}
)") + Lighting + R"(
uint shadeLCD(ivec2 p, uint color, uint depth, uint attr)
{
    // Do not shade empty pixels, the clear plane, or blended polygons.
    if ((color >> 24) != 31u || depth == ClearDepth || depth == 0u ||
        (attr & (1u << 22)) != 0u)
        return color;

    float light = ssaoLight(p, readSSAODepth(p));
    uvec3 rgb = (uvec3(color) >> uvec3(0,8,16)) & 63u;
    rgb = uvec3(vec3(rgb) * light + 0.5);
    return (color & 0xff000000u) | rgb.r | (rgb.g << 8) | (rgb.b << 16);
}

// Shade in full view coordinates so samples can cross the DS screen
// boundary. Only the LCD compositor needs a crop of this result.
void storeShadedLCD(ivec2 pixel, uint color, uint depth, uint attr)
{
    uint shaded = shadeLCD(pixel, color, depth, attr);
#ifdef PackedLCD
    uvec4 result = uvec4(shaded, 0u, 0u, 0u);
#else
    uvec3 rgb = (uvec3(shaded) >> uvec3(0,8,16)) & 63u;
    vec4 result = vec4(vec3(rgb) / 63.0, float(color >> 24) / 31.0);
#endif
    imageStore(ShadedLCD, pixel, result);
#if defined(ExpandedView) || defined(Widescreen)
    ivec2 size = ivec2(NativeWidth, NativeHeight);
    ivec2 center = pixel - (ivec2(OutputWidth, OutputHeight) - size) / 2;
    if (all(greaterThanEqual(center, ivec2(0))) && all(lessThan(center, size)))
        imageStore(ShadedCenter, center, result);
#endif
}
)";
}
