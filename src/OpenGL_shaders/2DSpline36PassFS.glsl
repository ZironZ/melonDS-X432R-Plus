// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

// Appended to the common filter for native 256x192 RGBA8 screen products.
#ifdef SPLINE36_HORIZONTAL
out uvec4 oRows;
#else
uniform usampler2D Rows;
#endif

void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    // Match FilterSpline36 at texel boundaries, including its source shift.
    vec2 sourceCoord = gl_FragCoord.xy * vec2(textureSize(Source, 0)) / uOutputSize - vec2(0.5) + uSourceShift;
#ifdef SPLINE36_HORIZONTAL
    float source = sourceCoord.x;
#else
    float source = sourceCoord.y;
#endif
    int base = int(floor(source));
    float weights[6];
    float sum = 0.0;
    for (int i = 0; i < 6; ++i)
    {
        weights[i] = Spline36Weight(float(i - 2) - fract(source));
        sum += weights[i];
    }
    vec4 value = vec4(0.0), low = vec4(1.0), high = vec4(0.0);
    for (int i = 0; i < 6; ++i)
    {
#ifdef SPLINE36_HORIZONTAL
        int x = clamp(base + i - 2, 0, textureSize(Source, 0).x - 1);
        vec4 tap = SourceTexel(ivec2(x, pixel.y));
        low = min(low, tap);
        high = max(high, tap);
#else
        int y = clamp(base + i - 2, 0, textureSize(Rows, 0).y - 1);
        uvec4 row = texelFetch(Rows, ivec2(pixel.x, y), 0);
        vec4 tap = vec4(row >> 16u) / 16384.0 - 1.0;
        low = min(low, vec4((row >> 8u) & 255u) / 255.0);
        high = max(high, vec4(row & 255u) / 255.0);
#endif
        value += tap * (weights[i] / sum);
    }
#ifdef SPLINE36_HORIZONTAL
    // Preserve the native byte extrema and the unclamped horizontal sum.
    // Spline36 row sums fit inside the fixed-point range [-1, 3).
    oRows = (uvec4(round((value + 1.0) * 16384.0)) << 16u) |
            (uvec4(round(low * 255.0)) << 8u) | uvec4(round(high * 255.0));
#else
    oColor = clamp(value, low, high);
#endif
}
