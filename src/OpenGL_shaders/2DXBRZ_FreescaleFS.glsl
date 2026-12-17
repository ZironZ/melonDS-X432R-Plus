/*
    xBRZ freescale, based on the RetroArch shader by hunterk:
    https://github.com/libretro/glsl-shaders/blob/master/xbrz/shaders/xbrz-freescale.glsl

    Hyllian's xBR vertex code and texel mapping
    Copyright (C) 2011/2016 Hyllian - sergiogdb@gmail.com

    Permission is hereby granted, free of charge, to any person obtaining a copy
    of this software and associated documentation files (the "Software"), to deal
    in the Software without restriction, including without limitation the rights
    to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
    copies of the Software, and to permit persons to whom the Software is
    furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in all
    copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
    OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
    SOFTWARE.

    This shader also uses code and/or concepts from xBRZ as it appears in the
    DeSmuME source code. The license for which is as follows:

    ***************************************************************************
    * This file is part of the HqMAME project. It is distributed under        *
    * GNU General Public License: http://www.gnu.org/licenses/gpl-3.0         *
    * Copyright (C) Zenju (zenju AT gmx DOT de) - All Rights Reserved         *
    *                                                                         *
    * Additionally and as a special exception, the author gives permission    *
    * to link the code of this program with the MAME library (or with modified*
    * versions of MAME that use the same license as MAME), and distribute     *
    * linked combinations including the two. You must obey the GNU General    *
    * Public License in all respects for all of the code used other than MAME.*
    * If you modify this file, you may extend this exception to your version  *
    * of the file, but you are not obligated to do so. If you do not wish to  *
    * do so, delete this exception statement from your version.               *
    ***************************************************************************

    Two-pass melonDS adaptation Copyright 2026 ZironZ and distributed under
    GPL-3.0-or-later.
*/

#version 140

#ifdef VULKAN_XBRZ_ARTWORK
layout(local_size_x=8,local_size_y=8)in;
layout(std430,binding=0)readonly buffer SourcePixels{uint pixels[];} sourceData;
layout(std430,binding=1)readonly buffer InfoPixels{uint pixels[];} infoData;
layout(std430,binding=2)writeonly buffer OutputPixels{uint pixels[];} outputData;
layout(push_constant)uniform Artwork{ivec2 size;uint inputOffset,outputOffset;}work;
#define XBRZ_SOURCE_SIZE work.size
#define uOutputSize vec2(work.size*XBRZ_ARTWORK_SCALE)
const bool uBilinearAlpha=false;
uint XbrzArtworkIndex(ivec2 p){return gl_GlobalInvocationID.z*uint(work.size.x*work.size.y)+uint(p.y*work.size.x+p.x);}
vec4 LoadSource(ivec2 p){return unpackUnorm4x8(sourceData.pixels[work.inputOffset+XbrzArtworkIndex(p)]);}
ivec4 LoadInfo(ivec2 p){return ivec4((uvec4(infoData.pixels[XbrzArtworkIndex(p)])>>uvec4(0u,8u,16u,24u))&255u);}
#elif defined(VULKAN_XBRZ_FINAL) || defined(VULKAN_XBRZ_COMPOSITOR)
#define XBRZ_SOURCE_SIZE ivec2(256, 192)
const bool uBilinearAlpha = false;

#ifdef VULKAN_XBRZ_FINAL
#ifndef VULKAN_OUTPUT_SCALE
#define VULKAN_OUTPUT_SCALE 2
#endif
layout(local_size_x = 8, local_size_y = 8) in;
layout(std430, binding = 0) readonly buffer NativePixels { uint nativeBGRA[]; };
layout(std430, binding = 1) writeonly buffer ScaledPixels { uint scaledBGRA[]; };
const ivec2 XbrzScaledSize = XBRZ_SOURCE_SIZE * VULKAN_OUTPUT_SCALE;
const vec2 uOutputSize = vec2(XbrzScaledSize);
#define XBRZ_INFO_BINDING 2
#define XBRZ_SCREEN gl_GlobalInvocationID.z
#else
layout(std430, binding = 5) readonly buffer NativePixels { uint nativeBGRA[]; };
#define uOutputSize (vec2(XBRZ_SOURCE_SIZE) * float(cmd.scale))
#define XBRZ_INFO_BINDING 4
#define XBRZ_SCREEN captureFilterPlane
#endif

layout(std430, binding = XBRZ_INFO_BINDING) readonly buffer XbrzInfo { uint packedInfo[]; };

vec4 LoadSource(ivec2 p)
{
    uint pixel = uint(p.y * 256 + p.x);
    uint color = nativeBGRA[XBRZ_SCREEN * 49152u + pixel];
    return unpackUnorm4x8(color & 0xFFFCFCFCu).bgra;
}

ivec4 LoadInfo(ivec2 p)
{
    uint i = XBRZ_SCREEN * 49152u + uint(p.y * 256 + p.x);
    return ivec4((uvec4(packedInfo[i]) >> uvec4(0u, 8u, 16u, 24u)) & 255u);
}
#else
uniform sampler2D Source;
uniform sampler2D InfoTex;
uniform vec2 uOutputSize;
uniform bool uBilinearAlpha;

smooth in vec2 fTexcoord;
out vec4 oColor;
#define XBRZ_SOURCE_SIZE textureSize(Source, 0)
#define LoadSource(p) texelFetch(Source, p, 0)

ivec4 LoadInfo(ivec2 p)
{
    ivec2 pos = clamp(p, ivec2(0), textureSize(InfoTex, 0) - ivec2(1));
    return ivec4(floor((texelFetch(InfoTex, pos, 0) * 255.0) + 0.5));
}
#endif

const int BLEND_NONE = 0;
const int BLEND_NORMAL = 1;
const int BLEND_DOMINANT = 2;

const float LUMINANCE_WEIGHT = 1.0;
const float EQUAL_COLOR_TOLERANCE = 30.0 / 255.0;
const float STEEP_DIRECTION_THRESHOLD = 2.2;

vec4 FetchSource(ivec2 center, ivec2 offset)
{
    ivec2 size = XBRZ_SOURCE_SIZE;
    ivec2 pos = clamp(center + offset, ivec2(0), size - ivec2(1));
    return LoadSource(pos);
}

// A fused multiply-add can change which edge wins a near tie.
#ifdef XBRZ_TEXTURE_RGBA8
precise
#endif
float DistYCbCr(vec4 pixA, vec4 pixB)
{
    const vec3 w = vec3(0.2627, 0.6780, 0.0593);
    const float scaleB = 0.5 / (1.0 - w.b);
    const float scaleR = 0.5 / (1.0 - w.r);

    vec4 diff = pixA - pixB;
    float Y = dot(diff.rgb, w);
    float Cb = scaleB * (diff.b - Y);
    float Cr = scaleR * (diff.r - Y);
    float colorDist = ((LUMINANCE_WEIGHT * Y) * (LUMINANCE_WEIGHT * Y)) + (Cb * Cb) + (Cr * Cr);

    return sqrt((pixA.a * pixB.a * colorDist) + (diff.a * diff.a));
}

float GetLeftRatio(vec2 centerPos, vec2 origin, vec2 direction, vec2 scale)
{
    vec2 p0 = centerPos - origin;
    vec2 proj = direction * (dot(p0, direction) / dot(direction, direction));
    vec2 distv = p0 - proj;
    vec2 orth = vec2(-direction.y, direction.x);
    float side = sign(dot(p0, orth));
    float v = side * length(distv * scale);

    return smoothstep(-sqrt(2.0) * 0.5, sqrt(2.0) * 0.5, v);
}

vec4 FilterXbrz(vec2 fragCoord)
{
    ivec2 srcSize = XBRZ_SOURCE_SIZE;
    ivec2 outputSize = ivec2(uOutputSize);
    ivec2 outputPixel = clamp(ivec2(fragCoord), ivec2(0), outputSize - ivec2(1));

    vec2 srcPixel = ((vec2(outputPixel) + vec2(0.5)) * vec2(srcSize)) / uOutputSize;
    ivec2 center = clamp(ivec2(floor(srcPixel)), ivec2(0), srcSize - ivec2(1));
    vec2 pos = fract(srcPixel) - vec2(0.5);
    vec2 scale = uOutputSize / vec2(srcSize);

    vec4 B = FetchSource(center, ivec2( 0, -1));
    vec4 D = FetchSource(center, ivec2(-1,  0));
    vec4 E = FetchSource(center, ivec2( 0,  0));
    vec4 F = FetchSource(center, ivec2( 1,  0));
    vec4 H = FetchSource(center, ivec2( 0,  1));

    ivec4 info = LoadInfo(center);
    ivec4 blendResult = info % 4;
    ivec4 doLineBlend = (info / 4) % 4;
    ivec4 haveShallowLine = (info / 16) % 4;
    ivec4 haveSteepLine = (info / 64) % 4;

    vec4 res = E;

    if (blendResult.z > BLEND_NONE)
    {
        vec2 origin = vec2(0.0, 1.0 / sqrt(2.0));
        vec2 direction = vec2(1.0, -1.0);
        if (doLineBlend.z > 0)
        {
            origin = (haveShallowLine.z > 0) ? vec2(0.0, 0.25) : vec2(0.0, 0.5);
            direction.x += float(haveShallowLine.z);
            direction.y -= float(haveSteepLine.z);
        }

        vec4 blendPix = mix(H, F, step(DistYCbCr(E, F), DistYCbCr(E, H)));
        res = mix(res, blendPix, GetLeftRatio(pos, origin, direction, scale));
    }

    if (blendResult.w > BLEND_NONE)
    {
        vec2 origin = vec2(-1.0 / sqrt(2.0), 0.0);
        vec2 direction = vec2(1.0, 1.0);
        if (doLineBlend.w > 0)
        {
            origin = (haveShallowLine.w > 0) ? vec2(-0.25, 0.0) : vec2(-0.5, 0.0);
            direction.y += float(haveShallowLine.w);
            direction.x += float(haveSteepLine.w);
        }

        vec4 blendPix = mix(H, D, step(DistYCbCr(E, D), DistYCbCr(E, H)));
        res = mix(res, blendPix, GetLeftRatio(pos, origin, direction, scale));
    }

    if (blendResult.y > BLEND_NONE)
    {
        vec2 origin = vec2(1.0 / sqrt(2.0), 0.0);
        vec2 direction = vec2(-1.0, -1.0);
        if (doLineBlend.y > 0)
        {
            origin = (haveShallowLine.y > 0) ? vec2(0.25, 0.0) : vec2(0.5, 0.0);
            direction.y -= float(haveShallowLine.y);
            direction.x -= float(haveSteepLine.y);
        }

        vec4 blendPix = mix(F, B, step(DistYCbCr(E, B), DistYCbCr(E, F)));
        res = mix(res, blendPix, GetLeftRatio(pos, origin, direction, scale));
    }

    if (blendResult.x > BLEND_NONE)
    {
        vec2 origin = vec2(0.0, -1.0 / sqrt(2.0));
        vec2 direction = vec2(-1.0, 1.0);
        if (doLineBlend.x > 0)
        {
            origin = (haveShallowLine.x > 0) ? vec2(0.0, -0.25) : vec2(0.0, -0.5);
            direction.x -= float(haveShallowLine.x);
            direction.y += float(haveSteepLine.x);
        }

        vec4 blendPix = mix(D, B, step(DistYCbCr(E, B), DistYCbCr(E, D)));
        res = mix(res, blendPix, GetLeftRatio(pos, origin, direction, scale));
    }

    if (uBilinearAlpha)
    {
        // Preserve xBRZ's RGBA edge classification; replace only output alpha.
        ivec2 size = XBRZ_SOURCE_SIZE;
        vec2 p = fragCoord * vec2(size) / uOutputSize - vec2(0.5);
        ivec2 b = ivec2(floor(p));
        vec2 f = fract(p);
        ivec2 hi = size - ivec2(1);
        float a00 = LoadSource(clamp(b, ivec2(0), hi)).a;
        float a10 = LoadSource(clamp(b + ivec2(1, 0), ivec2(0), hi)).a;
        float a01 = LoadSource(clamp(b + ivec2(0, 1), ivec2(0), hi)).a;
        float a11 = LoadSource(clamp(b + ivec2(1, 1), ivec2(0), hi)).a;
        res.a = clamp(mix(mix(a00, a10, f.x), mix(a01, a11, f.x), f.y), 0.0, 1.0);
    }
    return res;
}

#ifdef VULKAN_XBRZ_ARTWORK
void main()
{
    uvec2 p=gl_GlobalInvocationID.xy,size=uvec2(work.size*XBRZ_ARTWORK_SCALE);
    if(any(greaterThanEqual(p,size)))return;
    vec4 color=FilterXbrz(vec2(p)+0.5);
#ifndef XBRZ_PRESERVE_ALPHA
    // 2D color products keep coverage in their independent mask/ownership path.
    color.a=1.0;
#endif
    uint pixel=work.outputOffset+(gl_GlobalInvocationID.z*size.y+p.y)*size.x+p.x;
#ifdef XBRZ_TEXTURE_RGBA8
    outputData.pixels[pixel]=PackFragmentUNorm4x8(color);
#else
    outputData.pixels[pixel]=packUnorm4x8(color);
#endif
}
#elif defined(VULKAN_XBRZ_FINAL)
void main()
{
    uvec2 pixel = gl_GlobalInvocationID.xy;
    uint index = (gl_GlobalInvocationID.z * uint(XbrzScaledSize.y) + pixel.y) * uint(XbrzScaledSize.x) + pixel.x;
    scaledBGRA[index] = packUnorm4x8(FilterXbrz(vec2(pixel) + 0.5).bgra);
}
#elif !defined(VULKAN_XBRZ_COMPOSITOR)
void main()
{
    oColor = FilterXbrz(gl_FragCoord.xy);
}
#endif
