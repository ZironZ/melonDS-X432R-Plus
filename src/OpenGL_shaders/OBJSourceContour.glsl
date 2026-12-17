// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

// Reconstruct a mask field independently of RGB and semantic native ownership.
#ifndef OBJ_CONTOUR_BOUNDS_ONLY
float SampleOBJSourceContourAlpha(OBJ_SOURCE_HANDLE source, vec2 coord)
{
    vec2 size = vec2(OBJ_CONTOUR_SIZE(source));
    if (any(lessThan(coord, vec2(0.0))) ||
        any(greaterThanEqual(coord, size)))
        return 0.0;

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

    float alpha = 0.0;
    for (int y = 0; y < 6; y++)
    {
        float wyNorm = wy[y] / wysum;
        for (int x = 0; x < 6; x++)
        {
            float weight = (wx[x] / wxsum) * wyNorm;
            alpha += FetchOBJContourSource(
                source, baseCoord + ivec2(x - 2, y - 2)).a * weight;
        }
    }
    return clamp(alpha, 0.0, 1.0);
}
#endif

// A window has no RGB. Interpolate just the four neighbouring permission
// bits at the transformed output sample, independently of the colour scaler.
float SampleOBJWindowCoverage(OBJ_SOURCE_HANDLE source, vec2 coord)
{
    vec2 position = coord - 0.5;
    ivec2 base = ivec2(floor(position));
    vec2 f = fract(position);
    return mix(mix(FetchOBJContourSource(source, base).a,
                   FetchOBJContourSource(source, base + ivec2(1,0)).a, f.x),
               mix(FetchOBJContourSource(source, base + ivec2(0,1)).a,
                   FetchOBJContourSource(source, base + ivec2(1,1)).a, f.x), f.y);
}

// Preserve authored opaque/empty neighborhoods while allowing reconstructed
// fractional coverage at actual boundaries. Joined neighbors supply context;
// the caller retains each OAM member's finite drawing bounds.
vec2 OBJSourceCoverageBounds(OBJ_SOURCE_HANDLE source, vec2 coord)
{
    ivec2 base = ivec2(floor(coord - vec2(0.5)));
    float minimum = 1.0, maximum = 0.0;
    for (int y = 0; y < 2; ++y) for (int x = 0; x < 2; ++x)
    {
        float alpha = FetchOBJContourSource(source, base + ivec2(x,y)).a;
        minimum = min(minimum, alpha); maximum = max(maximum, alpha);
    }
    return vec2(minimum,maximum);
}
float ConstrainOBJSourceCoverage(OBJ_SOURCE_HANDLE source, vec2 coord, float coverage)
{
    vec2 bounds=OBJSourceCoverageBounds(source,coord);
    return clamp(coverage,bounds.x,bounds.y);
}
