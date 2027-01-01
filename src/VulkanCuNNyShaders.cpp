// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanCuNNyShaders.h"
#include "CuNNyShaderMath.h"
#include "VulkanHalfStoreShader.h"

namespace melonDS::VulkanCuNNyShaders
{
namespace
{
#include "OpenGL_shaders/2DCuNNy4x32_InCS.h"
#include "OpenGL_shaders/2DCuNNy4x32_Conv1CS.h"
#include "OpenGL_shaders/2DCuNNy4x32_Conv2CS.h"
#include "OpenGL_shaders/2DCuNNy4x32_Conv3CS.h"
#include "OpenGL_shaders/2DCuNNy4x32_Conv4CS.h"
#include "OpenGL_shaders/2DCuNNy4x32_OutShuffleCS.h"
#include "OpenGL_shaders/2DSpline36FS.h"

const char* const Kernels[] = {k2DCuNNy4x32_InCS, k2DCuNNy4x32_Conv1CS,
    k2DCuNNy4x32_Conv2CS, k2DCuNNy4x32_Conv3CS, k2DCuNNy4x32_Conv4CS, k2DCuNNy4x32_OutShuffleCS};
}

std::string Pass(u32 pass, u32 scale, u32 width, u32 height, bool artwork, bool nativeLayerAlpha, bool fp16, bool expandVectors)
{
    if (pass > 6 || !width || !height) return {};
    const u32 outputX = pass < 5 ? 4 : pass == 5 ? 2 : scale;
    const u32 outputY = pass < 5 ? 2 : pass == 5 ? 2 : scale;
    std::string source = "#version 450\n#define VULKAN_CUNNY\n";
    const bool halfMath = fp16 && pass < 6;
    if (halfMath)
        source += "#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require\n";
    if(artwork && !nativeLayerAlpha)source+="#define CUNNY_TEXTURE_INPUT\n"+VulkanHalfStoreFunctions();
    if(nativeLayerAlpha)source+="#define CUNNY_NATIVE_LAYER_ALPHA\n";
    if (artwork)
        source += "#define NativeSize ivec2(sourceView)\n#define OutputSize (NativeSize*ivec2("+std::to_string(outputX)+","+std::to_string(outputY)+"))\n";
    else
    {
        source += "const ivec2 NativeSize = ivec2(" + std::to_string(width) + "," + std::to_string(height) + ");\n";
        source += "const ivec2 OutputSize = NativeSize * ivec2(" + std::to_string(outputX) + "," + std::to_string(outputY) + ");\n";
    }
    if (artwork) source += "#define CUNNY_ARTWORK\n";
    source += R"(
layout(local_size_x=8, local_size_y=8, local_size_z=1) in;
layout(std430,binding=0) readonly buffer Source { uint sourceWords[]; };
layout(std430,binding=1) readonly buffer Native { uint nativeWords[]; };
layout(std430,binding=2) writeonly buffer Target { uint targetWords[]; };
#ifdef CUNNY_NATIVE_LAYER_ALPHA
layout(std430,binding=3) readonly buffer NativeLayerAlpha {uvec2 alphaWords[];};
#endif
layout(push_constant) uniform NativeOffset { uint nativeWordOffset; uint outputWordOffset; };
const ivec2 uWorkOrigin = ivec2(0);
const ivec2 FeatureSize = NativeSize * ivec2(4,2);
const ivec2 ReconstructedSize = NativeSize * 2;
const vec2 MAIN_size = vec2(NativeSize);
const vec2 MAIN_pt = 1.0 / MAIN_size;
const float MAIN_mul = 1.0;
const int MAIN_raw = 0;
uint NativePixel(ivec2 p)
{
    p = clamp(p,ivec2(0),NativeSize - 1);
    uint i = nativeWordOffset + gl_WorkGroupID.z * uint(NativeSize.x*NativeSize.y) + uint(p.y*NativeSize.x+p.x);
    return nativeWords[i];
}
#ifdef CUNNY_TEXTURE_INPUT
vec4 TextureBytes(uint packed)
{
    return vec4((uvec4(packed) >> uvec4(0,8,16,24)) & 255u);
}
vec4 TextureUNorm8(uint packed)
{
    vec4 bytes = TextureBytes(packed);
    // The two terms sum to bytes/255 with one final F32 rounding.
    return fma(bytes, vec4(1.0/256.0), bytes*(1.0/65280.0));
}
#endif
vec4 NativeTexel(int unused, ivec2 p, int lod)
{
#ifdef CUNNY_TEXTURE_INPUT
    return textureInput != 0u ? TextureUNorm8(NativePixel(p)) : unpackUnorm4x8(NativePixel(p));
#elif defined(CUNNY_ARTWORK)
    return unpackUnorm4x8(NativePixel(p));
#else
    return unpackUnorm4x8(NativePixel(p) & 0xFFFCFCFCu).bgra;
#endif
}
vec4 NativeLinear(vec2 uv)
{
    vec2 p = uv * MAIN_size - 0.5;
    ivec2 base = ivec2(floor(p));
    vec2 f = fract(p);
#ifdef CUNNY_TEXTURE_INPUT
    // The GL sampler interpolates the byte values, rounds half up on the
    // UNORM16 grid, then converts that value to normalized F32.
    if (textureInput != 0u) {
        vec4 top = mix(TextureBytes(NativePixel(base)), TextureBytes(NativePixel(base+ivec2(1,0))), f.x);
        vec4 bottom = mix(TextureBytes(NativePixel(base+ivec2(0,1))), TextureBytes(NativePixel(base+ivec2(1,1))), f.x);
        vec4 value = floor(mix(top,bottom,f.y)*257.0 + 0.5);
        return fma(value, vec4(1.0/65536.0), value*(1.0/4294901760.0));
    }
#endif
    return mix(mix(NativeTexel(0,base,0),NativeTexel(0,base+ivec2(1,0),0),f.x),
               mix(NativeTexel(0,base+ivec2(0,1),0),NativeTexel(0,base+ivec2(1,1),0),f.x),f.y);
}
vec4 Feature(ivec2 p, ivec2 size)
{
    uint i = (gl_WorkGroupID.z*uint(size.x*size.y)+uint(p.y*size.x+p.x))*2u;
    return vec4(unpackHalf2x16(sourceWords[i]),unpackHalf2x16(sourceWords[i+1u]));
}
vec4 Gather(vec2 uv, int c)
{
    ivec2 p = ivec2(floor(uv*vec2(FeatureSize)-0.5));
    return vec4(Feature(p+ivec2(0,1),FeatureSize)[c],
                Feature(p+ivec2(1,1),FeatureSize)[c],
                Feature(p+ivec2(1,0),FeatureSize)[c],
                Feature(p,FeatureSize)[c]);
}
void Store(ivec2 p, vec4 color)
{
    uint i=(gl_WorkGroupID.z*uint(OutputSize.x*OutputSize.y)+uint(p.y*OutputSize.x+p.x))*2u;
#ifdef CUNNY_TEXTURE_INPUT
    // GL imageStore to the model's RGBA16F work textures truncates F32.
    if (textureInput != 0u) {
        targetWords[i]=PackFragmentHalf(color.xy);
        targetWords[i+1u]=PackFragmentHalf(color.zw);
        return;
    }
#endif
    targetWords[i]=packHalf2x16(color.xy);
    targetWords[i+1u]=packHalf2x16(color.zw);
}
)";
    if(artwork){
        const std::string original="layout(push_constant) uniform NativeOffset { uint nativeWordOffset; uint outputWordOffset; };";
        const std::string mode = nativeLayerAlpha ? "" : " uint textureInput;";
        source.replace(source.find(original), original.size(),
            "layout(push_constant) uniform NativeOffset { uint nativeWordOffset; uint outputWordOffset; uvec2 sourceView;" + mode + " };");
        const auto macro=[&](const std::string& type,const std::string& name,const std::string& value){
            const std::string original="const "+type+" "+name+" = "+value+";";
            const auto at=source.find(original);if(at!=std::string::npos)source.replace(at,original.size(),"#define "+name+" ("+value+")");
        };
        macro("ivec2","FeatureSize","NativeSize * ivec2(4,2)");
        macro("ivec2","ReconstructedSize","NativeSize * 2");
        macro("vec2","MAIN_size","vec2(NativeSize)");
        macro("vec2","MAIN_pt","1.0 / MAIN_size");
    }
    if (pass < 6)
    {
        // Use the same F32 fallback as the shared OpenGL kernels, retaining
        // their RGBA16F stores. No model weights or convolution math are copied.
        source += halfMath ? "#define V4 f16vec4\n#define V3 f16vec3\n#define M4 f16mat4\n#define M3x4 f16mat3x4\n#define F float16_t\n"
                           : "#define V4 vec4\n#define V3 vec3\n#define M4 mat4\n#define M3x4 mat3x4\n#define F float\n";
        source += "#define texelFetch NativeTexel\n#define MAIN_tex NativeLinear\n#define imageStore(image,p,color) Store(p,vec4(color))\n";
        for (const char* name : {"in", "conv1", "conv2", "conv3", "conv4"})
        {
            source += artwork?"#define "+std::string(name)+"_pt (1.0/vec2(FeatureSize))\n":"const vec2 "+std::string(name)+"_pt = 1.0/vec2(FeatureSize);\n";
            source += "#define " + std::string(name) + "_gather Gather\n";
        }
        const std::string kernel = Kernels[pass];
        const auto body = kernel.find(pass == 0 ? "#define l0" : "shared V4");
        const auto licenseEnd = kernel.find("#version");
        if (body == std::string::npos || licenseEnd == std::string::npos) return {};
        source += kernel.substr(0,licenseEnd);
        if (halfMath && expandVectors && pass >= 1 && pass <= 4)
            return source + CuNNyShaders::ExpandHalfProducts(kernel.substr(body));
        return source + kernel.substr(body);
    }
    source += R"(
#ifdef CUNNY_TEXTURE_INPUT
uint PackTextureRGB(vec4 color)
{
    return FragmentUNorm8(color.r)|(FragmentUNorm8(color.g)<<8)|(FragmentUNorm8(color.b)<<16)|0xFF000000u;
}
#endif
void StoreFinal(ivec2 p, vec4 color)
{
    uint i=outputWordOffset+gl_WorkGroupID.z*uint(OutputSize.x*OutputSize.y)+uint(p.y*OutputSize.x+p.x);
#ifdef CUNNY_ARTWORK
#ifdef CUNNY_NATIVE_LAYER_ALPHA
    targetWords[i]=packUnorm4x8(color);
#elif defined(CUNNY_TEXTURE_INPUT)
    targetWords[i]=textureInput != 0u ? PackTextureRGB(color) : packUnorm4x8(vec4(color.rgb,1.0));
#else
    targetWords[i]=packUnorm4x8(vec4(color.rgb,1.0));
#endif
#else
    targetWords[i]=packUnorm4x8(vec4(color.rgb,1.0).bgra);
#endif
}
)";
    if(nativeLayerAlpha)source+=R"(
vec4 NativeLayerSource(ivec2 p)
{
    vec4 color=Feature(p,ReconstructedSize);
    uint i=gl_WorkGroupID.z*uint(ReconstructedSize.x*ReconstructedSize.y)+uint(p.y*ReconstructedSize.x+p.x);
    color.a=unpackHalf2x16(alphaWords[i].y).y;
    return color;
}
)";
    if (scale == 2)
        return source + "void main(){ivec2 p=ivec2(gl_GlobalInvocationID.xy);if(any(greaterThanEqual(p,OutputSize)))return;StoreFinal(p,"+
            (nativeLayerAlpha?"NativeLayerSource(p)":"Feature(p,ReconstructedSize)")+");}\n";
    source += R"(
const vec2 uOutputSize = vec2(OutputSize);
const vec2 uSourceShift = vec2(0.0);
const bool uUseCoverageSource = false;
const bool uTransparentSourceAware = false;
const bool uBoundedCoverageAlpha = false;
const bool uResolvePremultipliedRGB = false;
const bool uBilinearAlpha = false;
#define SOURCE_SIZE ReconstructedSize
#ifdef CUNNY_TEXTURE_INPUT
// GL stores the 2x texture in RGBA8 before the final spline pass.
vec4 ArtworkTexel(ivec2 p)
{
    vec4 color = Feature(clamp(p,ivec2(0),ReconstructedSize-1),ReconstructedSize);
    return textureInput != 0u ? TextureUNorm8(PackTextureRGB(color)) : color;
}
#define SourceTexel(p) ArtworkTexel(p)
#else
#define SourceTexel(p) Feature(clamp(p,ivec2(0),ReconstructedSize-1),ReconstructedSize)
#endif
#define COVERAGE_ALPHA(p) 1.0
)";
    if(nativeLayerAlpha)
    {
        const std::string original="#define SourceTexel(p) Feature(clamp(p,ivec2(0),ReconstructedSize-1),ReconstructedSize)";
        source.replace(source.find(original),original.size(),"#define SourceTexel(p) NativeLayerSource(clamp(p,ivec2(0),ReconstructedSize-1))");
    }
    if(artwork){
        const std::string original="const vec2 uOutputSize = vec2(OutputSize);";
        source.replace(source.find(original),original.size(),"#define uOutputSize vec2(OutputSize)");
    }
    std::string spline = k2DSpline36FS;
    const auto version = spline.find("#version");
    spline.erase(version, spline.find('\n',version)-version+1);
    return source + spline + "void main(){ivec2 p=ivec2(gl_GlobalInvocationID.xy);if(any(greaterThanEqual(p,OutputSize)))return;StoreFinal(p,FilterSpline36(vec2(p)+0.5));}\n";
}
}
