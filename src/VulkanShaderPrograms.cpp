// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanShaderPrograms.h"
#include "CaptureCrossfade.h"
#include "LocalizedArtworkCoverage.h"
#include <string_view>
#include "VulkanHalfStoreShader.h"
#include "VulkanLayerInputLayout.h"
#include "VulkanColorShader.h"
#include "SourceReconstructionShader.h"
namespace {
#include "OpenGL_shaders/2DNNEDI3_VerticalCS.h"
#include "OpenGL_shaders/2DNNEDI3_HorizontalCS.h"
#include "OpenGL_shaders/2DSpline36FS.h"
#include "OpenGL_shaders/2DXBRZ_FreescaleFS.h"
#include "OpenGL_shaders/2DReconstructionAlphaFS.h"
#include "OpenGL_shaders/2DNativeResolveFS.h"
#include "OpenGL_shaders/2DNativeBoundaryGuardFS.h"
#include "OpenGL_shaders/2DNativeUpscaleFS.h"
#include "OpenGL_shaders/2DOverlayCompositeFS.h"
#include "OpenGL_shaders/2DMidpointAlphaFS.h"
#include "OpenGL_shaders/2DNative3DResolveFS.h"
#include "OpenGL_shaders/3DAlphaAwareMipFS.h"
#include "OpenGL_shaders/3DTexcacheRepackFS.h"

std::string ShaderBody(const char* text)
{
    std::string body = text;
    const auto version = body.find("#version");
    body.erase(version, body.find('\n', version) - version + 1);
    return body;
}
}
namespace melonDS::VulkanShaders
{
std::string CaptureCrossfadeBlend()
{
    return std::string("#version 450\n") + CaptureCrossfade::Shader + R"(
layout(local_size_x=8,local_size_y=8) in;
layout(std430,binding=0) readonly buffer Endpoints {uint pixels[];} pair;
layout(std430,binding=1) writeonly buffer Output {uint pixels[];} lcd;
layout(push_constant) uniform Params {uvec4 cuts; uvec2 weights; uint slot;} params;
void main()
{
    uvec2 p = gl_GlobalInvocationID.xy;
    uint width = 256u * params.cuts.w;
    uint area = width * 192u * params.cuts.w;
    uint i = p.y * width + p.x;
    uvec3 shift = uvec3(0,8,16);
    uvec3 a = (uvec3(pair.pixels[i]) >> shift) & 255u;
    uvec3 b = (uvec3(pair.pixels[i+area]) >> shift) & 255u;
    uvec3 rgb = crossfade(a, b, p, params.cuts, params.weights);
    lcd.pixels[params.slot*area+i] = 0xff000000u | rgb.r | (rgb.g<<8u) | (rgb.b<<16u);
}
)";
}

std::string ScanoutArtworkPatch()
{
    return std::string("#version 450\n") + LocalizedArtworkCoverageGLSL + R"glsl(
layout(local_size_x=8,local_size_y=8) in;
layout(std430,binding=0) readonly buffer Source { uint enhanced[]; };
layout(std430,binding=1) buffer Target { uint lcd[]; };
layout(std430,binding=2) readonly buffer Coverage { uint cells[]; };
layout(push_constant) uniform Params { uvec4 rect, marker; uvec2 origin; uint scale, screen, slot, collar, useMap; } p;
float patchCoverage(uvec2 pos,uvec4 rect) {
    if (any(lessThan(pos,rect.xy)) || any(greaterThanEqual(pos,rect.zw))) return 0.0;
    uvec2 extent=uvec2(256,192)*p.scale;
    uvec2 lo=pos-rect.xy, hi=rect.zw-1u-pos;
    // A clipped rectangle has no seam along the physical LCD border.
    if (rect.x==0u) lo.x=p.collar*p.scale;
    if (rect.z==extent.x) hi.x=p.collar*p.scale;
    if (rect.y==0u) lo.y=p.collar*p.scale;
    if (rect.w==extent.y) hi.y=p.collar*p.scale;
    uvec2 edge=min(lo,hi);
    return smoothstep(0.0,float(p.collar*p.scale),float(min(edge.x,edge.y)));
}
void main() {
    uvec2 pos = p.origin + gl_GlobalInvocationID.xy;
    if (any(greaterThanEqual(pos,max(p.rect.zw,p.marker.zw)))) return;
    uvec2 nativePos=pos/p.scale;
    float coverage=p.useMap==0u ? patchCoverage(pos,p.rect) :
        artworkCoverage(cells[(p.screen*192u+nativePos.y)*256u+nativePos.x],ivec2(pos),int(p.scale),int(p.collar));
    float w=max(coverage,patchCoverage(pos,p.marker));
    if (w==0.0) return;
    uvec2 extent=uvec2(256,192)*p.scale;
    uint dst=(p.screen*extent.y+pos.y)*extent.x+pos.x;
    uint color=enhanced[2u*p.slot*extent.x*extent.y+dst];
    lcd[dst]=w==1.0 ? color : packUnorm4x8(mix(unpackUnorm4x8(lcd[dst]),unpackUnorm4x8(color),w));
}
)glsl";
}

std::string PostprocessingMasterBrightness(int scale, bool expandShiftedRGB6)
{
    return "#version 450\nconst uint Scale=" + std::to_string(scale) +
        "u;\nconst uint PreserveFilteredColor=" + std::to_string(PreserveFilteredColor) +
        "u;\nconst bool ExpandShiftedRGB6=" + (expandShiftedRGB6 ? "true" : "false") +
        ";\n" + VulkanColorShader + R"(
layout(local_size_x=8,local_size_y=8) in;
layout(std430,binding=1) buffer Output {uint pixels[];} outputData;
layout(push_constant) uniform BrightnessParams {uint firstLCD;} params;
layout(std430,binding=3) readonly buffer Controls {uvec4 rows[384];} controls;
void main()
{
    uvec3 p=gl_GlobalInvocationID;
    uint row=(params.firstLCD+p.z)*192u+p.y/Scale,index=(p.z*192u*Scale+p.y)*256u*Scale+p.x;
    uint source=outputData.pixels[index],control=controls.rows[row].y;
    uvec3 channels=(uvec3(source)>>RGB6Shift)&255u;
    if ((control & 0x04000000u) != 0u && (control & PreserveFilteredColor) == 0u) {
        uint rgb=packed(channels.bgr>>2u,RGB6Shift);
        uint physical=brightnessBGRA(rgb,control);
        uint colorMask=ExpandShiftedRGB6 ? 0x00FFFFFFu : 0x00FCFCFCu;
        outputData.pixels[index]=(physical&colorMask)|(source&0xFF000000u);
    } else if (ExpandShiftedRGB6) {
        // Neutral and already-brightened input should not be requantized.
        // At RGB6 code positions this replicates the high bits; between
        // those positions preserve the low bits generated by the filter.
        channels=min(channels+(channels>>6u),uvec3(255u));
        outputData.pixels[index]=packed(channels,RGB6Shift)|(source&0xFF000000u);
    }
}
)";
}

std::string CutsceneComposite()
{
    return R"(#version 450
layout(local_size_x=8,local_size_y=8) in;
layout(binding=0,std430) readonly buffer Base { uint base[]; };
layout(binding=1,std430) readonly buffer Mask { uint mask[]; };
layout(binding=2,std430) readonly buffer A { uint a[]; };
layout(binding=3,std430) readonly buffer B { uint b[]; };
layout(binding=4,std430) writeonly buffer Output { uint result[]; };
layout(push_constant) uniform Parameters { uint scale, offsetA, offsetB, firstScreen; };
void main() {
    uvec3 p = gl_GlobalInvocationID;
    p.z += firstScreen;
    uint stride = 256*scale;
    uint i = (p.z*192*scale+p.y)*stride+p.x;
    uint m = mask[(p.z*192+p.y/scale)*256+p.x/scale];
    if (m==0) { result[i]=base[i]; return; }
    uint texel = (((m&511)-1)*scale+p.y%scale)*stride+p.x;
    uint rgba = (m&512)!=0 ? b[offsetB+texel] : a[offsetA+texel];
    uvec3 rgb = (uvec3(rgba)>>uvec3(0,8,16))&255;
    uint factor=min(16u,(m>>16)&31u);
    if ((m>>30)==1) rgb+=((255-rgb)*factor)>>4;
    if ((m>>30)==2) rgb-=(rgb*factor+15)>>4;
    result[i]=0xff000000u|(rgb.r<<16)|(rgb.g<<8)|rgb.b;
}
)";
}

std::string NeuralPass(bool vertical)
{
    std::string body = vertical ? k2DNNEDI3_VerticalCS : k2DNNEDI3_HorizontalCS;
    const auto version = body.find("#version");
    if (version == std::string::npos)
        return {};
    body.erase(version, body.find('\n', version) - version + 1);
    std::string source = "#version 450\n#define VULKAN_NNEDI3\n";
    source += VulkanHalfStoreFunctions();
    source += R"(
layout(std430,binding=0) readonly buffer SourcePixels {uint sourceWords[];};
layout(std430,binding=1) writeonly buffer TargetPixels {uint targetWords[];};
// Raw input and alpha planes use one word per texel. Half-float RGBA
// planes use aligned pairs in those same storage buffer descriptors.
layout(std430,binding=0) readonly buffer SourceRGBA {uvec2 sourcePairs[];};
layout(std430,binding=1) writeonly buffer TargetRGBA {uvec2 targetPairs[];};
layout(push_constant) uniform Work {ivec2 uSrcSize; uint sourceOffset, flags;} work;
#define uSrcSize work.uSrcSize
#define uAlphaOnly ((work.flags & 4u) != 0u)
#define uPredictAlpha ((work.flags & 8u) != 0u)
#define uBoundedCoverageAlpha ((work.flags & 16u) != 0u)
#define uPremultiplyInput ((work.flags & 33u) == 33u)
const ivec2 uWorkOrigin = ivec2(0);
vec4 NNEDI3Fetch(ivec2 p)
{
    uint pixel = gl_WorkGroupID.z * uint(uSrcSize.x * uSrcSize.y) + uint(p.y * uSrcSize.x + p.x);
    if ((work.flags & 1u) != 0u)
    {
        uint packed = sourceWords[work.sourceOffset+pixel];
        if ((work.flags & 2u) == 0u) packed &= 0xFFFCFCFCu;
        vec4 rgba = unpackUnorm4x8(packed);
        return uAlphaOnly ? vec4(rgba.a) : rgba;
    }
    if (uAlphaOnly) return vec4(unpackHalf2x16(sourceWords[pixel]).x);
    uvec2 packed = sourcePairs[pixel];
    return vec4(unpackHalf2x16(packed.x), unpackHalf2x16(packed.y));
}
void NNEDI3Store(ivec2 p, vec4 color)
{
)";
    source += vertical ? "    ivec2 size = uSrcSize * ivec2(1, 2);\n" :
                         "    ivec2 size = uSrcSize * ivec2(2, 1);\n";
    source += R"(
    uint pixel = gl_WorkGroupID.z * uint(size.x * size.y) + uint(p.y * size.x + p.x);
    if (uAlphaOnly) targetWords[pixel] = FragmentHalf(color.a);
    else
    {
        uvec2 packed;
        if ((work.flags & (32u | 128u)) != 0u)
            packed = uvec2(PackFragmentHalf(color.xy), PackFragmentHalf(color.zw));
        else
        {
            packed = uvec2(packHalf2x16(color.xy), packHalf2x16(color.zw));
            if (uPredictAlpha)
                packed.y = (packed.y & 65535u) | (FragmentHalf(color.a) << 16u);
        }
        targetPairs[pixel] = packed;
    }
}
)";
    return source + body + R"(
// Lanes read one channel and tap at a time. With eight lanes per row,
// a 24-float stride places four consecutive rows in distinct banks on
// 32-bank GPUs. Both axis footprints fit in the padded row.
const int TileStride = 24;
shared float channels[4][TILE_HEIGHT][TileStride];

float nnedi3_tile_component(ivec2 pixel, int dx, int dy, int component)
{
    ivec2 p = pixel + TILE_HALO + ivec2(dx, dy);
    return channels[component][p.y][p.x];
}

vec4 nnedi3_tile_color(ivec2 pixel)
{
    ivec2 p = pixel + TILE_HALO;
    return vec4(channels[0][p.y][p.x], channels[1][p.y][p.x],
                channels[2][p.y][p.x], channels[3][p.y][p.x]);
}

void nnedi3_load_tile(ivec2 origin)
{
    uint flags = 0u;
    vec4 reference = NNEDI3Fetch(clamp(origin, ivec2(0), uSrcSize - 1));
    if (uPremultiplyInput)
        reference.rgb *= reference.a;
    // For a multiple of 1/1024 the sum and sum of squares over 32
    // identical taps are exact. The network's variance is then zero.
    if (any(notEqual(fract(reference * 1024.0), vec4(0))))
        flags |= 1u;
    for (uint i = gl_LocalInvocationIndex; i < uint(TILE_WIDTH * TILE_HEIGHT);
         i += gl_WorkGroupSize.x * gl_WorkGroupSize.y)
    {
        ivec2 p = ivec2(int(i) % TILE_WIDTH, int(i) / TILE_WIDTH);
        vec4 color = NNEDI3Fetch(clamp(origin - TILE_HALO + p, ivec2(0), uSrcSize - 1));
        if (uPremultiplyInput)
            color.rgb *= color.a;
        if (any(notEqual(reference, color)))
            flags |= 1u;
        // Equal RGB sample planes have identical network outputs, even
        // when the luminance varies across the footprint.
        if (color.r != color.g || color.g != color.b)
            flags |= 2u;
        for (int c = 0; c < 4; ++c)
            channels[c][p.y][p.x] = color[c];
    }
    if (gl_LocalInvocationIndex == 0u)
        tileFlags = 0u;
    barrier();
    if (flags != 0u)
        atomicOr(tileFlags, flags);
    barrier();
}
)";
}

std::string Native3DResolve()
{
    return "#version 450\n#define VULKAN_NATIVE_3D_RESOLVE\n" + ShaderBody(k2DNative3DResolveFS);
}

std::string TextureModelAlphaRepack(bool splineRGB)
{
    std::string source = R"(#version 450
#define VULKAN_TEXTURE_REPACK
#define VULKAN_SOURCE_RECONSTRUCTION
layout(local_size_x=8,local_size_y=8)in;
layout(std430,binding=0)readonly buffer Native{uint pixels[];} inputData;
layout(std430,binding=1)readonly buffer RGB{uint pixels[];} rgbData;
layout(std430,binding=2)writeonly buffer Cache{uint pixels[];} outputData;
layout(std430,binding=3)readonly buffer Alpha{uint pixels[];} maskData;
layout(push_constant)uniform Parameters{uint width,height,scale,binaryAlpha,alpha,rgbaOffset;}cmd;
#define uOutputSize vec2(uvec2(cmd.width,cmd.height)*cmd.scale)
#define textureSize(source,lod) ivec2(cmd.width,cmd.height)
#define texelFetch(source,p,lod) unpackUnorm4x8(inputData.pixels[uint((p).y)*cmd.width+uint((p).x)])
)";
    if (splineRGB)
        source += "#define TEXTURE_SPLINE_COLORS\n";
    // Reuse the actual GL midpoint-alpha operation, with only fetch adapters.
    const std::string alpha = k2DMidpointAlphaFS;
    const auto start = alpha.find("float SampleMidpointAlpha");
    const auto end = alpha.find("void main", start);
    if (start == std::string::npos || end == std::string::npos)
        return {};
    source += alpha.substr(start, end - start);
    source += "\n#undef textureSize\n#undef texelFetch\n";
    source += R"(
#define SOURCE_SIZE ivec2(cmd.width,cmd.height)
#define COVERAGE_ALPHA(p) 1.0
const vec2 uSourceShift=vec2(0);
const bool uUseCoverageSource=false,uTransparentSourceAware=false,uBoundedCoverageAlpha=false;
const bool uResolvePremultipliedRGB=false,uBilinearAlpha=false;
vec4 SourceTexel(ivec2 p){return unpackUnorm4x8(inputData.pixels[uint(p.y)*cmd.width+uint(p.x)]);}
)";
    source += VulkanHalfStoreFunctions() + ShaderBody(k2DSpline36FS) + ShaderBody(k3DTexcacheRepackFS) + R"(
void main(){
    uvec2 p=gl_GlobalInvocationID.xy,size=uvec2(cmd.width,cmd.height)*cmd.scale;
    if(any(greaterThanEqual(p,size)))return;
    uint pixel=p.y*size.x+p.x;
#ifdef TEXTURE_SPLINE_COLORS
    // GL's color work product is RGBA8 before independent alpha replacement.
    vec4 color=unpackUnorm4x8(PackFragmentUNorm4x8(FilterSpline36(vec2(p)+0.5)));
#else
    vec4 color=unpackUnorm4x8(rgbData.pixels[pixel]);
#endif
    if(cmd.alpha==1u){
        // The production 3D loader's separate alpha target is RGBA8.
        color.a=FilterSpline36(vec2(p)+0.5).a;
    }else if(cmd.alpha==2u||cmd.alpha==3u)color.a=unpackUnorm4x8(maskData.pixels[pixel]).a;
    else color.a=SampleMidpointAlpha(vec2(p)+0.5);
    // Match the RGBA8 alpha-replacement store before integer-cache conversion.
    color.a=float(FragmentUNorm8(color.a))/255.0;
    color=unpackUnorm4x8(packUnorm4x8(color));
    if((cmd.binaryAlpha&4u)!=0u){outputData.pixels[pixel]=packUnorm4x8(color);return;}
    if(cmd.rgbaOffset!=0u)outputData.pixels[cmd.rgbaOffset+pixel]=packUnorm4x8(color);
    color=ApplyTextureAlphaPolicy(color,(cmd.binaryAlpha&1u)!=0u,(cmd.binaryAlpha&2u)!=0u);
    uvec4 c=uvec4(QuantizeRGB8ToRGB6(color.r*255.0),QuantizeRGB8ToRGB6(color.g*255.0),QuantizeRGB8ToRGB6(color.b*255.0),QuantizeChannel(color.a,31.0));
    outputData.pixels[pixel]=c.r|(c.g<<8)|(c.b<<16)|(c.a<<24);
}
)";
    return source;
}

std::string TextureAlphaAwareMips()
{
    std::string shader = R"(#version 450
#define VULKAN_TEXTURE_ALPHA_MIP
#define VULKAN_TEXTURE_REPACK
layout(local_size_x=8,local_size_y=8)in;
layout(std430,binding=0)readonly buffer SourcePixels{uint pixels[];} inputData;
layout(std430,binding=1)buffer MipPixels{uint pixels[];} mipData;
layout(push_constant)uniform Parameters{uint width,height,sourceOffset,targetOffset,packedOffset,first,preserveTransparentRGB;}cmd;
#define uSourceSize ivec2(cmd.width,cmd.height)
vec4 ReadMipTexel(ivec2 p){
    uint offset=cmd.sourceOffset+uint(p.y)*cmd.width+uint(p.x);
    return unpackUnorm4x8(cmd.first!=0u?inputData.pixels[offset]:mipData.pixels[offset]);
}
#define texelFetch(source,p,lod) ReadMipTexel(p)
)";
    shader += VulkanHalfStoreFunctions() + ShaderBody(k3DAlphaAwareMipFS) + ShaderBody(k3DTexcacheRepackFS) + R"(
void main(){
    uvec2 p=gl_GlobalInvocationID.xy,size=cmd.first>=2u?uvec2(cmd.width,cmd.height):max(uvec2(1),uvec2(cmd.width,cmd.height)/2u);
    if(any(greaterThanEqual(p,size)))return;
    uint pixel=p.y*size.x+p.x;
    // GL stores each reduction to RGBA8 before the next reduction and repack.
    vec4 reduced;
    uint rgba;
    if(cmd.first>=2u){
        rgba=inputData.pixels[cmd.sourceOffset+pixel];
        if(cmd.first==2u){
          if((rgba>>24)>=128u)rgba|=0xff000000u;
          else{
            // Match TextureMipApplyBinaryAlphaCutout followed by
            // PadTransparentTextureRGBIterations: only alpha-present immediate
            // neighbours contribute, integer averages, no padding propagation.
            uvec3 sum=uvec3(0);uint count=0u;
            for(int y=-1;y<=1;++y)for(int x=-1;x<=1;++x){
                ivec2 q=ivec2(p)+ivec2(x,y);
                if(any(lessThan(q,ivec2(0)))||any(greaterThanEqual(q,ivec2(size))))continue;
                uint c=inputData.pixels[cmd.sourceOffset+uint(q.y)*size.x+uint(q.x)];
                if((c>>24)<128u)continue;
                sum+=uvec3(c&255u,(c>>8)&255u,(c>>16)&255u);++count;
            }
            if(count!=0u)sum/=count;
            rgba=sum.r|(sum.g<<8)|(sum.b<<16);
          }
        }
        reduced=unpackUnorm4x8(rgba);
    }else{
        reduced=FilterAlphaAwareMip(ivec2(p));
        rgba=PackFragmentUNorm4x8(reduced);
    }
    mipData.pixels[cmd.targetOffset+pixel]=rgba;
    vec4 color=unpackUnorm4x8(rgba);
    // Padded scaled sources retain transparent RGB, as in the GL direct path.
    if(cmd.first!=3u)color=ApplyTextureAlphaPolicy(color,true,cmd.preserveTransparentRGB!=0u);
    uvec3 rgb=cmd.first==3u?uvec3(QuantizeRGB8ToRGB6Roundtrip(color.r*255.0),
        QuantizeRGB8ToRGB6Roundtrip(color.g*255.0),QuantizeRGB8ToRGB6Roundtrip(color.b*255.0)):
        uvec3(QuantizeRGB8ToRGB6(color.r*255.0),QuantizeRGB8ToRGB6(color.g*255.0),QuantizeRGB8ToRGB6(color.b*255.0));
    uvec4 packed=uvec4(rgb,QuantizeChannel(color.a,31.0));
    mipData.pixels[cmd.packedOffset+pixel]=packed.r|(packed.g<<8)|(packed.b<<16)|(packed.a<<24);
}
)";
    return shader;
}

std::string FinalSpline36()
{
    return "#version 450\n#define VULKAN_FINAL_UPSCALE\n" + ShaderBody(k2DSpline36FS);
}

std::string NeuralScreenResolve()
{
    return "#version 450\n#define VULKAN_FINAL_UPSCALE\n#define VULKAN_NNEDI3_RESOLVE\n" +
        ShaderBody(k2DSpline36FS);
}

std::string NeuralResolve()
{
    std::string body=k2DSpline36FS;
    const auto version=body.find("#version");
    body.erase(version,body.find('\n',version)-version+1);
    std::string source=R"(#version 450
#define VULKAN_SOURCE_RECONSTRUCTION
#define VULKAN_NNEDI3_ARTWORK_RESOLVE
layout(local_size_x=8,local_size_y=8)in;
layout(std430,binding=0)readonly buffer Neural{uint pixels[];} neural;
layout(std430,binding=0)readonly buffer NeuralRGBA{uvec2 pixels[];} neuralRGBA;
layout(std430,binding=1)writeonly buffer Output{uint pixels[];} outputData;
layout(push_constant)uniform Parameters{ivec2 size;uint flags,outputOffset;} work;
#define Scale (work.flags >> 8u)
#define NeuralScale (Scale>=4u?4:2)
#define SOURCE_SIZE (work.size*NeuralScale)
#define uOutputSize vec2(work.size*int(Scale))
#define uSourceShift vec2(0.5-float(NeuralScale)*0.5)
#define AlphaOnly ((work.flags&4u)!=0u)
#define PreserveAlpha ((work.flags&64u)!=0u)
#define TextureRGBA8 ((work.flags&128u)!=0u)
#define uResolvePremultipliedRGB ((work.flags&32u)!=0u)
const bool uUseCoverageSource=false,uTransparentSourceAware=false,uBilinearAlpha=false;
#define uBoundedCoverageAlpha ((work.flags&16u)!=0u)
#define COVERAGE_ALPHA(p) 1.0
vec4 SourceTexel(ivec2 p)
{
    uint offset=gl_WorkGroupID.z*uint(SOURCE_SIZE.x*SOURCE_SIZE.y)+uint(p.y*SOURCE_SIZE.x+p.x);
    if (AlphaOnly) return vec4(unpackHalf2x16(neural.pixels[offset]).x);
    uvec2 packed = neuralRGBA.pixels[offset];
    return vec4(unpackHalf2x16(packed.x),unpackHalf2x16(packed.y));
}
)";
    source+=VulkanHalfStoreFunctions();
    source+=body;
    source+=R"(
void main()
{
    ivec2 p=ivec2(gl_GlobalInvocationID.xy),size=work.size*int(Scale);
    // Every lane participates in loading the tile, including the padding
    // around artwork whose scaled extent is smaller than its last group.
    bool matched = int(Scale) == NeuralScale && !uBoundedCoverageAlpha && !uResolvePremultipliedRGB;
    vec4 color = ResolveNeural(p, matched);
    if(any(greaterThanEqual(p,size)))return;
    if(AlphaOnly)color=vec4(TextureRGBA8?color.a:unpackHalf2x16(FragmentHalf(color.a)).x);
    else if(!PreserveAlpha)color.a=1.0;
    uint offset=work.outputOffset+gl_WorkGroupID.z*uint(size.x*size.y)+uint(p.y*size.x+p.x);
    uint packed=TextureRGBA8 ? PackFragmentUNorm4x8(color) : packUnorm4x8(color);
    if(uResolvePremultipliedRGB && !TextureRGBA8)
        packed=(packed&0x00FFFFFFu)|(FragmentUNorm8(color.a)<<24u);
    outputData.pixels[offset]=packed;
}
)";
    return source;
}


static constexpr const char* DirectRasterColor=R"(
vec4 DirectRasterColor(uint color) {
    uvec4 codes=(uvec4(color)>>uvec4(0,8,16,24))&uvec4(63,63,63,31);
    return vec4((codes*255u+uvec4(31,31,31,15))/uvec4(63,63,63,31))/255.0;
}
)";

std::string CaptureSpritePresentation()
{
    // Use the live compositor's pass-through test, including its tolerance
    // for small filtering errors in the black and white endpoint images.
    const std::string_view body=k2DOverlayCompositeFS;
    const auto start=body.find("bool PresentationEndpointLooksPassThrough(");
    const auto end=body.find("\n}",start);
    if (start==body.npos || end==body.npos) return {};
    return DirectRasterColor+std::string(body.substr(start,end+2-start));
}

std::string Hybrid(bool conservative, bool LegacySupported, bool RasterRetentionSupported)
{
    std::string body=k2DOverlayCompositeFS;
    const auto version=body.find("#version");body.erase(version,body.find('\n',version)-version+1);
    std::string source="#version 450\n#define VULKAN_HYBRID_COMPOSITE\nlayout(constant_id=0)const uint Scale=1u;\n";
    source += VulkanColorShader;
    source += DirectRasterColor;
    source+=std::string("#define uConservativeHybrid ")+(conservative?"((cmd.flags & (128u << gl_GlobalInvocationID.z)) == 0u)\n":"false\n");
    if (RasterRetentionSupported)
        source += "#define RETAIN_OVERLAY_RASTER\nlayout(std430,binding=12) writeonly buffer RetainedCapture {uint pixels[];} retained;\n";
    source+=VulkanScanoutLayerRows;
    source+=VulkanHalfStoreFunctions();
    if(LegacySupported)source+="layout(std430,binding=11)readonly buffer Legacy {uint pixels[];} legacy;\n";
    source+=LegacySupported?"#define uHybridLegacyCandidate ((cmd.flags&32u)!=0u&&(scene.rows[gl_GlobalInvocationID.z*192u+gl_GlobalInvocationID.y/Scale].enhancedMask&HybridCleanLegacyCandidate)!=0u)\n":"#define uHybridLegacyCandidate false\n";
    source+=R"(
layout(local_size_x=8,local_size_y=8) in;
layout(std430,binding=0) readonly buffer Black {uint pixels[];} black;
layout(std430,binding=1) buffer White {uint pixels[];} white;
layout(std430,binding=2) readonly buffer Foreground {uint pixels[];} foreground;
layout(std430,binding=3) readonly buffer Base {uint pixels[];} base;
layout(std430,binding=4) readonly buffer Fallback {uint pixels[];} fallback;
struct NativeLayerPixel {uint topColor,secondColor,meta;};
layout(std430,binding=5) readonly buffer Metadata {NativeLayerPixel pixels[];} metadata;
struct Native3DProducts {uint visual,semantics,compositor;};
layout(std430,binding=6) readonly buffer Resolved3D {Native3DProducts pixels[];} native3D;
layout(std430,binding=7) readonly buffer Layers {LayerRow rows[576];} scene;
layout(std430,binding=8) readonly buffer Controls {uvec4 rows[384];} controls;
layout(std430,binding=9) writeonly buffer Output {uint pixels[];} outputData;
layout(binding=10) uniform usampler2D raster;
layout(push_constant) uniform Parameters {uint flags,captureBackdrop;uint finalRows[12],filteredRows[12],paneBounds[4];} cmd;
const int OverlayBlackTex=0,OverlayWhiteTex=1,Direct3DTexture=2,NativeMetaTex=3,NativeTopColorTex=4,
    HybridForegroundTex=5,HybridNativeFallbackTex=6,NativeRole3DTex=7,Hybrid2DBaseTex=8,HybridLegacyCandidateTex=9;
#define uDebugTintBySource ((cmd.flags&64u)!=0u)
#define uLegacyUnderlayEndpoint ((cmd.flags&16u)!=0u)
#define uDirect3DPresentationSpace ((cmd.flags & 32768u) == 0u && (cmd.flags & (128u << gl_GlobalInvocationID.z)) != 0u)
#define uHybridWindowEdgeAssist ((cmd.flags&1u)!=0u)
#define uHybridTarget2AlphaBlendAssist ((cmd.flags&2u)!=0u)
#define uHybridNativeEffectGuard ((cmd.flags&4u)!=0u)
#define uHybridForeground2DBase ((cmd.flags&8u)!=0u && !uHybridLegacyCandidate)
#define uHybridForceOverlayAssist false
#define uHybridDebugMode 0
#define uScaleFactor int(Scale)
vec2 fTexcoord;vec4 oColor;
bool retainRaster(){return (cmd.flags&4096u)!=0u && uDirect3DPresentationSpace;}
uint currentRaster;
int HybridBGOffset(int line){return int(controls.rows[gl_GlobalInvocationID.z*192u+uint(line)].z);}
void LoadHybridRow(int line);
ivec2 HybridTextureSize(int id,int level){
    if(id==2)return textureSize(raster,0);
    return id==3||id==4||id==7?ivec2(256,192):ivec2(256,192)*int(Scale);
}
vec4 HybridFetch(int id,ivec2 p,int level){
    if(id==2){
        uint color=retainRaster() && all(equal(p,ivec2(gl_GlobalInvocationID.xy))) ?
            currentRaster : texelFetch(raster,p,0).r;
        return DirectRasterColor(color);
    }
    ivec2 size=HybridTextureSize(id,0);
    uint index=(gl_GlobalInvocationID.z*uint(size.y)+uint(p.y))*uint(size.x)+uint(p.x);
    if(id==3)return unpackUnorm4x8(metadata.pixels[index].meta);
    if(id==4)return unpackUnorm4x8(metadata.pixels[index].topColor);
    if(id==7)return unpackUnorm4x8(native3D.pixels[uint(p.y)*256u+uint(p.x)].semantics);
    // OPTIONAL_LEGACY_FETCH
    uint color=id==0?black.pixels[index]:id==1?white.pixels[index]:id==5?foreground.pixels[index]:
        id==8?base.pixels[index]:fallback.pixels[index];
    if (id==5 || id==8) color&=0xfffcfcfcu; // discard companion data below RGB6
    return unpackUnorm4x8(color).bgra;
}
#define textureSize HybridTextureSize
#define texelFetch HybridFetch
#define main HybridMain
)";
    const std::string marker="// OPTIONAL_LEGACY_FETCH";
    source.replace(source.find(marker),marker.size(),LegacySupported?"if(id==9)return unpackUnorm4x8(legacy.pixels[index]).bgra;":"");
    source+=body;
    source+=R"(
#undef main
#undef texelFetch
void LoadHybridRow(int line){
    uint row=gl_GlobalInvocationID.z*192u+uint(line);
    uint priorities=scene.rows[row].priorities,blend=scene.rows[row].blend,factors=scene.rows[row].factors;
    gRowBGPrio=ivec4((uvec4(priorities)>>uvec4(0,2,4,6))&3u);
    gRowEnable3D=(scene.rows[row].enhancedMask&1u)!=0u;
    gRowBlendCnt=int(blend);gRowBlendEffect=int((blend>>6u)&3u);
    gRowBlendCoef=ivec3((uvec3(factors)>>uvec3(0,8,16))&31u);
}
void main(){
    uvec3 p=gl_GlobalInvocationID;
    uint row=p.z*192u+p.y/Scale,index=(p.z*192u*Scale+p.y)*256u*Scale+p.x;
    fTexcoord=(vec2(p.xy)+0.5)/vec2(256u*Scale,192u*Scale);
    // The first two planes contain this frame's white endpoints. The other
    // two are pre-master presentation companions, alternated by scanout.
    uint span=256u*192u*Scale*Scale,local=p.y*256u*Scale+p.x;
    uint parity=(cmd.flags>>11u)&1u;
    // Store the DS-format capture while the LCD samples the same live raster.
    // The other LCD can still select its own fallback, foreground or older overlay.
#ifdef RETAIN_OVERLAY_RASTER
    if(retainRaster()){
        currentRaster=texelFetch(raster,ivec2(p.xy),0).r;
        uint native=(p.y/Scale)*256u+p.x/Scale;
        uint index=(native*Scale+p.y%Scale)*Scale+p.x%Scale;
        retained.pixels[index]=(currentRaster>>24u)!=0u?(currentRaster & 0x1f3f3f3fu):cmd.captureBackdrop;
    }
#endif
    bool finalRow=uConservativeHybrid && (cmd.flags&(512u<<p.z))==0u &&
        (cmd.finalRows[p.z*6u+(p.y/Scale)/32u]&(1u<<((p.y/Scale)%32u)))!=0u;
    if((cmd.flags&(512u<<p.z))!=0u){
        uint prior=white.pixels[(3u-parity)*span+local];
        uint effect=controls.rows[row].w>>8u;
        if((effect&0x1f00u)!=0u){
            uint color=applyEffect((prior>>2u)&0x003f3f3fu,0u,effect);
            prior=((color&0x003f3f3fu)<<2u)|0xff000000u;
        }
        oColor=unpackUnorm4x8(prior);
    }
    else if(finalRow || (uConservativeHybrid && (scene.rows[row].factors&0x40000000u)!=0u))
        oColor=unpackUnorm4x8(fallback.pixels[index]).bgra;
    // Scanout applies affine replacements after Hybrid. Per-layer coverage
    // flags in enhancedMask cannot authorize replacing the whole LCD row.
    else if((scene.rows[row].enhancedMask&1u)==0u && !uDebugTintBySource)oColor=unpackUnorm4x8(fallback.pixels[index]).bgra;
    else HybridMain();
    // Composite once, before retaining the companion for the other LCD.
    if ((cmd.flags&(1u<<18u))!=0u && uDirect3DPresentationSpace && (scene.rows[row].enhancedMask&LiveAffineOBJ)!=0u) {
        uvec2 pair=uvec2(foreground.pixels[index],base.pixels[index]);
        uvec2 rg=(pair&3u)|((pair>>6u)&12u)|((pair>>12u)&48u);
        vec3 art=vec3(uvec3((rg<<2u)|(rg>>4u),pair.x>>24u))/255.0;
        oColor.rgb=mix(oColor.rgb,art,float(pair.y>>24u)/255.0);
    }
    // Resolve the ordered scene before master brightness. The foreground
    // product already includes the underlay and fractional sprite coverage.
    // Replace both the original silhouette and newly covered subpixels.
    if ((cmd.flags & (1u << (19u+p.z)))!=0u) {
        uvec2 cell=p.xy/Scale;
        if (cell.x>=cmd.paneBounds[0] && cell.y>=cmd.paneBounds[1] &&
            cell.x<cmd.paneBounds[2] && cell.y<cmd.paneBounds[3]) {
            uint anchor=(p.z*192u*Scale+cell.y*Scale)*256u*Scale+cell.x*Scale;
            uint fg=foreground.pixels[index];
            if ((fg&0x01000000u)!=0u || (foreground.pixels[anchor]&0x02000000u)!=0u)
                oColor=unpackUnorm4x8((fg&0x00fcfcfcu)|0xff000000u).bgra;
        }
    }
    // Store the pre-master companion before choosing the physical LCD precision.
    uint selected=packUnorm4x8(clamp(oColor,0.0,1.0));
    if(uDirect3DPresentationSpace || (cmd.flags & (8192u << p.z)) != 0u)white.pixels[(2u+parity)*span+local]=selected;
    uvec3 rgb=((uvec3(selected)>>uvec3(0,8,16))&255u)>>2u;
    if (uDebugTintBySource && !uConservativeHybrid)
        rgb = uvec3(FragmentUNorm8(oColor.r), FragmentUNorm8(oColor.g), FragmentUNorm8(oColor.b)) >> 2u;
    uint control=controls.rows[row].y,mode=(control>>14u)&3u,factor=min(control&31u,16u);
    if(mode==1u)rgb+=((63u-rgb)*factor)>>4u;
    if(mode==2u)rgb-=(rgb*factor+15u)>>4u;
    // Expand RGB6 after LCD brightness, as in native scanout.
    uvec3 display=(rgb<<2u)|(rgb>>4u);
    // Rows delegated to the final filter keep its fractional bits on a
    // neutral LCD. Match VulkanFinalUpscale's late brightness encoding.
    if(finalRow && (cmd.filteredRows[p.z*6u+(p.y/Scale)/32u]&(1u<<((p.y/Scale)%32u)))!=0u &&
        (control&0x05000000u)!=0x04000000u) {
        uvec3 filtered=(uvec3(selected)>>uvec3(0,8,16))&255u;
        display=min(filtered+(filtered>>6u),uvec3(255u));
    }
    outputData.pixels[index]=packUnorm4x8(vec4(vec3(display.bgr)/255.0,1.0));
}
)";
    return source;
}

std::string NativeLayerUpscale(bool model, bool tiled4x)
{
    std::string body=k2DNativeUpscaleFS;const auto version=body.find("#version");body.erase(version,body.find('\n',version)-version+1);
    return std::string("#version 450\n#define VULKAN_NATIVE_LAYER_UPSCALE\n") +
        (model ? "#define VULKAN_NATIVE_LAYER_MODEL\n" : "") +
        (tiled4x ? "#define VULKAN_NATIVE_LAYER_TILED_4X\n" : "") +
        "layout(constant_id=0)const uint NativeLayerWidth=256u;\n"
        "layout(constant_id=1)const uint NativeLayerHeight=192u;\n"
        "layout(constant_id=2)const uint NativeLayerScale=1u;\n" + body;
}

std::string NativeLayerModel(bool merge)
{
    std::string sourceCode="#version 450\nlayout(constant_id=0)const uint Width=256u;\n"
        "layout(constant_id=1)const uint Height=192u;\nlayout(constant_id=2)const uint Scale=1u;\n" R"(
layout(local_size_x=8,local_size_y=8) in;
struct NativeLayerPixel {uint topColor,secondColor,meta;};
struct ReconstructedLayerPixel {uint topColor,secondColor,meta,coverage;};
layout(std430,binding=0) readonly buffer Native {NativeLayerPixel pixels[];} nativeData;
layout(std430,binding=1) buffer Reconstructed {ReconstructedLayerPixel pixels[];} reconstructed;
layout(std430,binding=2) writeonly buffer Input {uint pixels[];} modelInput;
layout(std430,binding=3) readonly buffer Colors {uint pixels[];} modelColors;
layout(push_constant) uniform Parameters {uint plane;} cmd;
)";
    if (!merge) return sourceCode+R"(
void main()
{
    uvec3 p=gl_GlobalInvocationID;if(p.x>=Width||p.y>=Height)return;
    NativeLayerPixel color=nativeData.pixels[(cmd.plane*Height+p.y)*Width+p.x];
    modelInput.pixels[(p.z*Height+p.y)*Width+p.x]=p.z==0u?color.topColor:color.secondColor;
}
)";
    std::string guard=k2DNativeBoundaryGuardFS;const auto version=guard.find("#version");
    guard.erase(version,guard.find('\n',version)-version+1);
    return sourceCode+"#define VULKAN_NATIVE_LAYER_BOUNDARY_LIBRARY\n"+guard+R"(
void main()
{
    uvec2 p=gl_GlobalInvocationID.xy;if(p.x>=Width*Scale||p.y>=Height*Scale)return;
    uint outputIndex=(cmd.plane*Height*Scale+p.y)*Width*Scale+p.x;
    uint index=p.y*Width*Scale+p.x,size=Width*Height*Scale*Scale;
    NativeLayerPixel native=nativeData.pixels[(cmd.plane*Height+p.y/Scale)*Width+p.x/Scale];
    vec4 coverage=unpackUnorm4x8(reconstructed.pixels[outputIndex].coverage);
    reconstructed.pixels[outputIndex].topColor=packUnorm4x8(GuardNativeLayerColor(
        unpackUnorm4x8(modelColors.pixels[index]),unpackUnorm4x8(native.topColor),coverage.r));
    reconstructed.pixels[outputIndex].secondColor=packUnorm4x8(GuardNativeLayerColor(
        unpackUnorm4x8(modelColors.pixels[size+index]),unpackUnorm4x8(native.secondColor),coverage.g));
}
)";
}

std::string NativeLayerResolve(bool raster)
{
    std::string body=k2DNativeResolveFS;const auto version=body.find("#version");
    body.erase(version,body.find('\n',version)-version+1);
    return std::string("#version 450\n#define VULKAN_NATIVE_LAYER_RESOLVE\n") +
        (raster ? "" : "#define VULKAN_NATIVE_RESOLVE_2D\n") +
        "layout(constant_id=0)const uint Scale=1u;\nlayout(constant_id=1)const uint SourcePlanes=2u;\n" +
        VulkanScanoutLayerRows+VulkanColorShader+R"(
layout(local_size_x=8,local_size_y=8)in;
struct ReconstructedLayerPixel{uint topColor,secondColor,meta,coverage;};
layout(std430,binding=0)readonly buffer Reconstructed{ReconstructedLayerPixel pixels[];} source;
layout(std430,binding=1)readonly buffer Layers{LayerRow rows[576];} scene;
layout(std430,binding=2)readonly buffer Controls{uvec4 rows[384];} controls;
layout(std430,binding=3)writeonly buffer Output{uint pixels[];} outputData;
#ifndef VULKAN_NATIVE_RESOLVE_2D
layout(binding=4)uniform usampler2D raster;
#endif
layout(std430,binding=5)readonly buffer CompletedScreen{uint pixels[];} completed;
layout(std430,binding=6)readonly buffer Foreground{uint pixels[];} foreground;
layout(push_constant)uniform Parameters{uint required,brightness,completedScreen;} cmd;
const int UpscaledTopColorTex=0,UpscaledSecondColorTex=1,UpscaledMetaTex=2,UpscaledCoverageTex=3,UpscaledExactFinalTex=4;
#define uUseExactFinalFallback ((cmd.completedScreen&1u)!=0u)
#define uUseForegroundOverlay ((cmd.completedScreen&2u)!=0u&&(scene.rows[rowIndex].enhancedMask&(1u<<30u))!=0u)
#define uDebugTintBySource ((cmd.completedScreen&4u)!=0u)
#define uNativeExactOutput false
#define uScaleFactor int(Scale)
vec4 oColor;
uint rowIndex,engineIndex;
ivec2 LayerTextureSize(int textureID,int level){return ivec2(256,192)*int(Scale);}
vec4 LayerTextureFetch(int textureID,ivec2 p,int level){
    uint index=(engineIndex*192u*Scale+uint(p.y))*256u*Scale+uint(p.x);
    if(textureID==4){
        if(uUseForegroundOverlay)return unpackUnorm4x8(foreground.pixels[index]);
        return unpackUnorm4x8(completed.pixels[((rowIndex/192u)*192u*Scale+uint(p.y))*256u*Scale+uint(p.x)]).bgra;
    }
    ReconstructedLayerPixel v=source.pixels[index];
    return unpackUnorm4x8(textureID==0?v.topColor:textureID==1?v.secondColor:textureID==2?v.meta:v.coverage);
}
vec4 FetchDirect3D(ivec2 p){
#ifdef VULKAN_NATIVE_RESOLVE_2D
    return vec4(0);
#else
    p.x+=int(controls.rows[rowIndex].z)*int(Scale);
    if(any(lessThan(p,ivec2(0)))||any(greaterThanEqual(p,textureSize(raster,0))))return vec4(0);
    uint color=texelFetch(raster,p,0).r;
    uvec4 codes=(uvec4(color)>>uvec4(0,8,16,24))&uvec4(63,63,63,31);
    return vec4((codes*255u+uvec4(31,31,31,15))/uvec4(63,63,63,31))/255.0;
#endif
}
#define textureSize LayerTextureSize
#define texelFetch LayerTextureFetch
)"+body+R"(
void main(){
    uvec3 p=gl_GlobalInvocationID;if(p.x>=256u*Scale||p.y>=192u*Scale)return;
    p.z+=(cmd.completedScreen>>3u)&1u;
    rowIndex=p.z*192u+p.y/Scale;
    uint index=(p.z*192u*Scale+p.y)*256u*Scale+p.x;
    engineIndex=p.z;
    if ((scene.rows[rowIndex].enhancedMask&2u)==0u) {
        outputData.pixels[index]=completed.pixels[index];
        return;
    }
    if(engineIndex>=SourcePlanes||(cmd.required!=0u&&(scene.rows[rowIndex].enhancedMask&cmd.required)==0u)){
        outputData.pixels[index]=0xFF000000u;return;
    }
    uint priorities=scene.rows[rowIndex].priorities,blend=scene.rows[rowIndex].blend,factors=scene.rows[rowIndex].factors;
    gRowBGPrio=ivec4((uvec4(priorities)>>uvec4(0,2,4,6))&3u);
    gRowEnable3D=(scene.rows[rowIndex].enhancedMask&1u)!=0u;
#ifdef VULKAN_NATIVE_RESOLVE_2D
    gRowEnable3D=false;
#endif
    gRowBlendCnt=int(blend);gRowBlendEffect=int((blend>>6u)&3u);
    gRowBlendCoef=ivec3((uvec3(factors)>>uvec3(0,8,16))&31u);
    ResolveNativeLayers(ivec2(p.xy));
    uint color=packUnorm4x8(clamp(oColor.bgra,0.0,1.0));
    if(cmd.brightness!=0u){uvec3 bgr=((uvec3(color)>>RGB6Shift)&255u)>>2u;
        color=brightnessBGRA(packed(bgr.bgr,RGB6Shift),controls.rows[rowIndex].y);}
    outputData.pixels[index]=color;
}
)";
}

std::string ArtworkPadding(bool background, bool coverageOnly)
{
    std::string source=background?"#version 450\n#define BACKGROUND_SOURCE\n":"#version 450\n";
    source+="layout(constant_id=0)const int ArtworkPaddingRadius=1;\n";
    if(coverageOnly)source+="#define COVERAGE_SOURCE\n";
    source+="#define WorkSize ivec2(cmd.workWidth,cmd.workHeight)\n";
    source+=R"(
layout(local_size_x=8,local_size_y=8) in;
layout(std430,binding=0) readonly buffer Source {uint pixels[];} source;
layout(std430,binding=1) writeonly buffer Prepared {uint pixels[];} prepared;
layout(push_constant) uniform Parameters {uint base,width,height;int x,y;uint clamp,workWidth,workHeight,backdrop;} cmd;
vec4 FetchPaddingSource(ivec2 p)
{
#ifdef BACKGROUND_SOURCE
    p-=ivec2(8);
    if(cmd.clamp==0u)p=((p%ivec2(cmd.width,cmd.height))+ivec2(cmd.width,cmd.height))%ivec2(cmd.width,cmd.height);
#endif
    bool outside=any(lessThan(p,ivec2(0))) || any(greaterThanEqual(p,ivec2(cmd.width,cmd.height)));
    uint color=outside?0u:source.pixels[cmd.base+uint(p.y)*cmd.width+uint(p.x)];
    uvec3 value=(uvec3(color)>>uvec3(0,8,16))&255u;
    vec4 sampleColor=vec4(vec3((value&63u)*4u+(value>>6u))/255.0,(color>>24u)!=0u?1.0:0.0);
#ifdef BACKGROUND_SOURCE
    // Same source operation as GL's FetchLayerTexelForReconstruction:
    // complete holes before filtering, with domain coverage kept separately.
    if(cmd.backdrop!=0xFFFFFFFFu)return sampleColor.a>0.0?vec4(sampleColor.rgb,1.0):
        vec4(vec3((uvec3(cmd.backdrop)>>uvec3(0,8,16))&63u)/63.0,1.0);
#endif
    return sampleColor;
}
// SHARED_TRANSPARENT_RGB_PADDING
void main()
{
    ivec2 p=ivec2(gl_GlobalInvocationID.xy);
    if(any(greaterThanEqual(p,WorkSize)))return;
#ifdef BACKGROUND_SOURCE
    ivec2 extent=ivec2(cmd.width,cmd.height)+16;
    ivec2 logical=clamp(p+ivec2(cmd.x,cmd.y)+8,ivec2(0),extent-1);
#ifdef COVERAGE_SOURCE
    vec4 color=vec4(FetchPaddingSource(logical).a);
#else
    vec4 color=PadTransparentRGB(logical,extent,ArtworkPaddingRadius);
#endif
#else
#ifdef COVERAGE_SOURCE
    vec4 color=vec4(FetchPaddingSource(p).a);
#else
    vec4 color=PadTransparentRGB(p,ivec2(cmd.width,cmd.height),ArtworkPaddingRadius);
#endif
#endif
    prepared.pixels[p.y*WorkSize.x+p.x]=packUnorm4x8(color);
}
)";
    return WithTransparentRGBPadding(source);
}

std::string ArtworkMask(bool direct, bool bilinear)
{
    std::string source="#version 450\nlayout(constant_id=0)const uint Scale=1u;layout(constant_id=1)const uint Border=0u;\n";
    if(direct)source+=std::string("#define DIRECT_COVERAGE\n#define VULKAN_SOURCE_RECONSTRUCTION\nconst bool uBilinear=")+(bilinear?"true":"false")+";\n";
    source+=R"(
layout(local_size_x=8,local_size_y=8)in;
layout(std430,binding=0)readonly buffer Mask{uint pixels[];} mask;
layout(std430,binding=1)buffer Output{uint pixels[];} outputData;
layout(push_constant)uniform Parameters{uint base,width,height,sourceBase,sourceWidth,sourceHeight,clampSource;}cmd;
#ifdef DIRECT_COVERAGE
#define SOURCE_SIZE (ivec2(cmd.width,cmd.height)+ivec2(2u*Border))
#define uOutputSize vec2(SOURCE_SIZE*int(Scale))
float NativeMask(ivec2 p){
    p-=ivec2(Border);
    ivec2 extent=ivec2(cmd.sourceWidth,cmd.sourceHeight);
    if(Border!=0u&&cmd.clampSource==0u)p=((p%extent)+extent)%extent;
    if(any(lessThan(p,ivec2(0)))||any(greaterThanEqual(p,extent)))return 0.0;
    return (mask.pixels[cmd.sourceBase+uint(p.y)*cmd.sourceWidth+uint(p.x)]>>24u)!=0u?1.0:0.0;
}
#define SOURCE_ALPHA(p) NativeMask(p)
// SHARED_RECONSTRUCTION_ALPHA
#endif
void main(){
    uvec2 p=gl_GlobalInvocationID.xy;if(any(greaterThanEqual(p,uvec2(cmd.width,cmd.height)*Scale)))return;
    uvec2 src=p+Border*Scale;
#ifdef DIRECT_COVERAGE
    float coverage=ReconstructAlpha(vec2(src)+0.5);
    coverage=unpackHalf2x16(FragmentHalf(coverage)).x;
    uint alpha=packUnorm4x8(vec4(coverage))&0xFF000000u;
#else
    uint stride=(cmd.width+2u*Border)*Scale;
    uint alpha=mask.pixels[src.y*stride+src.x]&0xFF000000u;
#endif
    uint dst=cmd.base+p.y*cmd.width*Scale+p.x;
    outputData.pixels[dst]=(outputData.pixels[dst]&0x00FFFFFFu)|alpha;
}
)";
    if(direct){
        std::string body=k2DReconstructionAlphaFS;const auto v=body.find("#version");body.erase(v,body.find('\n',v)-v+1);
        const std::string marker="// SHARED_RECONSTRUCTION_ALPHA";
        source.replace(source.find(marker),marker.size(),VulkanHalfStoreFunctions()+body);
    }
    return source;
}

std::string BGFullMapCopy(bool contour)
{
    std::string source="#version 450\nlayout(constant_id=0)const uint Scale=1u;\n";
    if(contour)source+="#define BG_SOURCE_MASK\n";
    source+=R"(
layout(local_size_x=8,local_size_y=8)in;
layout(std430,binding=0)readonly buffer Source{uint pixels[];} rgb;
layout(std430,binding=1)writeonly buffer Output{uint pixels[];} outputData;
layout(push_constant)uniform Parameters{uint base,width,height,backdrop;}cmd;
#define SourceSize (ivec2(cmd.width,cmd.height)+16)
#ifdef BG_SOURCE_MASK
layout(std430,binding=2)readonly buffer Mask{uint pixels[];} mask;
#define VULKAN_SOURCE_RECONSTRUCTION
#define SOURCE_SIZE SourceSize
#define uOutputSize vec2(SourceSize*int(Scale))
const vec2 uSourceShift=vec2(0);
const bool uUseCoverageSource=false,uTransparentSourceAware=false,uResolvePremultipliedRGB=false,uBilinearAlpha=false;
const bool uBoundedCoverageAlpha=true;
#define COVERAGE_ALPHA(p) 1.0
vec4 SourceTexel(ivec2 p){return vec4(unpackUnorm4x8(mask.pixels[p.y*SourceSize.x+p.x]).a);}
// SHARED_BG_MASK
#endif
void main(){
    uvec2 p=gl_GlobalInvocationID.xy;if(any(greaterThanEqual(p,uvec2(cmd.width,cmd.height)*Scale)))return;
    uvec2 src=p+8u*Scale;uint color=rgb.pixels[src.y*uint(SourceSize.x)*Scale+src.x];
#ifdef BG_SOURCE_MASK
    if(cmd.backdrop==0xFFFFFFFFu){
    float alpha=FilterSpline36(vec2(src)+0.5).a;
    alpha=unpackHalf2x16(packHalf2x16(vec2(alpha,0))).x;
    color=(color&0x00FFFFFFu)|(packUnorm4x8(vec4(0,0,0,alpha))&0xFF000000u);
    }
#endif
    if(cmd.backdrop!=0xFFFFFFFFu)color|=0xFF000000u;
    outputData.pixels[cmd.base+p.y*cmd.width*Scale+p.x]=color;
}
)";
    if(contour){std::string mask=k2DSpline36FS;const auto v=mask.find("#version");mask.erase(v,mask.find('\n',v)-v+1);const std::string marker="// SHARED_BG_MASK";source.replace(source.find(marker),marker.size(),mask);}
    return source;
}

std::string CaptureFilterBody(bool xbrz)
{
    std::string body = xbrz ? k2DXBRZ_FreescaleFS : k2DSpline36FS;
    body.erase(body.find("#version 140"), sizeof("#version 140") - 1);
    return body;
}
}
