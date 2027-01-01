// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <array>
#include <memory>
#include <vector>
#include <cstdio>
#include <vector>
#ifdef OGLRENDERER_ENABLED
#include "GPU3D_TexcacheOpenGL.h"
#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#endif
#include "GPU3D_TexcacheDecode.h"
#include "GPU3D_TextureScaleRegion.h"
#include "CuNNyShaderMath.h"
#include "VulkanCuNNyShaders.h"
#include "VulkanArtCNNShaders.h"
#include "VulkanShaderPrograms.h"
#include "VulkanTextureScaler.h"
#include "VulkanWindowShaders.h"
using namespace melonDS;
namespace {
bool Check(bool ok,const char* message){if(!ok)std::fprintf(stderr,"Texture models: %s\n",message);return ok;}
#ifdef OGLRENDERER_ENABLED
class GLReference {
    QOpenGLContext Context;QOffscreenSurface Surface;
    std::unique_ptr<TexcacheOpenGLLoader> Loader;
public:
    ~GLReference(){if(Loader){Context.makeCurrent(&Surface);Loader.reset();}}
    bool Init(){
        QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);
        Context.setFormat(format);if(!Context.create())return false;
        Surface.setFormat(Context.format());Surface.create();if(!Context.makeCurrent(&Surface))return false;
        if(!gladLoadGLLoader([](const char* name)->void*{return reinterpret_cast<void*>(QOpenGLContext::currentContext()->getProcAddress(name));}))return false;
        Loader=std::make_unique<TexcacheOpenGLLoader>(true);Loader->SetAlpha(RendererSettings::TextureAlpha::Bilinear);return true;
    }
    bool Scale(RendererSettings::GLScaleAlgorithm model,u32 width,u32 height,u32 scale,const std::vector<u32>& source,bool binary,std::vector<u32>& packed,std::vector<u32>& rgba,RendererSettings::TextureAlpha alphaMode){
        if(!Context.makeCurrent(&Surface))return false;Loader->SetScalingAlgorithm(model);Loader->SetAlpha(alphaMode);
        if(!Loader->ProcessTextureGPUScale(width,height,scale,source.data(),rgba))return false;
        const GLuint texture=Loader->GenerateTexture(width*scale,height*scale,1,scale);
        const bool ok=Loader->ProcessTextureGPUScaleToCacheLayer(width,height,scale,source.data(),outputFmt_RGB6A5,
            RGB6RepackPolicy::NativeRGB5Expansion,binary,texture,0);
        GLuint fb=0;glGenFramebuffers(1,&fb);glBindFramebuffer(GL_READ_FRAMEBUFFER,fb);
        glFramebufferTextureLayer(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,texture,0,0);glReadBuffer(GL_COLOR_ATTACHMENT0);
        packed.resize(width*height*scale*scale);glReadPixels(0,0,width*scale,height*scale,GL_RGBA_INTEGER,GL_UNSIGNED_BYTE,packed.data());
        const bool valid=ok&&glGetError()==GL_NO_ERROR;glBindFramebuffer(GL_READ_FRAMEBUFFER,0);glDeleteFramebuffers(1,&fb);Loader->DeleteTexture(texture);return valid;
    }
};
#endif
// Compare each backend with its own uncropped product. A one-byte change in
// the final interpolation can cross an RGB555 quantization threshold.
struct TextureProduct
{
    std::vector<u32> packed, rgba;
};

bool ReadRowBandProduct(const Vulkan::Context& context, VulkanTextureScaler& scaler, VkCommandBuffer command,
                        RendererSettings::GLScaleAlgorithm model, u32 width, u32 height, u32 scale,
                        const std::vector<u32>& input, TextureProduct& product)
{
    if (!scaler.Prepare(width, height, scale, input.data(), true, model,
                        RendererSettings::TextureAlpha::Bilinear, TextureScalerOutput::Both)) return false;
    const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (vkResetCommandBuffer(command, 0) != VK_SUCCESS || vkBeginCommandBuffer(command, &begin) != VK_SUCCESS)
        return false;
    scaler.Record(command);
    const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &command};
    if (vkEndCommandBuffer(command) != VK_SUCCESS || vkQueueSubmit(context.GetQueue(), 1, &submit, VK_NULL_HANDLE) != VK_SUCCESS ||
        vkQueueWaitIdle(context.GetQueue()) != VK_SUCCESS) return false;

    Vulkan::Buffer host;
    if (!Vulkan::CreateHostBuffer(context, host, scaler.GetOutput().Size, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return false;
    const bool ok = Vulkan::ReadbackBuffer(context, scaler.GetOutput(), host);
    if (ok)
    {
        const size_t count = size_t(width) * height * scale * scale;
        const auto* pixels = static_cast<const u32*>(host.Mapped);
        product.packed.assign(pixels, pixels + count);
        const auto* rgba = pixels + scaler.GetRGBAOffset();
        product.rgba.assign(rgba, rgba + count);
    }
    Vulkan::DestroyBuffer(context.GetDevice(), host);
    return ok;
}

bool CheckRowBand(const TextureProduct& sheet, const TextureProduct& band, u32 width, u32 scale,
                  u32 start, u32 first, u32 end, const char* backend, RendererSettings::GLScaleAlgorithm model)
{
    const size_t stride = size_t(width) * scale * scale;
    const bool exact = (scale & (scale - 1)) == 0;
    u32 changed = 0, maxByte = 0;
    for (size_t i = first * stride; i < end * stride; ++i)
    {
        const size_t j = i - start * stride;
        changed += sheet.packed[i] != band.packed[j];
        for (unsigned shift : {0u, 8u, 16u, 24u})
        {
            const auto channel = [shift](u32 color) { return int((color >> shift) & 255); };
            const int a = channel(sheet.rgba[i]), b = channel(band.rgba[j]);
            const int packedA = channel(sheet.packed[i]), packedB = channel(band.packed[j]);
            const unsigned delta = std::abs(a - b);
            maxByte = std::max(maxByte, delta);
            if (shift == 24 ? (a != 255 || b != 255 || packedA != 31 || packedB != 31) :
                (delta > (exact ? 0u : 1u) || packedA != TextureRepackTables().NativeRGB[a] ||
                 packedB != TextureRepackTables().NativeRGB[b]))
            {
                std::fprintf(stderr, "%s model %u scale %u pixel %zu channel %u: bytes %d/%d packed %d/%d\n",
                             backend, u32(model), scale, i, shift / 8, a, b, packedA, packedB);
                return false;
            }
        }
    }
    std::printf("row band %s model %u scale %u: %u/%zu packed pixels differ, max RGBA8 delta %u\n",
                backend, u32(model), scale, changed, (end - first) * stride, maxByte);
    return true;
}

bool CheckAllRowBands(const Vulkan::Context& context, VkCommandBuffer command)
{
    constexpr u32 width = 16, height = 128, first = 81, end = 105;
    constexpr u32 param = (7u << 26) | (4u << 23) | (1u << 20) | (1u << 17);
    const u32 view = TextureRowBandParam(param, first * 16, end * 16 - 1);
    const u32 start = (view & 0xffff) * 4 / width, rows = TextureHeight(view);
    if (!Check(start == 64 && rows == 64, "expected an aligned half-sheet view")) return false;
    std::vector<u32> input(width * height);
    u32 random = 0xdef916b3;
    for (auto& pixel : input)
    {
        random ^= random << 13; random ^= random >> 17; random ^= random << 5;
        const u32 rgb = random & 0xf8f8f8;
        pixel = 0xff000000 | rgb | ((rgb >> 5) & 0x070707);
    }
    const std::vector<u32> subset(input.begin() + start * width, input.begin() + (start + rows) * width);
#ifdef OGLRENDERER_ENABLED
    GLReference gl;
    if (!gl.Init()) return false;
#endif
    VulkanTextureScaler vk(context);
    for (u32 scale = 2; scale <= RendererSettings::MaxVulkanTextureScale; ++scale)
    for (const auto model : {RendererSettings::GLScaleAlgorithm::Spline36, RendererSettings::GLScaleAlgorithm::XBRZ,
                             RendererSettings::GLScaleAlgorithm::ArtCNN, RendererSettings::GLScaleAlgorithm::ArtCNNDN,
                             RendererSettings::GLScaleAlgorithm::NNEDI3, RendererSettings::GLScaleAlgorithm::CuNNy4x32})
    {
        TextureProduct full, band;
        if (!ReadRowBandProduct(context, vk, command, model, width, height, scale, input, full) ||
            !ReadRowBandProduct(context, vk, command, model, width, rows, scale, subset, band) ||
            !CheckRowBand(full, band, width, scale, start, first, end, "Vulkan", model)) return false;
#ifdef OGLRENDERER_ENABLED
        if (!gl.Scale(model, width, height, scale, input, true, full.packed, full.rgba, RendererSettings::TextureAlpha::Bilinear) ||
            !gl.Scale(model, width, rows, scale, subset, true, band.packed, band.rgba, RendererSettings::TextureAlpha::Bilinear) ||
            !CheckRowBand(full, band, width, scale, start, first, end, "OpenGL", model)) return false;
#endif
    }
    return true;
}

bool Cases(const Vulkan::Context& context,RendererSettings::TextureAlpha alphaMode,bool padTransparentRGB){
#ifdef OGLRENDERER_ENABLED
    GLReference gl;if(!Check(gl.Init(),"initialize production GL texture-loader oracle"))return false;
#endif
    VulkanTextureScaler scaler(context);VkCommandBuffer command=VK_NULL_HANDLE;
    const VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,context.GetCommandPool(),VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
    if(vkAllocateCommandBuffers(context.GetDevice(),&allocate,&command)!=VK_SUCCESS)return false;
    bool ok=true;u32 cases=0,changed=0,maximum=0;u64 pixelsChecked=0;
    std::vector models{RendererSettings::GLScaleAlgorithm::CuNNy4x32,RendererSettings::GLScaleAlgorithm::ArtCNN,
        RendererSettings::GLScaleAlgorithm::ArtCNNDN,RendererSettings::GLScaleAlgorithm::NNEDI3,RendererSettings::GLScaleAlgorithm::XBRZ};
    if(alphaMode!=RendererSettings::TextureAlpha::Bilinear)models.push_back(RendererSettings::GLScaleAlgorithm::Spline36);
    for(auto model:models){
        if(!ok)break;
        for(u32 scale:{2u,3u,4u,5u,8u})for(auto shape:{std::array<u32,2>{8,8},{16,8},{8,32},{16,16},{8,8}})for(u32 alpha:{0u,1u,2u}){
            if(scale>4 && (model!=RendererSettings::GLScaleAlgorithm::Spline36 || shape[0]!=16 || shape[1]!=8 || alpha!=1))continue;
            if(!ok)break;const u32 width=shape[0],height=shape[1];std::vector<u32> source(width*height);
            for(u32 p=0;p<source.size();++p){const u32 a=alpha==0?255:alpha==1?(p%5?255:0):(p*37)&255;
                source[p]=(p*73&255)|((p*179&255)<<8)|((p*43&255)<<16)|(a<<24);}
            const bool binary=alpha!=2;if(alpha==1&&padTransparentRGB)PadTransparentTextureRGBFast(width,height,source.data());
            if(!scaler.Prepare(width,height,scale,source.data(),binary,model,alphaMode)){ok=false;break;}
            // A rejected request must not retire the last prepared GPU product.
            const auto product=scaler.GetOutput().Handle;
            if(!Check(!scaler.Prepare(1025,height,scale,source.data(),binary,model,alphaMode)&&
                scaler.GetOutput().Handle==product,"rejected source extent replaces the working model")){ok=false;break;}
            vkResetCommandBuffer(command,0);const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
            if(vkBeginCommandBuffer(command,&begin)!=VK_SUCCESS){ok=false;break;}scaler.Record(command);
            const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&command};
            if(vkEndCommandBuffer(command)!=VK_SUCCESS||vkQueueSubmit(context.GetQueue(),1,&submit,VK_NULL_HANDLE)!=VK_SUCCESS||vkQueueWaitIdle(context.GetQueue())!=VK_SUCCESS){ok=false;break;}
            Vulkan::Buffer host;if(!Vulkan::CreateHostBuffer(context,host,scaler.GetOutput().Size,VK_BUFFER_USAGE_TRANSFER_DST_BIT)||!Vulkan::ReadbackBuffer(context,scaler.GetOutput(),host)){ok=false;break;}
            const auto* actual=static_cast<const u32*>(host.Mapped);const u32 count=width*height*scale*scale;
            for(u32 p=0;p<count;++p)if(!Check(!(actual[p]&0xE0C0C0C0u)&&(!binary||(actual[p]>>24)==0||(actual[p]>>24)==31),"cache contains invalid RGB6/A5 or fractional cutout alpha")){ok=false;break;}
#ifdef OGLRENDERER_ENABLED
            std::vector<u32> expected,rgba;if(ok)ok=gl.Scale(model,width,height,scale,source,binary,expected,rgba,alphaMode);
            for(u32 p=0;ok&&p<count;++p)for(u32 channel=0;channel<4;++channel){
                const u32 shift=channel*8,a=(actual[p]>>shift)&255,b=(expected[p]>>shift)&255;if(a==b)continue;
                ++changed;maximum=std::max(maximum,u32(std::abs(s32(a)-s32(b))));
                bool explained=false;const s32 byte=(rgba[p]>>shift)&255;
                for(s32 delta:{-1,1}){const u32 nearby=std::clamp(byte+delta,0,255);const u32 q=channel==3?(binary?(nearby>=128?31:0):(nearby*31+127)/255):TextureRepackTables().NativeRGB[nearby];explained|=q==a;}
                // Keep the existing texture-source contract: a one-byte RGBA8
                // store difference may explain repack rounding; cutout support is exact.
                if(!explained||(channel==3&&binary)){
                    std::fprintf(stderr,"model=%u scale=%u size=%ux%u alpha=%u xy=%u,%u channel=%u GL=%u VK=%u intermediate=%d\n",u32(model),scale,width,height,alpha,p%(width*scale),p/(width*scale),channel,b,a,byte);
                    ok=Check(false,"production GL texture-cache mismatch beyond the established intermediate bound");break;
                }
            }
#endif
            pixelsChecked+=count;++cases;Vulkan::DestroyBuffer(context.GetDevice(),host);
        }
    }
    if (ok && alphaMode == RendererSettings::TextureAlpha::Bilinear && padTransparentRGB)
        ok = CheckAllRowBands(context, command);
    vkFreeCommandBuffers(context.GetDevice(),context.GetCommandPool(),1,&command);
    if(ok)std::printf("Texture RGB models: %u cases, %llu pixels, %u explained rounding channels, maximum packed error %u; exact cutout support\n",cases,static_cast<unsigned long long>(pixelsChecked),changed,maximum);
    return ok;
}
}
int RunVulkanTextureModelTests(int alphaMode,bool padTransparentRGB){
    // GLSL matrix constructors list columns in order. Keep the accumulator
    // outside the sum to preserve the original FP16 rounding order.
    if (!Check(CuNNyShaders::ExpandHalfProducts("r += M4(1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16) * s;") ==
               "r += V4(1,2,3,4) * s.x + V4(5,6,7,8) * s.y + V4(9,10,11,12) * s.z + V4(13,14,15,16) * s.w;",
               "CuNNy vector expansion preserves columns and component order"))
        return 1;
    // Inspect the generated programs before any driver or disk cache can hide a miss.
    for (u32 pass = 0; pass < 6; ++pass)
    {
        const auto full = VulkanCuNNyShaders::Pass(pass, 4, 1, 1, true, false, false);
        const auto half = VulkanCuNNyShaders::Pass(pass, 4, 1, 1, true, false, true);
        const auto artwork = VulkanCuNNyShaders::Pass(pass, 4, 1, 1, true, false, true, true);
        const auto screen = VulkanCuNNyShaders::Pass(pass, 4, 256, 192, false, false, true, true);
        const auto layer = VulkanCuNNyShaders::Pass(pass, 4, 256, 192, true, true, true, true);
        const bool convolution = pass >= 1 && pass <= 4;
        const auto expanded = [](const std::string& source) {
            return source.find(") * s0_0_0.x + V4(") != std::string::npos &&
                   source.find("M4(") == std::string::npos;
        };
        if (!Check(full == VulkanCuNNyShaders::Pass(pass, 4, 1, 1, true, false, false, true) &&
                   !expanded(half) && (half != artwork) == convolution && expanded(artwork) == convolution &&
                   expanded(screen) == convolution && expanded(layer) == convolution,
                   "only FP16 CuNNy Conv1..4 expand matrix products across all source types"))
            return 1;
#ifdef VULKAN_TEST_SHADER_PACK
        if (!Check(Vulkan::HasBuiltinComputeShader(full), "missing FP32 CuNNy artwork shader") ||
            !Check(!Vulkan::HasBuiltinComputeShader(half) && !Vulkan::HasBuiltinComputeShader(artwork) &&
                   !Vulkan::HasBuiltinComputeShader(screen) &&
                   !Vulkan::HasBuiltinComputeShader(layer), "optional FP16 CuNNy shaders must stay out of the pack"))
            return 1;
#endif
    }
#ifdef VULKAN_TEST_SHADER_PACK
    // Cover the screen, artwork (with either alpha policy) and RGBA8 texture
    // warmups. The optional final resize above 2x still uses the runtime cache.
    for (bool denoise : {false, true})
    for (unsigned pass = 0; pass <= 10; ++pass)
    for (unsigned scale : {2u, 4u})
    {
        const auto packed = [&](bool artwork, bool preserveAlpha, bool texture) {
            return Vulkan::HasBuiltinComputeShader(
                VulkanArtCNNShaders::Pass(pass, scale, denoise, artwork, preserveAlpha, texture));
        };
        if (!Check(packed(false, false, false) && packed(true, false, false) &&
                   packed(true, true, false) && packed(true, false, true), "missing FP32 ArtCNN warmup shader"))
            return 1;
    }
    if (!Check(Vulkan::HasBuiltinComputeShader(VulkanShaders::CaptureCrossfadeBlend()) &&
               Vulkan::HasBuiltinComputeShader(VulkanShaders::ScanoutArtworkPatch()), "missing scanout shaders"))
        return 1;
    for (int scale = 2; scale <= RendererSettings::MaxVulkanRasterScale; ++scale)
        for (bool expand : {false, true})
            if (!Check(Vulkan::HasBuiltinComputeShader(VulkanShaders::PostprocessingMasterBrightness(scale, expand)),
                       "missing postprocessing brightness shader"))
                return 1;

    const std::string vertex = Vulkan::WindowShaders::Vertex;
    const auto fragment = Vulkan::WindowShaders::Fragment();
    if (!Check(Vulkan::HasBuiltinShader(vertex, VK_SHADER_STAGE_VERTEX_BIT), "missing window vertex shader") ||
        !Check(Vulkan::HasBuiltinShader(fragment, VK_SHADER_STAGE_FRAGMENT_BIT), "missing window fragment shader") ||
        !Check(!Vulkan::HasBuiltinShader(vertex, VK_SHADER_STAGE_FRAGMENT_BIT) &&
               !Vulkan::HasBuiltinShader(fragment, VK_SHADER_STAGE_VERTEX_BIT) &&
               !Vulkan::HasBuiltinComputeShader(vertex) && !Vulkan::HasBuiltinComputeShader(fragment),
               "window shader lookup must match the requested stage"))
        return 1;
    const auto model = VulkanShaders::TextureModelAlphaRepack(false);
    const auto spline = VulkanShaders::TextureModelAlphaRepack(true);
    if (!Check(model != spline, "model and Spline36 repack must remain distinct") ||
        !Check(Vulkan::HasBuiltinComputeShader(VulkanShaders::CutsceneComposite()), "missing cutscene composite shader") ||
        !Check(Vulkan::HasBuiltinComputeShader(model), "missing model repack shader") ||
        !Check(Vulkan::HasBuiltinComputeShader(spline), "missing Spline36 repack shader") ||
        !Check(Vulkan::HasBuiltinComputeShader(VulkanShaders::TextureAlphaAwareMips()), "missing alpha-aware mip shader") ||
        !Check(Vulkan::HasBuiltinComputeShader(VulkanShaders::Native3DResolve()), "missing native 3D resolve shader"))
        return 1;
#endif
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-texture-models";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;return Cases(context,RendererSettings::GetTextureAlpha(alphaMode),padTransparentRGB)?0:1;
}
