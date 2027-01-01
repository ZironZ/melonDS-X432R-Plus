// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanArtCNNShaders.h"
#include "VulkanHalfStoreShader.h"

namespace melonDS::VulkanArtCNNShaders
{
namespace
{

#include "OpenGL_shaders/2DRGBAToYUVAFS.h"
#include "OpenGL_shaders/2DArtCNN_YUVAToRGBA2xFS.h"
#include "OpenGL_shaders/2DSpline36FS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16_Conv0CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16_Conv1CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16_Conv2CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16_Conv3CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16_Conv4CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16_Conv5CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16_Conv6CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16_DepthToSpaceCS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16DN_Conv0CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16DN_Conv1CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16DN_Conv2CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16DN_Conv3CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16DN_Conv4CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16DN_Conv5CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16DN_Conv6CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16DN_DepthToSpaceCS.h"

const char* const Models[2][8] = {
    {k2DArtCNN_C4F16_Conv0CS, k2DArtCNN_C4F16_Conv1CS, k2DArtCNN_C4F16_Conv2CS,
     k2DArtCNN_C4F16_Conv3CS, k2DArtCNN_C4F16_Conv4CS, k2DArtCNN_C4F16_Conv5CS,
     k2DArtCNN_C4F16_Conv6CS, k2DArtCNN_C4F16_DepthToSpaceCS},
    {k2DArtCNN_C4F16DN_Conv0CS, k2DArtCNN_C4F16DN_Conv1CS, k2DArtCNN_C4F16DN_Conv2CS,
     k2DArtCNN_C4F16DN_Conv3CS, k2DArtCNN_C4F16DN_Conv4CS, k2DArtCNN_C4F16DN_Conv5CS,
     k2DArtCNN_C4F16DN_Conv6CS, k2DArtCNN_C4F16DN_DepthToSpaceCS},
};

std::string Body(const char* glsl)
{
    std::string source = glsl;
    const auto version = source.find("#version");
    if (version == std::string::npos) return {};
    source.erase(version, source.find('\n', version) - version + 1);
    return source;
}

}

std::string Pass(u32 pass, u32 scale, bool denoise,bool artwork,bool preserveAlpha, bool textureRGBA8, bool fp16)
{
    const u32 inputScale = (pass >= 2 && pass <= 7) || pass >= 10 ? 2 : 1;
    const u32 outputScale = (pass >= 1 && pass <= 6) || (pass >= 8 && pass <= 10) ? 2 :
                            pass == 11 ? scale : 1;
    std::string source = "#version 450\n#define VULKAN_ARTCNN\n";
    const bool halfMath = fp16 && pass >= 1 && pass <= 7;
    if (halfMath)
        source += "#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require\n";
    if (pass == 0 && textureRGBA8)
        source += "#define ARTCNN_TEXTURE_COLOR_CONVERSION\n";
    if (preserveAlpha && (pass == 11 || (pass == 10 && scale == 2))) source += "#define ARTCNN_PRESERVE_ALPHA\n";
    if(artwork)
    {
        source+="#define ARTCNN_ARTWORK\n";
        source+="layout(push_constant)uniform WorkShape{ivec2 nativeShape;uint nativeWordOffset,outputWordOffset;};\n";
        source+="#define InputSize (nativeShape*"+std::to_string(inputScale)+")\n#define OutputSize (nativeShape*"+std::to_string(outputScale)+")\n";
    }
    else
    {
        source+="const ivec2 InputSize=ivec2(256,192)*"+std::to_string(inputScale)+";\n";
        source+="const ivec2 OutputSize=ivec2(256,192)*"+std::to_string(outputScale)+";\n";
    }
    // Only the passes whose arithmetic or attachment format changes need a
    // distinct program. Image dimensions and buffer offsets remain parameters.
    source += textureRGBA8 && pass != 0 && pass != 9
        ? "const bool textureRGBA8=true;\n" : "const bool textureRGBA8=false;\n";
    source += (pass == 0 || pass == 9 || pass == 10)
        ? "const bool truncateHalf=true;\n" : "#define truncateHalf textureRGBA8\n";
    source += R"(
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(std430, binding = 0) readonly buffer SourcePixels { uint sourceWords[]; };
layout(std430, binding = 1) readonly buffer ResidualPixels { uint residualWords[]; };
layout(std430, binding = 2) writeonly buffer TargetPixels { uint targetWords[]; };
#ifndef ARTCNN_ARTWORK
layout(push_constant) uniform NativeOffset { uint nativeWordOffset; };
#endif

vec4 artcnn_texel_fetch(int residual, ivec2 p)
{
    if (any(lessThan(p, ivec2(0))) || any(greaterThanEqual(p, InputSize)))
        return vec4(0.0);
    uint offset = (gl_WorkGroupID.z * uint(InputSize.x * InputSize.y) + uint(p.y * InputSize.x + p.x)) * 2u;
    uvec2 value = residual != 0 ? uvec2(residualWords[offset], residualWords[offset+1u]) :
                                 uvec2(sourceWords[offset], sourceWords[offset+1u]);
    return vec4(unpackHalf2x16(value.x), unpackHalf2x16(value.y));
}
)";
    source += VulkanHalfStoreFunctions();
    source += R"(
void StoreHalf(ivec2 p, vec4 color)
{
    uint offset = (gl_WorkGroupID.z * uint(OutputSize.x * OutputSize.y) + uint(p.y * OutputSize.x + p.x)) * 2u;
    if (truncateHalf)
    {
        targetWords[offset] = PackFragmentHalf(color.xy);
        targetWords[offset+1u] = PackFragmentHalf(color.zw);
    }
    else
    {
        targetWords[offset] = packHalf2x16(color.xy);
        targetWords[offset+1u] = packHalf2x16(color.zw);
    }
}
void StoreFinal(ivec2 p, vec4 color)
{
    uint offset = gl_WorkGroupID.z * uint(OutputSize.x * OutputSize.y) + uint(p.y * OutputSize.x + p.x);
#ifdef ARTCNN_ARTWORK
#ifndef ARTCNN_PRESERVE_ALPHA
    color.a = 1.0;
#endif
    targetWords[outputWordOffset+offset] = textureRGBA8 ? PackFragmentUNorm4x8(color) : packUnorm4x8(color);
#else
    targetWords[offset] = packUnorm4x8(color.bgra);
#endif
}
)";
    if (pass >= 1 && pass <= 8)
    {
        // Vulkan uses the same F32 arithmetic fallback as OpenGL when its
        // optional float16 arithmetic extension is unavailable. Every image
        // store still rounds to RGBA16F, including the residual connection.
        // The texture loader's convolution sums its taps before adding the
        // bias. Half-float stores make the order visible in later layers.
        source += "#define ARTCNN_BIAS_LAST textureRGBA8\n";
        source += halfMath ? "#define V4 f16vec4\n#define M4 f16mat4\n#define F float16_t\n"
                           : "#define V4 vec4\n#define M4 mat4\n#define F float\n";
        source += "#define imageStore(image,p,color) StoreHalf(p,vec4(color))\n";
        for (const char* name : {"LUMA", "conv2d", "conv2d_1", "conv2d_2", "conv2d_3", "conv2d_4", "conv2d_5", "conv2d_6"})
        {
            const std::string base = name;
            source += "const int " + base + "_raw = " + (pass == 7 && base == "conv2d" ? "1" : "0") + ";\n";
            source += "const float " + base + "_mul = 1.0;\n";
        }
        source+=artwork?"#define LUMA_size vec2(nativeShape)\n":"const vec2 LUMA_size=vec2(256,192);\n";
        return source + Body(Models[denoise ? 1 : 0][pass - 1]);
    }
    if (pass == 0)
        return source + Body(k2DRGBAToYUVAFS) + R"(
void main()
{
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
#ifdef ARTCNN_ARTWORK
    if(any(greaterThanEqual(p,OutputSize)))return;
    uint pixel=gl_WorkGroupID.z*uint(nativeShape.x*nativeShape.y)+uint(p.y*nativeShape.x+p.x);
    vec4 rgba=unpackUnorm4x8(sourceWords[nativeWordOffset+pixel]);
#else
    uint pixel = gl_WorkGroupID.z * 49152u + uint(p.y * 256 + p.x);
    vec4 rgba = unpackUnorm4x8(sourceWords[nativeWordOffset + pixel] & 0xFFFCFCFCu).bgra;
#endif
    StoreHalf(p, RGBAToYUVA(rgba));
}
)";
    if (pass == 10)
    {
        source += Body(k2DArtCNN_YUVAToRGBA2xFS);
        source += R"(
void main()
{
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
#ifdef ARTCNN_ARTWORK
    if(any(greaterThanEqual(p,OutputSize)))return;
#endif
    vec4 chroma = artcnn_texel_fetch(0,p);
    vec4 luma = artcnn_texel_fetch(1,p);
    vec4 rgba = clamp(YUVAToRGBA(vec4(luma.x, chroma.yzw)), 0.0, 1.0);
)";
        // The texture scaler resizes an RGBA8 attachment above 2x. Keep the
        // normalized bytes through that resize, including the framebuffer rounding.
        if (scale == 2)
            return source + "StoreFinal(p,rgba);}\n";
        return source + R"(
    if (textureRGBA8)
    {
        uint pixel = (gl_WorkGroupID.z * uint(OutputSize.y) + uint(p.y)) * uint(OutputSize.x) + uint(p.x);
        targetWords[pixel] = PackFragmentUNorm4x8(rgba);
    }
    else StoreHalf(p,rgba);
}
)";
    }
    // Chroma at 2x and the optional RGB resize use the shared Spline36 math.
    source += R"(
#define uOutputSize vec2(OutputSize)
const vec2 uSourceShift = vec2(0.0);
const bool uUseCoverageSource = false;
const bool uTransparentSourceAware = false;
const bool uBoundedCoverageAlpha = false;
const bool uResolvePremultipliedRGB = false;
const bool uBilinearAlpha = false;
#define SOURCE_SIZE InputSize
vec4 SourceTexel(ivec2 p)
{
    if (textureRGBA8)
    {
        uint pixel = (gl_WorkGroupID.z * uint(InputSize.y) + uint(p.y)) * uint(InputSize.x) + uint(p.x);
        return unpackUnorm4x8(sourceWords[pixel]);
    }
    return artcnn_texel_fetch(0,p);
}
#define COVERAGE_ALPHA(p) 1.0
)";
    source += Body(k2DSpline36FS);
    source += "void main(){ivec2 p=ivec2(gl_GlobalInvocationID.xy);\n#ifdef ARTCNN_ARTWORK\nif(any(greaterThanEqual(p,OutputSize)))return;\n#endif\nvec4 color=FilterSpline36(vec2(p)+0.5);\n";
    return source + (pass == 9 ? "StoreHalf(p,color);}\n" : "StoreFinal(p,color);}\n");
}

}
