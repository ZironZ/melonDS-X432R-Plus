// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

// BEGIN_SHARED_BG_COVERAGE
// Source sampling policy is shared; callers supply texture or buffer access.
#if defined(BG_SOURCE_IS_TEXTURE) || defined(BG_ENHANCED_HANDLE)
#ifndef BG_ENHANCED_HANDLE
#define BG_ENHANCED_HANDLE sampler2D
#define BG_ENHANCED_SIZE(source) textureSize(source, 0)
#define BG_ENHANCED_TEXEL(source, coord, lod) texelFetch(source, coord, lod)
#endif

ivec2 ResolveEnhancedLayerTexel(ivec2 coord, ivec2 texSize,
                                bool clampLayer)
{
    if (!clampLayer && !uLayerFilterNoWrap)
        return WrapLayerTexel(coord, texSize);

    return clamp(coord, ivec2(0), texSize - ivec2(1));
}

vec4 FetchEnhancedLayerBilinear(BG_ENHANCED_HANDLE source, vec2 normalizedCoord,
                                bool clampLayer)
{
    ivec2 enhancedSize = BG_ENHANCED_SIZE(source);
    vec2 texelPos = normalizedCoord * vec2(enhancedSize) - vec2(0.5);
    ivec2 baseCoord = ivec2(floor(texelPos));
    vec2 frac = fract(texelPos);

    vec4 c00 = BG_ENHANCED_TEXEL(source, ResolveEnhancedLayerTexel(
        baseCoord, enhancedSize, clampLayer), 0);
    vec4 c10 = BG_ENHANCED_TEXEL(source, ResolveEnhancedLayerTexel(
        baseCoord + ivec2(1, 0), enhancedSize, clampLayer), 0);
    vec4 c01 = BG_ENHANCED_TEXEL(source, ResolveEnhancedLayerTexel(
        baseCoord + ivec2(0, 1), enhancedSize, clampLayer), 0);
    vec4 c11 = BG_ENHANCED_TEXEL(source, ResolveEnhancedLayerTexel(
        baseCoord + ivec2(1, 1), enhancedSize, clampLayer), 0);

    // Clamping RGB gives the filter valid edge color, but must not extend
    // coverage outside a non-repeating DS background's finite rectangle.
    if (clampLayer)
    {
        c00.a *= FetchLayerDomainTexel(baseCoord, enhancedSize, true);
        c10.a *= FetchLayerDomainTexel(baseCoord + ivec2(1, 0), enhancedSize, true);
        c01.a *= FetchLayerDomainTexel(baseCoord + ivec2(0, 1), enhancedSize, true);
        c11.a *= FetchLayerDomainTexel(baseCoord + ivec2(1, 1), enhancedSize, true);
    }

    return mix(mix(c00, c10, frac.x),
               mix(c01, c11, frac.x), frac.y);
}

#endif

float ConstrainReconstructedCoverage(BG_SOURCE_HANDLE source, vec2 bgpos,
                                     ivec2 texSize, bool clampLayer,
                                     float reconstructedCoverage, out uint footprint)
{
    // Neural alpha can contain very small positive/negative ringing well away
    // from the authored contour.  Preserve its subpixel decision only where
    // the immediate native footprint actually straddles a coverage boundary:
    // unanimous transparent samples prove absence, and unanimous opaque
    // samples prove full coverage.  This is a local support/plateau contract,
    // not a magnitude threshold, so low but legitimate boundary coverage is
    // retained while distant temporal specks cannot become layer candidates.
    vec2 filterPos = (!clampLayer && uLayerFilterNoWrap)
        ? WrapLayerPosition(bgpos, texSize) : bgpos;
    ivec2 baseCoord = ivec2(floor(filterPos - vec2(0.5)));
    float c00 = FetchLayerTexelFiltered(source, baseCoord,
                                        texSize, clampLayer).a;
    float c10 = FetchLayerTexelFiltered(source, baseCoord + ivec2(1, 0),
                                        texSize, clampLayer).a;
    float c01 = FetchLayerTexelFiltered(source, baseCoord + ivec2(0, 1),
                                        texSize, clampLayer).a;
    float c11 = FetchLayerTexelFiltered(source, baseCoord + ivec2(1, 1),
                                        texSize, clampLayer).a;
    // Binary native opacity, in sampling order. Keep orientation so that
    // opposite edges with the same filtered alpha remain distinguishable.
    footprint = uint(dot(vec4(c00, c10, c01, c11), vec4(1.0, 2.0, 4.0, 8.0)));
    float minimumCoverage = min(min(c00, c10), min(c01, c11));
    float maximumCoverage = max(max(c00, c10), max(c01, c11));
    return clamp(reconstructedCoverage, minimumCoverage, maximumCoverage);
}

float ConstrainReconstructedCoverage(BG_SOURCE_HANDLE source, vec2 bgpos,
                                     ivec2 texSize, bool clampLayer,
                                     float reconstructedCoverage)
{
    uint unused;
    return ConstrainReconstructedCoverage(source, bgpos, texSize, clampLayer,
                                         reconstructedCoverage, unused);
}

