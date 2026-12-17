// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#version 140

#ifdef VULKAN_TEXTURE_UPSCALE
layout (local_size_x = 8, local_size_y = 8) in;
layout (std430, binding = 0) readonly buffer TextureSource { uint SourceRGBA[]; };
layout (std430, binding = 1) writeonly buffer TextureResult { uint ScaledRGBA[]; };
layout (push_constant) uniform TextureParameters { uvec2 size; uint scale; uint binaryAlpha; uint rgbaOffset; };
#define SOURCE_SIZE ivec2(size)
#define uOutputSize vec2(size * scale)
const vec2 uSourceShift = vec2(0.0);
const bool uUseCoverageSource = false;
const bool uTransparentSourceAware = false;
const bool uBoundedCoverageAlpha = false;
const bool uResolvePremultipliedRGB = false;
#ifdef VULKAN_TEXTURE_SPLINE_ALPHA
const bool uBilinearAlpha = false;
#else
const bool uBilinearAlpha = true;
#endif
#define COVERAGE_ALPHA(p) 1.0
vec4 SourceTexel(ivec2 p) { return unpackUnorm4x8(SourceRGBA[p.y * int(size.x) + p.x]); }
#elif defined(VULKAN_FINAL_UPSCALE)
layout (local_size_x = 8, local_size_y = 8) in;
#ifdef VULKAN_NNEDI3_RESOLVE
layout (std430, binding = 0) readonly buffer NeuralPixels { uvec2 NeuralRGBA[]; };
layout(push_constant) uniform ScreenResolve { ivec2 size; uint flags; uint outputOffset; } screen;
#define OutputScale int(screen.flags >> 8u)
#define NeuralScale ((OutputScale >= 4) ? 4 : 2)
#define NativeSize (screen.size * NeuralScale)
#define uSourceShift vec2(0.5 - float(NeuralScale) * 0.5)
#define ScaledWidth (screen.size.x * OutputScale)
#define ScaledHeight (screen.size.y * OutputScale)
#define uOutputSize vec2(screen.size * OutputScale)
#else
layout (std430, binding = 0) readonly buffer NativePixels { uint NativeBGRA[]; };
const ivec2 NativeSize = ivec2(256, 192);
const vec2 uSourceShift = vec2(0.0);
#endif
layout (std430, binding = 1) writeonly buffer ScaledPixels { uint ScaledBGRA[]; };

#ifndef VULKAN_NNEDI3_RESOLVE
layout(constant_id = 0) const int FinalScale = 2;
// Keep specialized integer dimensions scalar for SPIR-V constant folding.
#define ScaledWidth (NativeSize.x * FinalScale)
#define ScaledHeight (NativeSize.y * FinalScale)
#define uOutputSize (vec2(NativeSize) * float(FinalScale))
#endif
const bool uUseCoverageSource = false;
const bool uTransparentSourceAware = false;
const bool uBoundedCoverageAlpha = false;
const bool uResolvePremultipliedRGB = false;
const bool uBilinearAlpha = false;

vec4 SourceTexel(ivec2 p)
{
    uint offset = gl_GlobalInvocationID.z * uint(NativeSize.x * NativeSize.y);
#ifdef VULKAN_NNEDI3_RESOLVE
    uvec2 color = NeuralRGBA[offset + uint(p.y * NativeSize.x + p.x)];
    return vec4(unpackHalf2x16(color.x), unpackHalf2x16(color.y));
#else
    // Native OpenGL final color stores six-bit RGB shifted into the high bits.
    return unpackUnorm4x8(NativeBGRA[offset + uint(p.y * NativeSize.x + p.x)] & 0xFFFCFCFCu);
#endif
}

#define SOURCE_SIZE NativeSize
#define COVERAGE_ALPHA(p) 1.0
#elif defined(VULKAN_CAPTURE_UPSCALE)
layout(std430, binding = 5) readonly buffer NativePixels { uint NativeBGRA[]; };
const ivec2 NativeSize = ivec2(256, 192);
#define uOutputSize vec2(uvec2(NativeSize) * cmd.scale)
const vec2 uSourceShift = vec2(0.0);
const bool uUseCoverageSource = false;
const bool uTransparentSourceAware = false;
const bool uBoundedCoverageAlpha = false;
const bool uResolvePremultipliedRGB = false;
const bool uBilinearAlpha = false;

vec4 SourceTexel(ivec2 p)
{
    uint pixel = uint(p.y * NativeSize.x + p.x);
    uint color = NativeBGRA[captureFilterPlane * 49152u + pixel];
    return unpackUnorm4x8(color & 0xFFFCFCFCu);
}

#define SOURCE_SIZE NativeSize
#define COVERAGE_ALPHA(p) 1.0
#elif !defined(VULKAN_ARTCNN) && !defined(VULKAN_CUNNY) && !defined(VULKAN_SOURCE_RECONSTRUCTION)
uniform vec2 uOutputSize;
uniform vec2 uSourceShift;
uniform sampler2D Source;
uniform sampler2D AlphaSource;
uniform bool uUseCoverageSource;
uniform bool uTransparentSourceAware;
uniform bool uBoundedCoverageAlpha;
uniform bool uResolvePremultipliedRGB;
uniform bool uBilinearAlpha;

out vec4 oColor;
#define SOURCE_SIZE textureSize(Source, 0)
#define SourceTexel(p) texelFetch(Source, p, 0)
#define COVERAGE_ALPHA(p) texelFetch(AlphaSource, p, 0).a
#endif

#ifndef SHARED_SPLINE36_WEIGHT_DEFINED
#define SHARED_SPLINE36_WEIGHT_DEFINED
float Spline36Weight(float x)
{
    x = abs(x);

    if (x < 1.0)
        return (((13.0 / 11.0 * x - 453.0 / 209.0) * x - 3.0 / 209.0) * x + 1.0);
    else if (x < 2.0)
        return (((-6.0 / 11.0 * x + 612.0 / 209.0) * x - 1038.0 / 209.0) * x + 540.0 / 209.0);
    else if (x < 3.0)
        return (((1.0 / 11.0 * x - 159.0 / 209.0) * x + 434.0 / 209.0) * x - 384.0 / 209.0);

    return 0.0;
}
#endif

#if defined(VULKAN_NNEDI3_RESOLVE) || defined(VULKAN_NNEDI3_ARTWORK_RESOLVE)
// At matched neural/output sizes every lane samples the same half-pixel
// phase. Neighboring 6x6 footprints for an 8x8 group cover just 13x13 texels.
shared vec4 resolveTile[13][13];
shared float resolveWeights[6][6];

vec2 NeuralSourceCoord(vec2 pixel)
{
#ifdef VULKAN_NNEDI3_RESOLVE
    // Both screens scale uniformly. Dividing the two extents separately
    // can round 768/960 differently from 1024/1280 at 5x, even between
    // full and partial dispatches of the same frame.
    return pixel * (float(NeuralScale) / float(OutputScale)) - vec2(0.5) + uSourceShift;
#else
    return (pixel * vec2(SOURCE_SIZE) / uOutputSize) - vec2(0.5) + uSourceShift;
#endif
}

bool LoadMatchedNeuralTile(ivec2 p)
{
    ivec2 groupOrigin = ivec2(gl_WorkGroupID.xy) * 8;
    ivec2 origin = groupOrigin - ivec2(NeuralScale / 2 + 2);
    for (uint i = gl_LocalInvocationIndex; i < 169u; i += 64u)
    {
        ivec2 tap = ivec2(i % 13u, i / 13u);
        resolveTile[tap.y][tap.x] = SourceTexel(clamp(origin + tap, ivec2(0), SOURCE_SIZE - 1));
    }

    // Use the same floating-point phase and weight normalization as the
    // general filter. Folding the spline polynomial on the host can move a
    // value across an output quantization boundary.
    ivec2 lane = ivec2(gl_LocalInvocationID.xy);
    vec2 phase = fract(NeuralSourceCoord(vec2(groupOrigin) + 0.5));
    if (lane.x < 6 && lane.y < 6)
    {
        vec2 sum = vec2(0);
        for (int i = 0; i < 6; ++i)
        {
            sum.x += Spline36Weight(float(i - 2) - phase.x);
            sum.y += Spline36Weight(float(i - 2) - phase.y);
        }
        float wx = Spline36Weight(float(lane.x - 2) - phase.x) / sum.x;
        float wy = Spline36Weight(float(lane.y - 2) - phase.y) / sum.y;
        resolveWeights[lane.y][lane.x] = wx * wy;
    }
    barrier();

    // Artwork coordinates multiply before dividing. At larger extents the
    // rounded result can differ between lanes even for equal input/output
    // sizes. Keep the general filter for any such pixel.
    vec2 coord = NeuralSourceCoord(vec2(p) + 0.5);
    return all(equal(fract(coord), phase)) &&
           all(equal(ivec2(floor(coord)), p - NeuralScale / 2));
}

vec4 FilterMatchedNeuralTile()
{
    ivec2 lane = ivec2(gl_LocalInvocationID.xy);
    vec4 accum = vec4(0), low = vec4(1), high = vec4(0);
    float total = 0.0;
    for (int y = 0; y < 6; ++y)
    for (int x = 0; x < 6; ++x)
    {
        vec4 color = resolveTile[lane.y + y][lane.x + x];
        float weight = resolveWeights[y][x];
        accum += color * weight;
        low = min(low, color);
        high = max(high, color);
        total += weight;
    }
    return clamp(accum / total, low, high);
}
#endif

vec4 FilterSpline36(vec2 outputPixel)
{
    vec2 srcSize = vec2(SOURCE_SIZE);
#if defined(VULKAN_NNEDI3_RESOLVE) || defined(VULKAN_NNEDI3_ARTWORK_RESOLVE)
    vec2 srcCoord = NeuralSourceCoord(outputPixel);
#else
    vec2 srcCoord = (outputPixel * srcSize / uOutputSize) - vec2(0.5) + uSourceShift;
#endif
    ivec2 baseCoord = ivec2(floor(srcCoord));
    vec2 frac = fract(srcCoord);
    ivec2 texSize = SOURCE_SIZE;
    ivec2 nearestCoord = clamp(ivec2(floor(srcCoord + vec2(0.5))),
                               ivec2(0), texSize - ivec2(1));
    vec4 nearestColor = SourceTexel(nearestCoord);
    if (uTransparentSourceAware && nearestColor.a <= 0.0)
    {
        return vec4(0.0);
    }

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

    vec4 accum = vec4(0.0);
    vec4 minColor = vec4(1.0);
    vec4 maxColor = vec4(0.0);
    float totalWeight = 0.0;

    for (int y = 0; y < 6; y++)
    {
        float wyNorm = wy[y] / wysum;
        int sampleY = clamp(baseCoord.y + y - 2, 0, texSize.y - 1);

        for (int x = 0; x < 6; x++)
        {
            float weight = (wx[x] / wxsum) * wyNorm;
            int sampleX = clamp(baseCoord.x + x - 2, 0, texSize.x - 1);
            vec4 sampleColor = SourceTexel(ivec2(sampleX, sampleY));
            if (uUseCoverageSource)
                sampleColor.a = COVERAGE_ALPHA(ivec2(sampleX, sampleY));
            if (uTransparentSourceAware && sampleColor.a <= 0.0)
                continue;
            accum += sampleColor * weight;
            minColor = min(minColor, sampleColor);
            maxColor = max(maxColor, sampleColor);
            totalWeight += weight;
        }
    }

    vec4 color;
    if (totalWeight <= 0.00001)
        color = uTransparentSourceAware
            ? nearestColor
            : SourceTexel(clamp(baseCoord, ivec2(0), texSize - ivec2(1)));
    else
        color = accum / totalWeight;

    color = clamp(color, minColor, maxColor);
    color = clamp(color, 0.0, 1.0);
    if (uBoundedCoverageAlpha)
    {
        // Coverage interpolation must not create an exterior lobe solely
        // from the negative filter taps. Keep the reconstructed value inside
        // the range of the samples that bracket this position. Fractional
        // coverage remains fractional; there is no alpha cutoff.
        float minAlpha = 1.0;
        float maxAlpha = 0.0;
        for (int y = 0; y < 2; y++)
        for (int x = 0; x < 2; x++)
        {
            float alpha = SourceTexel(clamp(baseCoord + ivec2(x, y), ivec2(0), texSize - ivec2(1))).a;
            if (uUseCoverageSource)
                alpha = COVERAGE_ALPHA(clamp(baseCoord + ivec2(x, y), ivec2(0), texSize - ivec2(1)));
            minAlpha = min(minAlpha, alpha);
            maxAlpha = max(maxAlpha, alpha);
        }
        color.a = clamp(color.a, minAlpha, maxAlpha);
    }
    if (uTransparentSourceAware)
        color.a = nearestColor.a;
    if (uBilinearAlpha)
    {
        // Keep the midpoint-alpha mapping independent of the RGB phase shift.
        // Texture alpha is finished here without a second output pass.
        vec2 alphaCoord = (outputPixel * vec2(texSize) / uOutputSize) - vec2(0.5);
        ivec2 alphaBase = ivec2(floor(alphaCoord));
        vec2 alphaFrac = fract(alphaCoord);
        ivec2 hi = texSize - ivec2(1);
        float a00 = SourceTexel(clamp(alphaBase, ivec2(0), hi)).a;
        float a10 = SourceTexel(clamp(alphaBase + ivec2(1, 0), ivec2(0), hi)).a;
        float a01 = SourceTexel(clamp(alphaBase + ivec2(0, 1), ivec2(0), hi)).a;
        float a11 = SourceTexel(clamp(alphaBase + ivec2(1, 1), ivec2(0), hi)).a;
        color.a = clamp(mix(mix(a00, a10, alphaFrac.x), mix(a01, a11, alphaFrac.x), alphaFrac.y), 0.0, 1.0);
    }
    if (uResolvePremultipliedRGB)
    {
        // Keep the existing straight-RGB texture contract. Only reconstructed
        // display alpha bounds color here; native ownership stays elsewhere.
        color.rgb = color.a > 0.0
            ? clamp(color.rgb, vec3(0.0), vec3(color.a)) / color.a
            : vec3(0.0);
    }
    return color;
}

#if defined(VULKAN_NNEDI3_RESOLVE) || defined(VULKAN_NNEDI3_ARTWORK_RESOLVE)
vec4 ResolveNeural(ivec2 p, bool matched)
{
    if (matched)
    {
        // The caller supplies a dispatch-wide condition for the tile barrier.
        if (LoadMatchedNeuralTile(p))
            return FilterMatchedNeuralTile();
    }
    return FilterSpline36(vec2(p) + 0.5);
}
#endif

#if defined(VULKAN_FINAL_UPSCALE) && !defined(VULKAN_NNEDI3_RESOLVE)
// An 8-row output group spans at most five source centers at 2x, plus
// five halo rows. From 4x upwards eight shared rows cover the whole group.
shared vec4 rowValue[10][8];
shared vec4 rowMinimum[10][8];
shared vec4 rowMaximum[10][8];

vec4 FilterNativeScreen(ivec2 pixel)
{
    ivec2 lane = ivec2(gl_LocalInvocationID.xy);
    vec2 source = (vec2(pixel) + 0.5) * vec2(NativeSize) / uOutputSize - 0.5;
    ivec2 base = ivec2(floor(source));
    float groupY = float(pixel.y - lane.y) + 0.5;
    int firstRow = int(floor(groupY * float(NativeSize.y) / uOutputSize.y - 0.5)) - 2;
    vec2 phase = fract(source);
    vec2 weights[6];
    vec2 sum = vec2(0.0);
    for (int i = 0; i < 6; ++i)
    {
        weights[i] = vec2(Spline36Weight(float(i - 2) - phase.x),
                          Spline36Weight(float(i - 2) - phase.y));
        sum += weights[i];
    }

    int rowCount = FinalScale < 4 ? 10 : 8;
    for (int row = lane.y; row < rowCount; row += 8)
    {
        vec4 value = vec4(0.0), low = vec4(1.0), high = vec4(0.0);
        for (int i = 0; i < 6; ++i)
        {
            ivec2 tap = ivec2(base.x + i - 2, firstRow + row);
            vec4 sampleColor = SourceTexel(clamp(tap, ivec2(0), NativeSize - 1));
            value += sampleColor * (weights[i].x / sum.x);
            low = min(low, sampleColor);
            high = max(high, sampleColor);
        }
        rowValue[row][lane.x] = value;
        rowMinimum[row][lane.x] = low;
        rowMaximum[row][lane.x] = high;
    }
    barrier();

    vec4 value = vec4(0.0), low = vec4(1.0), high = vec4(0.0);
    for (int i = 0; i < 6; ++i)
    {
        int row = base.y - 2 + i - firstRow;
        value += rowValue[row][lane.x] * (weights[i].y / sum.y);
        low = min(low, rowMinimum[row][lane.x]);
        high = max(high, rowMaximum[row][lane.x]);
    }
    return clamp(value, low, high);
}
#endif

#if !defined(OPENGL_SPLINE36_PASS) && !defined(VULKAN_TEXTURE_UPSCALE) && !defined(VULKAN_CAPTURE_UPSCALE) && !defined(VULKAN_ARTCNN) && !defined(VULKAN_CUNNY) && !defined(VULKAN_SOURCE_RECONSTRUCTION)
void main()
{
#ifdef VULKAN_FINAL_UPSCALE
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    uint offset = gl_GlobalInvocationID.z * uint(ScaledWidth * ScaledHeight);
#ifdef VULKAN_NNEDI3_RESOLVE
    vec4 color = ResolveNeural(p, OutputScale == NeuralScale);
#else
    vec4 color = FilterNativeScreen(p);
#endif
    ScaledBGRA[offset + uint(p.y * ScaledWidth + p.x)] = packUnorm4x8(color);
#else
    oColor = FilterSpline36(gl_FragCoord.xy);
#endif
}
#endif
