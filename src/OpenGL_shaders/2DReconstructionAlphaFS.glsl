// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#version 140

#ifndef VULKAN_SOURCE_RECONSTRUCTION
uniform sampler2D Source;
uniform vec2 uOutputSize;
uniform bool uBilinear;
out vec4 oColor;
#define SOURCE_SIZE textureSize(Source, 0)
#define SOURCE_ALPHA(p) texelFetch(Source, p, 0).a
#endif

float maskAt(ivec2 p)
{
    return SOURCE_ALPHA(clamp(p, ivec2(0), SOURCE_SIZE - 1));
}

float ReconstructAlpha(vec2 outputPixel)
{
    vec2 p = outputPixel * vec2(SOURCE_SIZE) / uOutputSize;
    float a = maskAt(ivec2(floor(p)));
    if (uBilinear)
    {
        p -= vec2(0.5);
        ivec2 b = ivec2(floor(p));
        vec2 f = fract(p);
        a = mix(mix(maskAt(b), maskAt(b + ivec2(1, 0)), f.x),
                mix(maskAt(b + ivec2(0, 1)), maskAt(b + ivec2(1, 1)), f.x), f.y);
    }
    // Mask-only input keeps reconstruction independent of the RGB artwork.
    return clamp(a, 0.0, 1.0);
}
#ifndef VULKAN_SOURCE_RECONSTRUCTION
void main() { oColor = vec4(ReconstructAlpha(gl_FragCoord.xy)); }
#endif
