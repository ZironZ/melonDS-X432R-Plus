// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

// Caller supplies the immutable decoded source fetch, including cleared padding.
vec4 PadTransparentRGB(ivec2 coord, ivec2 extent, int radius)
{
    vec4 center = FetchPaddingSource(coord);
    if (center.a > 0.0)
    {
        return center;
    }

    // Supply deterministic hidden RGB across the selected reconstruction
    // footprint. Neural and directional scalers inspect more than the
    // immediate alpha frontier; leaving palette-entry-zero RGB inside that
    // footprint lets an arbitrary transparent palette color contaminate the
    // reconstructed contour. Search the original decoded source (never this
    // pass's output) and copy the nearest alpha-present color, averaging only
    // exact-distance ties so the extension has no directional bias. Alpha
    // remains the decoded source fact.
    const int MaxPadRadius = 8;
    int padRadius = clamp(radius, 1, MaxPadRadius);
    int nearestDistance = 0x7FFFFFFF;
    vec3 colorSum = vec3(0.0);
    float sampleCount = 0.0;
    for (int y = -MaxPadRadius; y <= MaxPadRadius; y++)
    {
        if (abs(y) > padRadius)
            continue;

        for (int x = -MaxPadRadius; x <= MaxPadRadius; x++)
        {
            if (abs(x) > padRadius || (x == 0 && y == 0))
                continue;

            ivec2 sampleCoord = coord + ivec2(x, y);
            if (any(lessThan(sampleCoord, ivec2(0))) ||
                any(greaterThanEqual(sampleCoord, extent)))
                continue;

            vec4 sampleColor = FetchPaddingSource(sampleCoord);
            if (sampleColor.a <= 0.0)
                continue;

            int distanceSquared = x * x + y * y;
            if (distanceSquared < nearestDistance)
            {
                nearestDistance = distanceSquared;
                colorSum = sampleColor.rgb;
                sampleCount = 1.0;
            }
            else if (distanceSquared == nearestDistance)
            {
                colorSum += sampleColor.rgb;
                sampleCount += 1.0;
            }
        }
    }

    if (sampleCount > 0.0)
    {
        return vec4(colorSum / sampleCount, center.a);
    }

    // Transparent palette RGB has no semantic meaning. When no visible source
    // exists inside the reconstruction footprint, use a stable neutral value
    // rather than leaking palette entry zero into a nonlinear scaler.
    return vec4(0.0, 0.0, 0.0, center.a);
}
