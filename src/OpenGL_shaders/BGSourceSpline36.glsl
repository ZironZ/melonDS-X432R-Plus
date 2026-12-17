// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef BG_SOURCE_HANDLE
#define BG_SOURCE_IS_TEXTURE
#define BG_SOURCE_HANDLE sampler2D
#define BG_SOURCE_TEXEL(source, coord, extent) texelFetch(source, coord, 0)
#define BG_SOURCE_NEAREST(source, pos, extent) texture(source, pos / vec2(extent))
#endif

vec2 WrapLayerPosition(vec2 coord, ivec2 texSize)
{
    vec2 size = vec2(texSize);
    return coord - (floor(coord / size) * size);
}

ivec2 WrapLayerTexel(ivec2 coord, ivec2 texSize)
{
    return ivec2(WrapLayerPosition(vec2(coord), texSize));
}

vec4 FetchLayerTexelFiltered(BG_SOURCE_HANDLE source, ivec2 coord, ivec2 texSize, bool clampLayer)
{
    if (clampLayer || uLayerFilterNoWrap)
    {
        if (any(lessThan(coord, ivec2(0))) || any(greaterThanEqual(coord, texSize)))
            return vec4(0.0);

        return BG_SOURCE_TEXEL(source, coord, texSize);
    }

    ivec2 wrappedCoord = WrapLayerTexel(coord, texSize);
    if (any(lessThan(wrappedCoord, ivec2(0))) || any(greaterThanEqual(wrappedCoord, texSize)))
        return vec4(0.0);

    return BG_SOURCE_TEXEL(source, wrappedCoord, texSize);
}

vec4 FetchLayerTexelForReconstruction(BG_SOURCE_HANDLE source, ivec2 coord,
                                      ivec2 texSize, bool clampLayer,
                                      bool precomposeBackdrop,
                                      vec3 backdropColor)
{
    vec4 sampleColor = FetchLayerTexelFiltered(source, coord,
                                               texSize, clampLayer);
    if (!precomposeBackdrop)
        return sampleColor;

    return sampleColor.a > 0.0
        ? vec4(sampleColor.rgb, 1.0)
        : vec4(backdropColor, 1.0);
}

float FetchLayerBilinearCoverage(BG_SOURCE_HANDLE source, vec2 bgpos,
                                 ivec2 texSize, bool clampLayer)
{
    vec2 filterPos = (!clampLayer && uLayerFilterNoWrap)
        ? WrapLayerPosition(bgpos, texSize) : bgpos;
    vec2 srcCoord = filterPos - vec2(0.5);
    ivec2 baseCoord = ivec2(floor(srcCoord));
    vec2 frac = fract(srcCoord);

    float c00 = FetchLayerTexelFiltered(source, baseCoord,
                                        texSize, clampLayer).a;
    float c10 = FetchLayerTexelFiltered(source, baseCoord + ivec2(1, 0),
                                        texSize, clampLayer).a;
    float c01 = FetchLayerTexelFiltered(source, baseCoord + ivec2(0, 1),
                                        texSize, clampLayer).a;
    float c11 = FetchLayerTexelFiltered(source, baseCoord + ivec2(1, 1),
                                        texSize, clampLayer).a;
    return clamp(mix(mix(c00, c10, frac.x),
                     mix(c01, c11, frac.x), frac.y), 0.0, 1.0);
}

float FetchLayerDomainTexel(ivec2 coord, ivec2 texSize, bool clampLayer)
{
    if (!clampLayer && !uLayerFilterNoWrap)
        return 1.0;

    return any(lessThan(coord, ivec2(0))) ||
           any(greaterThanEqual(coord, texSize)) ? 0.0 : 1.0;
}

float FetchLayerBilinearDomainCoverage(vec2 bgpos, ivec2 texSize,
                                       bool clampLayer)
{
    vec2 filterPos = (!clampLayer && uLayerFilterNoWrap)
        ? WrapLayerPosition(bgpos, texSize) : bgpos;
    vec2 srcCoord = filterPos - vec2(0.5);
    ivec2 baseCoord = ivec2(floor(srcCoord));
    vec2 frac = fract(srcCoord);

    float c00 = FetchLayerDomainTexel(baseCoord, texSize, clampLayer);
    float c10 = FetchLayerDomainTexel(baseCoord + ivec2(1, 0),
                                      texSize, clampLayer);
    float c01 = FetchLayerDomainTexel(baseCoord + ivec2(0, 1),
                                      texSize, clampLayer);
    float c11 = FetchLayerDomainTexel(baseCoord + ivec2(1, 1),
                                      texSize, clampLayer);
    return clamp(mix(mix(c00, c10, frac.x),
                     mix(c01, c11, frac.x), frac.y), 0.0, 1.0);
}

vec4 FetchLayerSpline36(BG_SOURCE_HANDLE source, vec2 bgpos, ivec2 texSize,
                        bool clampLayer, bool presentationCoverage,
                        bool precomposeBackdrop, vec3 backdropColor)
{
    vec4 nearestColor = BG_SOURCE_NEAREST(source, bgpos, texSize);
    if (precomposeBackdrop && nearestColor.a <= 0.0)
        nearestColor = vec4(backdropColor, 1.0);
    float artCoverage = presentationCoverage && !precomposeBackdrop
        ? FetchLayerBilinearCoverage(source, bgpos, texSize, clampLayer)
        : nearestColor.a;
    float domainCoverage = precomposeBackdrop
        ? FetchLayerBilinearDomainCoverage(bgpos, texSize, clampLayer)
        : artCoverage;
    if (domainCoverage <= 0.0)
        return vec4(0.0);
    if (!precomposeBackdrop && artCoverage <= 0.0)
        return vec4(0.0);

    vec2 filterPos = (!clampLayer && uLayerFilterNoWrap) ? WrapLayerPosition(bgpos, texSize) : bgpos;
    vec2 srcCoord = filterPos - vec2(0.5);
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
            vec4 sampleColor = FetchLayerTexelForReconstruction(
                source, baseCoord + ivec2(x - 2, y - 2),
                texSize, clampLayer, precomposeBackdrop, backdropColor);
            if (sampleColor.a <= 0.0)
                continue;

            accum += sampleColor.rgb * weight;
            minColor = min(minColor, sampleColor.rgb);
            maxColor = max(maxColor, sampleColor.rgb);
            totalWeight += weight;
        }
    }

    vec3 color = totalWeight <= 0.00001
        ? nearestColor.rgb
        : clamp(accum / totalWeight, minColor, maxColor);
    color = clamp(color, 0.0, 1.0);
    return precomposeBackdrop
        ? vec4(color, domainCoverage)
        : vec4(color, artCoverage);
}

