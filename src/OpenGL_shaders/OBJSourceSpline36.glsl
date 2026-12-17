// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

// The caller provides a source handle and a transparent-outside fetch.
// Color reconstruction is independent of API resources and screen ownership.
vec4 SampleOBJSourceSpline36(OBJ_SOURCE_HANDLE source, vec2 coord,
                                bool requireNativeCenter)
{
    vec4 nearestColor = FetchOBJSource(source, ivec2(coord));
    if (requireNativeCenter && nearestColor.a <= 0.0)
        return vec4(0.0);

    vec2 srcCoord = coord - vec2(0.5);
    ivec2 baseCoord = ivec2(floor(srcCoord));
    vec2 frac = fract(srcCoord);

    float wx[6];
    float wy[6];
    float wxsum = 0.0;
    float wysum = 0.0;
    for (int i = 0; i < 6; i++)
    {
        wx[i] = Spline36Weight(float(i - 2) - frac.x);
        wy[i] = Spline36Weight(float(i - 2) - frac.y);
        wxsum += wx[i];
        wysum += wy[i];
    }

    vec3 accum = vec3(0.0);
    vec3 minColor = vec3(1.0);
    vec3 maxColor = vec3(0.0);
    float totalWeight = 0.0;

    for (int y = 0; y < 6; y++)
    {
        float wyNorm = wy[y] / wysum;
        for (int x = 0; x < 6; x++)
        {
            float weight = (wx[x] / wxsum) * wyNorm;
            vec4 sampleColor = FetchOBJSource(source, baseCoord + ivec2(x - 2, y - 2));
            if (sampleColor.a <= 0.0)
                continue;

            accum += sampleColor.rgb * weight;
            minColor = min(minColor, sampleColor.rgb);
            maxColor = max(maxColor, sampleColor.rgb);
            totalWeight += weight;
        }
    }

    if (abs(totalWeight) <= 0.00001)
        return nearestColor;

    vec3 color = clamp(accum / totalWeight, minColor, maxColor);
    return vec4(clamp(color, 0.0, 1.0), nearestColor.a);
}
