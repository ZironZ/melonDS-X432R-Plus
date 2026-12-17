// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#version 140

#ifndef RESOLVED_OBJ_LIBRARY
uniform sampler2DArray SemanticOBJLayerTex;
uniform sampler2D OrdinaryPresentationTex;
uniform sampler2DArray NativeOrdinaryOBJLayerTex;
uniform int uScaleFactor;
uniform bool uPointRGB;
uniform bool uPointAlpha;
#define PRESENTATION_SCALE (textureSize(OrdinaryPresentationTex, 0).x / 256)

out vec4 oColor;
out vec4 oFlags;
out vec4 oCoverage;

#endif

bool FetchNativeBoundaryCandidate(ivec2 coord,
                                  out vec4 candidateFlags,
                                  out vec4 candidateCoverage)
{
    ivec2 nativeSize = textureSize(NativeOrdinaryOBJLayerTex, 0).xy;
    vec2 sourcePos = (vec2(coord) + vec2(0.5)) /
                     float(uScaleFactor) - vec2(0.5);
    ivec2 p0 = ivec2(floor(sourcePos));
    ivec2 offsets[4] = ivec2[4](
        ivec2(0, 0), ivec2(1, 0),
        ivec2(0, 1), ivec2(1, 1));

    bool foundPresent = false;
    bool foundTransparent = false;
    int boundaryPriority = -1;
    int boundaryMaterial = -1;
    int boundarySpriteIndex = 128;
    int lastSpriteIndex = -1;
    int spriteIDs = 0;
    candidateFlags = vec4(0.0);
    candidateCoverage = vec4(0.0);

    for (int tap = 0; tap < 4; tap++)
    {
        ivec2 sourceCoord = p0 + offsets[tap];
        if (any(lessThan(sourceCoord, ivec2(0))) ||
            any(greaterThanEqual(sourceCoord, nativeSize)))
        {
            foundTransparent = true;
            continue;
        }

        vec4 color = texelFetch(NativeOrdinaryOBJLayerTex,
                                ivec3(sourceCoord, 0), 0);
        if (color.a <= 0.0)
        {
            foundTransparent = true;
            continue;
        }

        vec4 flags = texelFetch(NativeOrdinaryOBJLayerTex,
                                ivec3(sourceCoord, 1), 0);
        vec4 coverage = texelFetch(NativeOrdinaryOBJLayerTex,
                                   ivec3(sourceCoord, 2), 0);
        int material = int(flags.r * 255.0 + 0.5);
        int priority = int(flags.a * 255.0 + 0.5);
        int spriteIndex = int(coverage.b * 255.0 + 0.5);

        // Normal and mode-1 ordinary OBJ use the compositor's existing DS
        // effect equations. Bitmap alpha, mosaic, OBJ-window and affine
        // samples still require their established semantic path.
        if (material > 1 || flags.g > 0.5 || flags.b > 0.5 ||
            coverage.g > 0.5)
            return false;

        if (!foundPresent)
        {
            foundPresent = true;
            boundaryPriority = priority;
            boundaryMaterial = material;
            boundarySpriteIndex = spriteIndex;
            candidateFlags = flags;
            candidateCoverage = coverage;
        }
        else if (priority != boundaryPriority || material != boundaryMaterial)
            return false;
        else if (spriteIndex < boundarySpriteIndex)
        {
            // Keep the frontmost contributor. Existing semantic winners
            // never go through this exterior-only path.
            boundarySpriteIndex = spriteIndex;
            candidateFlags = flags;
            candidateCoverage = coverage;
        }
        lastSpriteIndex = max(lastSpriteIndex, spriteIndex);
        spriteIDs |= 1 << (spriteIndex & 3);
    }

    if (!foundPresent || !foundTransparent) return false;
    if (boundaryMaterial == 0) return true;

    // Equal-priority mode-1 pieces share the same forced blend. Join
    // only consecutive IDs so no intervening OBJ can split their order.
    // One transparent tap leaves at most three contributors. Within a
    // span of two the low bits uniquely identify the middle sprite.
    int span = lastSpriteIndex - boundarySpriteIndex;
    return span <= 1 || (span == 2 &&
        (spriteIDs & (1 << ((boundarySpriteIndex + 1) & 3))) != 0);
}

vec4 SampleOrdinaryPresentation(ivec2 coord)
{
    int scale = PRESENTATION_SCALE;
    if (scale == uScaleFactor)
        return texelFetch(OrdinaryPresentationTex, coord, 0);

    vec2 pos = (vec2(coord) + 0.5) * (float(scale) / float(uScaleFactor));
    vec4 point = texelFetch(OrdinaryPresentationTex, ivec2(floor(pos)), 0);
    if (uPointRGB && uPointAlpha) return point;

    // Interpolate covered color so transparent texels cannot darken the edge.
    // Sprite ownership and DS blend modes are resolved at the output pixel.
    ivec2 edge = ivec2(256, 192) * scale - 1;
    ivec2 base = ivec2(floor(pos - 0.5));
    vec2 f = fract(pos - 0.5);
    vec4 sum = vec4(0.0);
    for (int y = 0; y < 2; ++y)
    for (int x = 0; x < 2; ++x)
    {
        ivec2 p = clamp(base + ivec2(x, y), ivec2(0), edge);
        vec4 tap = texelFetch(OrdinaryPresentationTex, p, 0);
        float weight = (x == 0 ? 1.0 - f.x : f.x) * (y == 0 ? 1.0 - f.y : f.y);
        sum += vec4(tap.rgb * tap.a, tap.a) * weight;
    }
    vec3 rgb = uPointRGB || sum.a == 0.0 ? point.rgb : sum.rgb / sum.a;
    return vec4(rgb, uPointAlpha ? point.a : sum.a);
}

void MergeResolvedOrdinaryOBJ(ivec2 coord, inout vec4 semanticColor,
    inout vec4 semanticFlags, inout vec4 semanticCoverage)
{
    // Layer 2.g is written by the sprite resolver and identifies a hardware
    // affine winner.  Keep affine source reconstruction intact.  Ordinary
    // winners receive RGB and presentation coverage from the one native
    // OAM-resolved ordinary surface, while semantic presence, material alpha,
    // priority, mode and OAM identity remain those of the authoritative
    // output-resolution rasterization.
    bool ordinarySemanticWinner =
        semanticColor.a > 0.0 && semanticCoverage.g <= 0.5;
    if (ordinarySemanticWinner)
    {
        vec4 presentation = SampleOrdinaryPresentation(coord);
        if (presentation.a > (0.5 / 65535.0))
            semanticColor.rgb = presentation.rgb;
        semanticCoverage.r = clamp(presentation.a, 0.0, 1.0);

        // Layer 2.a is presentation capability, not semantic presence.  The
        // compositor consumes it only after the winner and DS effect have
        // been selected.
        semanticCoverage.a = 1.0;
    }
    else if (semanticColor.a <= 0.0)
    {
        vec4 presentation = SampleOrdinaryPresentation(coord);
        vec4 candidateFlags;
        vec4 candidateCoverage;
        if (presentation.a > (0.5 / 65535.0) &&
            FetchNativeBoundaryCandidate(coord,
                                         candidateFlags,
                                         candidateCoverage))
        {
            // This is a presentation candidate, not unconditional ownership.
            // Supplying its locally proven priority/OAM identity lets the
            // ordinary strict compositor decide against every BG, window and
            // effect at this exact output pixel. Presentation alpha is then
            // consumed only after the winner and underlay are known.
            semanticColor = vec4(presentation.rgb, 1.0);
            semanticFlags = candidateFlags;
            semanticCoverage = vec4(clamp(presentation.a, 0.0, 1.0),
                                    0.0,
                                    candidateCoverage.b,
                                    1.0);
        }
    }

}

#ifndef RESOLVED_OBJ_LIBRARY
void main()
{
    ivec2 coord = ivec2(gl_FragCoord.xy);
    vec4 semanticColor = texelFetch(SemanticOBJLayerTex,
                                    ivec3(coord, 0), 0);
    vec4 semanticFlags = texelFetch(SemanticOBJLayerTex,
                                    ivec3(coord, 1), 0);
    vec4 semanticCoverage = texelFetch(SemanticOBJLayerTex,
                                       ivec3(coord, 2), 0);

    MergeResolvedOrdinaryOBJ(coord, semanticColor, semanticFlags, semanticCoverage);

    oColor = semanticColor;
    oFlags = semanticFlags;
    oCoverage = semanticCoverage;
}

#endif
