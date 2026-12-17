// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#version 140

uniform sampler2D Source;
uniform ivec2 uSourceSize;
uniform int uPadRadius;
uniform bool uPrecomposeBackdrop;
uniform int uBackdropColor;

out vec4 oColor;

ivec3 ConvertColor(int col)
{
    ivec3 ret;
    ret.r = (col & 0x1F) << 1;
    ret.g = ((col & 0x3E0) >> 4) | (col >> 15);
    ret.b = (col & 0x7C00) >> 9;
    return ret;
}

vec4 FetchPaddingSource(ivec2 p)
{
    return texelFetch(Source, clamp(p, ivec2(0), textureSize(Source, 0) - 1), 0);
}
// SHARED_TRANSPARENT_RGB_PADDING

void main()
{
    ivec2 coord = ivec2(gl_FragCoord.xy);
    ivec2 textureSizeI = textureSize(Source, 0);
    vec4 center = texelFetch(Source,
                             clamp(coord, ivec2(0), textureSizeI - ivec2(1)),
                             0);
    if (uPrecomposeBackdrop)
    {
        vec3 backdropColor = vec3(ConvertColor(uBackdropColor)) / 63.0;
        oColor = center.a > 0.0
            ? vec4(center.rgb, 1.0)
            : vec4(backdropColor, 1.0);
        return;
    }

    oColor = PadTransparentRGB(coord, uSourceSize, uPadRadius);
}
