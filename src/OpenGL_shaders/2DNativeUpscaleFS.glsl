// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#version 140

#ifdef VULKAN_NATIVE_LAYER_UPSCALE
layout(local_size_x=8,local_size_y=8) in;
struct NativeLayerPixel { uint topColor,secondColor,meta; };
struct ReconstructedLayerPixel { uint topColor,secondColor,meta,coverage; };
layout(std430,binding=0) readonly buffer NativeLayers { NativeLayerPixel pixels[]; } nativeLayers;
layout(std430,binding=1) writeonly buffer ReconstructedLayers { ReconstructedLayerPixel pixels[]; } reconstructedLayers;
layout(push_constant) uniform Parameters { uint legacy,firstLayer; } cmd;
#define uScaleFactor int(NativeLayerScale)
#define LegacyFilter(flags) (cmd.legacy != 0u || ((flags) & 128) != 0)
#define NativeLayerSampler uint
const uint NativeTopColorTex=0u,NativeSecondColorTex=1u;
vec4 oTopColor,oSecondColor,oMeta,oCoverage;
ivec2 NativeLayerSize(uint source) { return ivec2(NativeLayerWidth,NativeLayerHeight); }
uint NativeLayerIndex(ivec2 p) {
    return ((gl_GlobalInvocationID.z+cmd.firstLayer)*NativeLayerHeight+uint(p.y))*NativeLayerWidth+uint(p.x);
}
vec4 NativeLayerFetch(uint source,ivec2 p) {
    NativeLayerPixel pixel=nativeLayers.pixels[NativeLayerIndex(p)];
    return unpackUnorm4x8(source==0u?pixel.topColor:pixel.secondColor);
}
#else
uniform sampler2D NativeTopColorTex;
uniform sampler2D NativeSecondColorTex;
uniform sampler2D NativeMetaTex;
uniform int uScaleFactor;
uniform bool uLegacyFilterBehavior;
#define LegacyFilter(flags) uLegacyFilterBehavior
smooth in vec4 fTexcoord;
out vec4 oTopColor;
out vec4 oSecondColor;
out vec4 oMeta;
out vec4 oCoverage;
#define NativeLayerSampler sampler2D
ivec2 NativeLayerSize(sampler2D source) { return textureSize(source,0); }
vec4 NativeLayerFetch(sampler2D source,ivec2 p) { return texelFetch(source,p,0); }
#endif

float Spline36Weight(float x)
{
    x = abs(x);

    if (x < 1.0)
    {
        return (((13.0 / 11.0 * x - 453.0 / 209.0) * x - 3.0 / 209.0) * x + 1.0);
    }
    else if (x < 2.0)
    {
        return (((-6.0 / 11.0 * x + 612.0 / 209.0) * x - 1038.0 / 209.0) * x + 540.0 / 209.0);
    }
    else if (x < 3.0)
    {
        return (((1.0 / 11.0 * x - 159.0 / 209.0) * x + 434.0 / 209.0) * x - 384.0 / 209.0);
    }

    return 0.0;
}

ivec4 ReadMeta(ivec2 coord)
{
#ifdef VULKAN_NATIVE_LAYER_UPSCALE
    ivec2 p=clamp(coord,ivec2(0),ivec2(NativeLayerWidth,NativeLayerHeight)-1);
    uint word=nativeLayers.pixels[NativeLayerIndex(p)].meta;
    return ivec4((uvec4(word)>>uvec4(0,8,16,24))&255u);
#else
    ivec2 metaSize = textureSize(NativeMetaTex, 0);
    ivec2 clampedCoord = clamp(coord, ivec2(0), metaSize - ivec2(1));
    return ivec4(texelFetch(NativeMetaTex, clampedCoord, 0) * 255.0 + 0.5);
#endif
}

bool MatchesTopClass(ivec4 sampleMeta, ivec4 centerMeta)
{
    int samplePackedInfo = sampleMeta.b;
    int centerPackedInfo = centerMeta.b;

    return (sampleMeta.r == centerMeta.r) &&
           (((samplePackedInfo >> 2) & 0x7) == ((centerPackedInfo >> 2) & 0x7)) &&
           ((samplePackedInfo & 0x3) == (centerPackedInfo & 0x3));
}

bool MatchesSecondClass(ivec4 sampleMeta, ivec4 centerMeta)
{
    int samplePackedInfo = sampleMeta.b;
    int centerPackedInfo = centerMeta.b;

    return (sampleMeta.g == centerMeta.g) &&
           (((samplePackedInfo >> 5) & 0x7) == ((centerPackedInfo >> 5) & 0x7));
}

vec4 SampleSpline36(NativeLayerSampler source, vec2 dstCoord, ivec2 centerCoord, ivec4 centerMeta, bool secondLayer, out float exactCoverage)
{
    bool legacy = LegacyFilter(centerMeta.a);
    ivec2 srcSize = NativeLayerSize(source);
    vec2 srcCoord = (dstCoord + vec2(0.5)) / float(uScaleFactor) - vec2(0.5);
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

    vec4 color = vec4(0.0);
    vec4 minColor = vec4(1.0);
    vec4 maxColor = vec4(0.0);
    float totalWeight = 0.0;
    float coverageNumerator = 0.0;
    float coverageDenominator = 0.0;
    for (int y = 0; y < 6; y++)
    {
        float wyNorm = wy[y] / wysum;
        int sampleY = clamp(baseCoord.y + y - 2, 0, srcSize.y - 1);

        for (int x = 0; x < 6; x++)
        {
            float weight = (wx[x] / wxsum) * wyNorm;
            int sampleX = clamp(baseCoord.x + x - 2, 0, srcSize.x - 1);
            ivec2 sampleCoord = ivec2(sampleX, sampleY);
            ivec4 sampleMeta = ReadMeta(sampleCoord);
            bool exactMatch = secondLayer
                ? MatchesSecondClass(sampleMeta, centerMeta)
                : MatchesTopClass(sampleMeta, centerMeta);

            float coverageWeight = max(weight, 0.0);
            coverageDenominator += coverageWeight;
            if (exactMatch)
                coverageNumerator += coverageWeight;

            float classWeight = 1.0;
            if (!legacy)
            {
                classWeight = exactMatch ? 1.0 : 0.0;
                if (classWeight <= 0.0)
                    continue;
            }

            vec4 sampleColor = NativeLayerFetch(source, ivec2(sampleX, sampleY));
            sampleColor.rgb *= sampleColor.a;
            float weightedTap = weight * classWeight;
            color += sampleColor * weightedTap;
            minColor = min(minColor, sampleColor);
            maxColor = max(maxColor, sampleColor);
            totalWeight += weightedTap;
        }
    }

    exactCoverage = legacy ? 1.0 : clamp(coverageNumerator / max(coverageDenominator, 0.00001), 0.0, 1.0);

    if (totalWeight <= 0.00001)
        return NativeLayerFetch(source, centerCoord);

    color /= totalWeight;
    if (!legacy)
        color = clamp(color, minColor, maxColor);
    if (color.a > 0.00001)
        color.rgb /= color.a;

    return clamp(color, 0.0, 1.0);
}

void ReconstructNativeLayers(vec2 dstCoord)
{
    ivec2 metaCoord = ivec2(dstCoord) / uScaleFactor;
    ivec4 centerMeta = ReadMeta(metaCoord);
    float topCoverage = 1.0;
    float secondCoverage = 1.0;

    oTopColor = SampleSpline36(NativeTopColorTex, dstCoord, metaCoord, centerMeta, false, topCoverage);
    oSecondColor = SampleSpline36(NativeSecondColorTex, dstCoord, metaCoord, centerMeta, true, secondCoverage);
    centerMeta.a &= 127;
    oMeta = vec4(centerMeta) / 255.0;
    oCoverage = vec4(topCoverage, secondCoverage, 0.0, 1.0);
}

#if defined(VULKAN_NATIVE_LAYER_TILED_4X)
// Each 8x8 group produces two native rows and two native columns at 4x.
// Keep horizontal sums separate for the two destination rows: adjacent rows
// can have different drawing classes even when their filter taps overlap.
struct HorizontalLayer {
    vec4 color;
    vec4 minimum;
    vec4 maximum;
    vec4 weights; // accepted signed weight, positive and negative matching weights
};
shared HorizontalLayer horizontal[2 * 112];
shared vec2 rowWeights[112];

shared NativeLayerPixel tilePixels[64];
NativeLayerPixel cachedPixel(ivec2 pos) {
    ivec2 start = ivec2(gl_WorkGroupID.xy) * 2 - 3;
    ivec2 offset = clamp(pos - start, ivec2(0), ivec2(7));
    return tilePixels[offset.y * 8 + offset.x];
}
ivec4 cachedMeta(ivec2 pos) {
    return ivec4((uvec4(cachedPixel(pos).meta) >> uvec4(0,8,16,24)) & 255u);
}
void main()
{
    ivec2 origin = ivec2(gl_WorkGroupID.xy) * 8;
    ivec2 src = clamp(origin / 4 - 3 + ivec2(gl_LocalInvocationID.xy), ivec2(0),
                      ivec2(NativeLayerWidth, NativeLayerHeight) - 1);
    tilePixels[gl_LocalInvocationIndex] = nativeLayers.pixels[NativeLayerIndex(src)];
    barrier();
    for (uint rowTap = gl_LocalInvocationIndex; rowTap < 112u; rowTap += 64u) {
        int dstX = origin.x + int(rowTap % 8u);
        int centerY = origin.y / 4 + int(rowTap / 56u);
        int sampleY = clamp(centerY + int(rowTap / 8u % 7u) - 3, 0, int(NativeLayerHeight) - 1);
        ivec4 centerMeta = cachedMeta(ivec2(dstX / 4, centerY));
        bool legacy = LegacyFilter(centerMeta.a);
        float sourceX = (float(dstX) + 0.5) / 4.0 - 0.5;
        float weights[6];
        float sum = 0.0;
        for (int i = 0; i < 6; ++i) {
            weights[i] = Spline36Weight(float(i - 2) - fract(sourceX));
            sum += weights[i];
        }
        HorizontalLayer layers[2];
        for (int k = 0; k < 2; ++k)
            layers[k] = HorizontalLayer(vec4(0), vec4(1), vec4(0), vec4(0));
        vec2 signedWeights = vec2(0);
        for (int i = 0; i < 6; ++i) {
            ivec2 tap = ivec2(clamp(int(floor(sourceX)) + i - 2, 0, int(NativeLayerWidth) - 1), sampleY);
            ivec4 meta = cachedMeta(tap);
            float weight = weights[i] / sum;
            vec2 parts = vec2(max(weight, 0.0), min(weight, 0.0));
            signedWeights += parts;
            for (int k = 0; k < 2; ++k) {
                bool matches = k == 0 ? MatchesTopClass(meta, centerMeta) : MatchesSecondClass(meta, centerMeta);
                if (matches) layers[k].weights.yz += parts;
                if (legacy || matches) {
                    vec4 color = unpackUnorm4x8(k == 0 ? cachedPixel(tap).topColor : cachedPixel(tap).secondColor);
                    color.rgb *= color.a;
                    layers[k].color += weight * color;
                    layers[k].weights.x += weight;
                    layers[k].minimum = min(layers[k].minimum, color);
                    layers[k].maximum = max(layers[k].maximum, color);
                }
            }
        }
        horizontal[rowTap] = layers[0];
        horizontal[rowTap + 112u] = layers[1];
        rowWeights[rowTap] = signedWeights;
    }
    barrier();

    ivec2 dst = ivec2(gl_GlobalInvocationID.xy);
    ivec2 center = dst / 4;
    ivec4 meta = cachedMeta(center);
    bool legacy = LegacyFilter(meta.a);
    float sourceY = (float(dst.y) + 0.5) / 4.0 - 0.5;
    float weights[6];
    float sum = 0.0;
    for (int i = 0; i < 6; ++i) {
        weights[i] = Spline36Weight(float(i - 2) - fract(sourceY));
        sum += weights[i];
    }
    uint colors[2];
    vec2 coverage;
    for (int k = 0; k < 2; ++k) {
        vec4 color = vec4(0), minimum = vec4(1), maximum = vec4(0);
        float mass = 0.0, matched = 0.0, total = 0.0;
        for (int i = 0; i < 6; ++i) {
            uint row = uint(int(floor(sourceY)) - center.y + 1 + i);
            uint rowTap = (gl_LocalInvocationID.y / 4u * 7u + row) * 8u + gl_LocalInvocationID.x;
            HorizontalLayer h = horizontal[uint(k) * 112u + rowTap];
            vec2 parts = rowWeights[rowTap];
            float weight = weights[i] / sum;
            color += weight * h.color;
            mass += weight * h.weights.x;
            minimum = min(minimum, h.minimum);
            maximum = max(maximum, h.maximum);
            // Coverage includes a tap only when the product of its weights is positive.
            matched += weight * (weight >= 0.0 ? h.weights.y : h.weights.z);
            total += weight * (weight >= 0.0 ? parts.x : parts.y);
        }
        coverage[k] = legacy ? 1.0 : clamp(matched / max(total, 0.00001), 0.0, 1.0);
        if (mass <= 0.00001) {
            color = NativeLayerFetch(uint(k), center);
        } else {
            color /= mass;
            if (!legacy) color = clamp(color, minimum, maximum);
            if (color.a > 0.00001) color.rgb /= color.a;
        }
        colors[k] = packUnorm4x8(color);
    }
    meta.a &= 127;
    uint index = ((gl_GlobalInvocationID.z + cmd.firstLayer) * NativeLayerHeight * 4u + uint(dst.y)) *
                 NativeLayerWidth * 4u + uint(dst.x);
    reconstructedLayers.pixels[index] = ReconstructedLayerPixel(colors[0], colors[1],
        packUnorm4x8(vec4(meta) / 255.0), packUnorm4x8(vec4(coverage, 0, 1)));
}
#elif defined(VULKAN_NATIVE_LAYER_UPSCALE)
void main() {
    uvec3 p=gl_GlobalInvocationID;
    p.z+=cmd.firstLayer;
    uvec2 size=uvec2(NativeLayerWidth,NativeLayerHeight)*NativeLayerScale;
    if(any(greaterThanEqual(p.xy,size)))return;
    uint index=(p.z*size.y+p.y)*size.x+p.x;
#ifdef VULKAN_NATIVE_LAYER_MODEL
    // The following model pass writes both colors. Only classification and
    // coverage survive the boundary guard, including the legacy full coverage.
    uint meta = nativeLayers.pixels[NativeLayerIndex(ivec2(p.xy) / uScaleFactor)].meta;
    if (LegacyFilter(int(meta >> 24u))) {
        reconstructedLayers.pixels[index].meta = meta & 0x7fffffffu;
        reconstructedLayers.pixels[index].coverage = 0xFF00FFFFu;
        return;
    }
    ReconstructNativeLayers(vec2(p.xy));
    reconstructedLayers.pixels[index].meta = packUnorm4x8(oMeta);
    reconstructedLayers.pixels[index].coverage = packUnorm4x8(oCoverage);
#else
    ReconstructNativeLayers(vec2(p.xy));
    reconstructedLayers.pixels[index]=ReconstructedLayerPixel(packUnorm4x8(oTopColor),
        packUnorm4x8(oSecondColor),packUnorm4x8(oMeta),packUnorm4x8(oCoverage));
#endif
}
#elif defined(NATIVE_SPLINE_4X)
uniform bool uVertical;

void main()
{
    ivec2 dst = ivec2(gl_FragCoord.xy);
    float coord = (float(uVertical ? dst.y : dst.x) + 0.5) / 4.0 - 0.5;
    vec4 top = vec4(0.0), second = vec4(0.0);
    float sum = 0.0;
    for (int i = 0; i < 6; ++i) {
        int tap = int(floor(coord)) + i - 2;
        ivec2 pos = uVertical ? ivec2(dst.x, clamp(tap, 0, 191))
                              : ivec2(clamp(tap, 0, 255), dst.y);
        float weight = Spline36Weight(float(i - 2) - fract(coord));
        vec4 a = NativeLayerFetch(NativeTopColorTex, pos);
        vec4 b = NativeLayerFetch(NativeSecondColorTex, pos);
        if (!uVertical) {
            a.rgb *= a.a;
            b.rgb *= b.a;
        }
        top += weight * a;
        second += weight * b;
        sum += weight;
    }
    oTopColor = top / sum;
    oSecondColor = second / sum;
    if (uVertical) {
        if (oTopColor.a > 0.00001) oTopColor.rgb /= oTopColor.a;
        if (oSecondColor.a > 0.00001) oSecondColor.rgb /= oSecondColor.a;
        ivec4 meta = ReadMeta(dst / 4);
        meta.a &= 127;
        oMeta = vec4(meta) / 255.0;
        oCoverage = vec4(1, 1, 0, 1);
    }
}
#else
void main() { ReconstructNativeLayers(floor(fTexcoord.zw)); }
#endif
