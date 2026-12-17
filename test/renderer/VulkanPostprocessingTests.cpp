// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanLayerProbe.h"
#include "VulkanScanoutBatch.h"
#include "BufferUploadCache.h"
#include "VulkanRasterFixture.h"
#include "VulkanFinalUpscale.h"
#include "LCDRouteShadow.h"
#include "VulkanArtworkReadback.h"
#include "PixelCenterSampling.h"
#include <cstdio>
#include <memory>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
#include <QFile>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#endif
using namespace melonDS;
#include "CaptureBGGLReference.h"
#include "CaptureOBJGLReference.h"
using TestScenes::Pixels;
int RunVulkanPostprocessingNativeTests();
namespace
{
bool Check(bool ok,const char* why){if(!ok)std::fprintf(stderr,"Postprocessing: %s\n",why);return ok;}
bool UploadCacheTransactions()
{
    BufferUploadCache cache;cache.Configure(64,2);
    std::array<u32,8> a{1,2,3,4,5,6,7,8},b=a;
    cache.Begin();
    if(!Check(cache.Update(0,0,16,a.data()),"cold upload omitted"))return false;
    cache.Commit();cache.Begin();
    if(!Check(!cache.Update(0,0,16,a.data()),"identical upload not retained"))return false;
    b[1]=99;
    if(!Check(cache.Update(0,0,16,b.data()),"changed metadata/pixel omitted"))return false;
    // Discarding this recording must not publish b's bytes to future readers.
    cache.Begin();
    if(!Check(cache.Update(0,0,16,b.data()),"abandoned command published input shadow"))return false;
    cache.Commit();cache.Begin();
    if(!Check(cache.Update(1,32,8,a.data()),"second destination aliases first cache entry"))return false;
    cache.Commit();cache.Begin();
    if(!Check(cache.Update(1,32,16,a.data()),"larger OBJ prefix reused undefined trailing bytes"))return false;
    cache.Commit();cache.Invalidate();cache.Begin();
    if(!Check(cache.Update(0,0,16,b.data()),"reset failed to invalidate retained bytes"))return false;
    cache.Commit();
    const auto old=cache.GetStats();
    u32 lastSnapshot=b[0],deviceValue=b[0];
    for(u32 frame=0;frame<80;++frame)
    {
        const auto before=cache.GetStats().SnapshotBytes;
        a[0]=100+frame;cache.Begin();
        if(!Check(cache.Update(0,0,16,a.data()),"changing input incorrectly reused"))return false;
        cache.Commit();
        deviceValue=a[0];
        if(cache.GetStats().SnapshotBytes!=before)lastSnapshot=a[0];
    }
    if(!Check(cache.GetStats().BypassedBytes>old.BypassedBytes,"changing rows never back off CPU snapshots"))return false;
    if(!Check((cache.GetStats().SnapshotBytes-old.SnapshotBytes)*5<cache.GetStats().RequestedBytes-old.RequestedBytes,
        "persistently changing rows retain excessive CPU snapshot work"))return false;
    // Return to an older snapshot while backoff is active, then become static.
    // Every bypass must upload; a stale pre-backoff shadow must never hit.
    bool retained=false;
    for(u32 frame=0;frame<80;++frame)
    {
        a[0]=lastSnapshot;cache.Begin();const bool upload=cache.Update(0,0,16,a.data());cache.Commit();
        if(!Check(upload||deviceValue==a[0],"backoff reuses bytes no longer resident on the device"))return false;
        if(upload)deviceValue=a[0];
        retained|=!upload;
    }
    if(!Check(retained,"static input never recovers from backoff"))return false;
    std::puts("Layer upload cache: exact bytes, prefix growth, recording abandonment, reset and changing/static backoff passed");
    return true;
}
u32 LateBrightness(u32 bgra,u32 control)
{
    u32 result=bgra&0xFF000000u;const u32 mode=(control>>14)&3,factor=std::min(control&31u,16u);
    for(u32 c=0;c<3;++c){u32 value=(bgra>>(c*8+2))&63;
        if(mode==1)value+=((63-value)*factor)>>4;
        if(mode==2)value-=(value*factor+15)>>4;
        result|=(value<<2)<<(c*8);}
    return result;
}

bool PhysicalFilteredRGB6Range(const Vulkan::Context& context)
{
    constexpr u32 scale=2, width=256;
    constexpr VkDeviceSize nativeBytes=2*Pixels*sizeof(u32), controlBytes=384*16;
    struct Input {
        VkDevice device;
        Vulkan::Buffer data {};
        ~Input() { Vulkan::DestroyBuffer(device,data); }
    } input {context.GetDevice()};
    if (!Vulkan::CreateHostBuffer(context,input.data,nativeBytes+controlBytes,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) return false;
    auto* native=static_cast<u32*>(input.data.Mapped);
    auto* controls=native+2*Pixels;
    std::fill_n(controls,384*4,0u);
    for (u32 y=0;y<384;++y)
    {
        for (u32 x=0;x<width;++x)
        {
            const u32 c=(x/4)*4;
            native[y*width+x]=0xff000000u|(c<<16)|((252u-c)<<8)|((c+128u)&252u);
        }
        const u32 row=y%192;
        // Neutral graphics, active master brightness and already-brightened
        // non-graphics inputs all use the shifted DS endpoint encoding.
        if (row<64) controls[y*4+1]=0x04000000u|VulkanFinalUpscale::PreserveFilteredColor;
        else if (row<128) controls[y*4+1]=0x04000000u|((y<192 ? 1u : 2u)<<14)|8u;
    }
    using Algorithm=RendererSettings::GLScaleAlgorithm;
    VulkanFinalUpscale filter(context,scale);
    if (!filter.Init(Algorithm::Spline36,{input.data.Handle,nativeBytes,controlBytes},
            VulkanFinalUpscale::LCDEncoding::ExpandShiftedRGB6)) return false;
    const VkDescriptorBufferInfo source {input.data.Handle,0,nativeBytes};
    const auto render=[&](bool physical,std::vector<u32>& result)
    {
        void* screens[2];
        if (!filter.RenderGPU(0,source,true,VK_NULL_HANDLE,physical) ||
            !filter.GetFramebuffers(0,&screens[0],&screens[1])) return false;
        const auto* data=static_cast<const u32*>(screens[0]);
        result.assign(data,data+2*Pixels*scale*scale);
        return true;
    };
    std::vector<u32> intermediate,physical,intermediateAgain;
    if (!render(false,intermediate) || !render(true,physical) || !render(false,intermediateAgain)) return false;
    if (!Check(intermediate==intermediateAgain,"physical output changed later internal filter samples")) return false;
    std::bitset<64> confirmedCodes;
    bool preservedFraction=false;
    for (u32 i=0;i<physical.size();++i)
    {
        const u32 y=i/(scale*scale*width), control=controls[y*4+1];
        const bool late=(control&0x04000000u) && !(control&VulkanFinalUpscale::PreserveFilteredColor);
        const u32 encoded=late ? LateBrightness(intermediate[i],control) : intermediate[i];
        u32 wanted=encoded&0xff000000u;
        for (u32 channel=0;channel<3;++channel)
        {
            const u32 c=(encoded>>(channel*8))&255u;
            wanted|=std::min(255u,c+(c>>6u))<<(channel*8);
            if (!late && !(c&3u)) confirmedCodes.set(c>>2u);
            if (!late && c<252u && (c&3u)) preservedFraction=true;
        }
        if (!Check(physical[i]==wanted,"packed filter output must expand only after any LCD brightness")) return false;
    }
    return Check(confirmedCodes.all() && preservedFraction,
        "physical LCD fixture must exercise all 64 endpoints and interpolated precision");
}

// The endpoint shortcut fills scaled planes with these exact packed values.
bool ConstantEndpointResponse(const Vulkan::Context& context, u32 scale, RendererSettings::GLScaleAlgorithm algorithm)
{
    VulkanFinalUpscale filter(context, scale);
    const u32 colors[] = {0xff000000u, 0xfffcfcfcu};
    const std::vector<u32> black(Pixels, colors[0]), white(Pixels, colors[1]);
    void* screens[2];
    if (!filter.Init(algorithm) || !filter.Render(0, black.data(), white.data()) ||
        !filter.GetFramebuffers(0, &screens[0], &screens[1])) return false;
    for (u32 screen = 0; screen < 2; ++screen)
    {
        const auto* data = static_cast<const u32*>(screens[screen]);
        if (!std::all_of(data, data + Pixels * scale * scale, [&](u32 color) { return color == colors[screen]; }))
            return Check(false, "filtered constant endpoint differs from shortcut");
    }
    return true;
}

// Exercise both outcomes of the same indirect command stream. A miss must
// run every intermediate pass, including xBRZ edge analysis and CuNNy features.
bool ConditionalEndpoints(const Vulkan::Context& context, u32 scale, RendererSettings::GLScaleAlgorithm algorithm)
{
    constexpr VkDeviceSize nativeBytes = Pixels * sizeof(u32);
    const u32 scaledPixels = Pixels * scale * scale;
    const VkDeviceSize scaledBytes = scaledPixels * sizeof(u32);
    struct Buffers {
        VkDevice Device;
        Vulkan::Buffer Input {}, Output {};
        ~Buffers() { Vulkan::DestroyBuffer(Device, Output); Vulkan::DestroyBuffer(Device, Input); }
    } buffers {context.GetDevice()};
    if (!Vulkan::CreateHostBuffer(context, buffers.Input, 4 * nativeBytes + 384 * 16,
                                  VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT) ||
        !Vulkan::CreateDeviceBuffer(context, buffers.Output, 4 * scaledBytes,
                                    VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return false;
    VulkanFinalUpscale filter(context, scale);
    std::memset(static_cast<u8*>(buffers.Input.Mapped) + 4 * nativeBytes, 0, 384 * 16);
    if (!filter.Init(algorithm, {buffers.Input.Handle, 4 * nativeBytes, 384 * 16}) ||
        !Check(filter.SelectEndpointChecks(3) == 3, "expected endpoint checks on both LCDs")) return false;
    struct Pair {
        VulkanFinalUpscale& Filter;
        VkBuffer Input, Output;
        u32 Screen;
        VkDeviceSize Native, Scaled;
        void RecordUploads(VkCommandBuffer cmd) {
            Filter.RecordEndpoints(cmd, Screen, {Input, 0, 2 * Native}, {Input, 2 * Native, 2 * Native},
                {Output, 0, 2 * Scaled}, {Output, 2 * Scaled, 2 * Scaled}, {Input, 4 * Native, sizeof(u32)});
            const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 1, &ready, 0, nullptr, 0, nullptr);
        }
        VkDescriptorBufferInfo GetReconstructedInfo() const { return {Output, 0, 4 * Scaled}; }
    } pair {filter, buffers.Input.Handle, buffers.Output.Handle, 0, nativeBytes, scaledBytes};
    auto* pixels = static_cast<u32*>(buffers.Input.Mapped);
    std::fill_n(pixels, 4 * Pixels, 0xff3c8ca0u);
    for (bool solid : {true, false, true})
    {
        pair.Screen ^= 1;
        auto* black = pixels + pair.Screen * Pixels;
        auto* white = black + 2 * Pixels;
        for (u32 i = 0; i < Pixels; ++i)
        {
            const u32 pattern = (i * 2654435761u) & 0x00fcfcfcu;
            black[i] = solid ? 0xff000000u : 0xff000000u | pattern;
            white[i] = solid ? 0xfffcfcfcu : 0xfffcfcfcu ^ pattern;
        }
        pixels[4 * Pixels] = solid ? 0 : 2;
        // Reconstruct the reference in the same workspace, then overwrite it
        // with unrelated pixels. A skipped miss must not inherit the reference.
        void *top, *bottom;
        if (!filter.Render(0, black, white) || !filter.GetFramebuffers(0, &top, &bottom)) return false;
        const auto* reference = static_cast<const u32*>(top);
        std::vector<u32> expected(reference, reference + 2 * scaledPixels);
        const auto* other = pixels + (pair.Screen ^ 1u) * Pixels;
        if (!filter.Render(0, other, other)) return false;
        if (solid)
        {
            // The separately tested native producer supplies the flag. Poison its
            // staged input after taking the reference to prove a hit ignores it.
            std::fill_n(black, Pixels, 0xff243c60u);
            std::fill_n(white, Pixels, 0xff906c48u);
        }
        std::vector<u32> actual;
        if (!ReadReconstructedArtwork(context, pair, 0, 4 * scaledPixels, actual)) return false;
        for (u32 plane = 0; plane < 2; ++plane)
        {
            const u32 offset = (plane * 2 + pair.Screen) * scaledPixels;
            if (!std::equal(actual.begin() + offset, actual.begin() + offset + scaledPixels,
                            expected.begin() + plane * scaledPixels))
                return Check(false, "conditional endpoint image differs from full reconstruction");
        }
        if (!Check(filter.SelectEndpointChecks(1u << pair.Screen) == (solid ? 1u << pair.Screen : 0u),
                   "endpoint retry delay must follow the current LCD result")) return false;
    }
    return true;
}

bool SelectedFallbackRows(const Vulkan::Context& context, u32 scale, RendererSettings::GLScaleAlgorithm algorithm)
{
    VulkanFinalUpscale filter(context, scale);
    if (!filter.Init(algorithm)) return false;

    // Seed both the work planes and the resolve target with a different frame.
    // Missing dependencies must not accidentally read a valid full-filter result.
    Vulkan::Buffer input {};
    struct InputOwner {
        VkDevice Device;
        Vulkan::Buffer& Input;
        ~InputOwner() { Vulkan::DestroyBuffer(Device, Input); }
    } owner {context.GetDevice(), input};
    if (!Vulkan::CreateHostBuffer(context, input, 2 * Pixels * sizeof(u32), VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) return false;
    auto* native = static_cast<u32*>(input.Mapped);
    u32 seed = 35;
    for (u32 i = 0; i < 2 * Pixels; ++i)
    {
        seed = seed * 1664525u + 1013904223u;
        native[i] = 0xff000000u | (seed & 0x00fcfcfcu);
    }
    void *top, *bottom;
    if (!filter.Render(0, native, native + Pixels) || !filter.GetFramebuffers(0, &top, &bottom)) return false;
    const u32 lcdSize = Pixels * scale * scale;
    const std::vector<u32> expected(static_cast<u32*>(top), static_cast<u32*>(top) + 2 * lcdSize);
    const u32 poison = 0xff000000u;
    std::vector<u32> black(Pixels, poison);
    struct Partial {
        VulkanFinalUpscale& Filter;
        VkDescriptorBufferInfo Input, Output {};
        u32 Screen;
        std::bitset<192> Rows;
        void RecordUploads(VkCommandBuffer cmd) { Output = Filter.RecordFallbackRows(cmd, Input, Screen, Rows); }
        VkDescriptorBufferInfo GetReconstructedInfo() const { return Output; }
    };
    for (u32 screen = 0; screen < 2; ++screen)
    {
        if (!filter.Render(1, black.data(), black.data())) return false;
        Partial partial {filter, {input.Handle, 0, input.Size}, {}, screen, {}};
        if (filter.SupportsFallbackRows())
            for (u32 y : {0u, 7u, 63u, 64u, 97u, 190u, 191u}) partial.Rows.set(y);
        else
            partial.Rows.set();
        std::vector<u32> actual;
        if (!ReadReconstructedArtwork(context, partial, 0, 2 * lcdSize, actual)) return false;
        for (u32 i = 0; i < lcdSize; ++i)
        {
            const u32 y = i / (256 * scale) / scale;
            if (partial.Rows[y] && actual[screen * lcdSize + i] != expected[screen * lcdSize + i])
            {
                std::fprintf(stderr,"fallback filter=%u scale=%u screen=%u i=%u expected=%08x actual=%08x\n",
                    unsigned(algorithm),scale,screen,i,expected[screen*lcdSize+i],actual[screen*lcdSize+i]);
                return Check(false, "sparse fallback differs from full reconstruction at a selected row");
            }
            if (filter.SupportsFallbackRows() && actual[(screen ^ 1u) * lcdSize + i] != poison)
                return Check(false, "sparse fallback overwrote the other LCD");
        }
    }
    return true;
}

// Compare the live screen with the ordinary two-screen filter and the retained
// screen with unrelated, already presented pixels. Exercise both physical routes.
bool RetainedPhysicalLCD(const Vulkan::Context& context, RendererSettings::GLScaleAlgorithm algorithm, u32 scale)
{
    const VkDeviceSize native = Pixels * sizeof(u32), scaled = native * scale * scale;
    const VkDeviceSize controlsOffset = 2 * native, retainedOffset = controlsOffset + 384 * 16;
    struct Input {
        VkDevice device;
        Vulkan::Buffer data {};
        ~Input() { Vulkan::DestroyBuffer(device, data); }
    } input {context.GetDevice()};
    if (!Vulkan::CreateHostBuffer(context, input.data, retainedOffset + scaled,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) return false;
    auto* packed = static_cast<u32*>(input.data.Mapped);
    for (u32 i = 0; i < 2 * Pixels; ++i) packed[i] = 0xff000000u | ((i * 1234567u) & 0x00fcfcfcu);
    auto* controls = packed + controlsOffset / 4;
    std::fill_n(controls, 384 * 4, 0u);
    for (u32 y = 0; y < 384; ++y)
        controls[y * 4 + 1] = 0x04000000u | ((y < 192 ? 1u : 2u) << 14) | (y % 17);
    auto* retained = packed + retainedOffset / 4;
    for (u32 i = 0; i < scaled / 4; ++i) retained[i] = 0xf0000000u | i;
    const VkDescriptorBufferInfo source {input.data.Handle, 0, 2 * native};
    const VkDescriptorBufferInfo previous {input.data.Handle, retainedOffset, scaled};
    VulkanFinalUpscale filter(context, scale);
    if (!filter.Init(algorithm, {input.data.Handle, controlsOffset, 384 * 16})) return false;
    for (bool brightness : {false, true})
    {
        void* screens[2];
        if (!filter.RenderGPU(0, source, true, VK_NULL_HANDLE, brightness) ||
            !filter.GetFramebuffers(0, &screens[0], &screens[1])) return false;
        const auto* begin = static_cast<const u32*>(screens[0]);
        std::vector<u32> reference(begin, begin + 2 * scaled / 4);
        for (u32 keep : {0u, 1u})
        {
            LCDRouteShadow shadow;
            LCDRouteShadow::Scope observe(shadow);
            if (!filter.RenderGPU(1, source, keep == 1, VK_NULL_HANDLE, brightness, previous, keep) ||
                !filter.GetFramebuffers(1, &screens[0], &screens[1])) return false;
            for (u32 lcd = 0; lcd < 2; ++lcd)
            {
                using S = LCDRouteShadow;
                bool routeOK = true;
                shadow.Visit(S::Phase::FinalFilter, lcd, [&](unsigned first, unsigned end, auto, S::Selected route)
                {
                    routeOK &= first == 0 && end == 192 &&
                        route.source == (lcd == keep ? S::Source::RetainedLCD : S::Source::FilteredLCD) &&
                        route.owner == (lcd == keep || !brightness ? S::Brightness::InSource : S::Brightness::Physical);
                });
                if (!Check(routeOK, "submitted retained/live LCD route and brightness ownership")) return false;
                const u32* want = lcd == keep ? retained : reference.data() + lcd * scaled / 4;
                if (!Check(std::equal(want, want + scaled / 4, static_cast<const u32*>(screens[lcd])),
                           "retained physical LCD or live filter/brightness differs")) return false;
            }
        }
    }
    return true;
}

bool RetainedGPUFrames(const Vulkan::Context& context)
{
    VulkanFinalUpscale cpu(context,2);
    std::vector<u32> red(Pixels,0xFF0000FCu),blue(Pixels,0xFFFC0000u);
    if(!cpu.Init()||!cpu.Render(0,red.data(),blue.data())||!cpu.Render(1,blue.data(),red.data()))return false;
    void *top,*bottom;
    if(!Check(!cpu.GetGPUOutput(0).buffer&&cpu.GetGPUOutput(1).buffer==cpu.GetGPUOutput().buffer&&
       cpu.GetGPUOutput(1).buffer&&!cpu.GetGPUOutput(-1).buffer&&cpu.GetFramebuffers(0,&top,&bottom),
       "historical CPU-only slot must not advertise the latest transient GPU buffer"))return false;
    if(!Check(std::all_of(static_cast<u32*>(top),static_cast<u32*>(top)+Pixels*4,[](u32 p){return p==0xFF0000FCu;})&&
       std::all_of(static_cast<u32*>(bottom),static_cast<u32*>(bottom)+Pixels*4,[](u32 p){return p==0xFFFC0000u;}),
       "retained CPU-only framebuffer is lost when its GPU view expires"))return false;
    return true;
}
bool Case(const Vulkan::Context& context,u32 scale)
{
    TestScenes::RasterFixture raster(context);if(!raster.Init(scale))return false;
    std::vector<u32> high(256*192*scale*scale),native(Pixels*2);
    std::vector<VulkanNative3DProducts> products(Pixels);
    for(u32 y=0;y<192;++y)for(u32 x=0;x<256;++x)
    {
        u32 count=0;
        for(u32 sy=0;sy<scale;++sy)for(u32 sx=0;sx<scale;++sx)
        {const bool covered=x<64||((sx+sy)%2==0&&x<192);count+=covered;
            high[(y*scale+sy)*256*scale+x*scale+sx]=covered?0x1008203Cu:0;}
        const u32 samples=scale*scale,coverage=(count*255+samples/2)/samples,alpha=(count*132+samples/2)/samples;
        const u32 rgb=count?0x002082F3u:0;
        products[y*256+x]={rgb|(coverage<<24),0,rgb|(alpha<<24)};
    }
    if(!raster.Paint(high))return false;
    auto scene=std::make_unique<TestScenes::SceneUpload>();auto controls=std::make_unique<TestScenes::Controls>();
    for(u32 row=0;row<384;++row)
    {
        const u32 y=row%192,screen=row/192;
        auto& state=scene->Rows[row];state={};state.EnhancedMask=screen==0?1u:0u;
        state.Priorities=(y/32)%4|(((y/32+1)%4)<<2);state.Blend=63u|(63u<<8)|(((y/48)%4)<<6);
        state.Factors=7u|(9u<<8)|(8u<<16);state.Backdrop=0x000A1016;
        const u16 brightness=((y/48)<<14)|(y%17);
        const bool fade=((brightness>>14)==1||(brightness>>14)==2)&&(brightness&31);
        controls->Rows[row]={~0u,(1u<<26)|brightness|(fade?0u:VulkanFinalUpscale::PreserveFilteredColor),0,state.Backdrop};
        for(u32 x=0;x<256;++x)
        {
            auto& p=scene->PixelsData[row*256+x];p={};p.BG[0]=screen?0x01000828u:0x50000000u;
            p.BG[1]=0x02102808u;p.OBJ=x%37<13?0x800A1428u:0u;
            p.WindowPriority=(x%23?63u:62u)|(((x/32)%4)<<8);
            native[row*256+x]=TestScenes::Expected(*scene,*controls,products,x,row,true,false);
        }
    }
    VulkanFinalUpscale reference(context,scale);
    if(!reference.Init()||!reference.Render(0,native.data(),native.data()+Pixels))return false;
    void *rt,*rb;if(!reference.GetFramebuffers(0,&rt,&rb))return false;
    std::vector<u32> expected(static_cast<u32*>(rt),static_cast<u32*>(rt)+Pixels*scale*scale);
    expected.insert(expected.end(),static_cast<u32*>(rb),static_cast<u32*>(rb)+Pixels*scale*scale);
    TestScenes::ResolvedFrame frame(context);
    std::vector<u32> actualProducts;
    if(!frame.Run(*scene,*controls,raster.Raster,actualProducts)||
        !Check(std::equal(native.begin(),native.end(),actualProducts.begin()),"native scene applies brightness/filtering early"))return false;
    VulkanFinalUpscale output(context,scale);
    if(!output.Init(RendererSettings::GLScaleAlgorithm::Spline36,{frame.Timing.Handle,0,384*16})||
       !output.RenderGPU(0,{frame.Probe.Output.Handle,0,2*Pixels*4}))return false;
    void *top,*bottom;if(!output.GetFramebuffers(0,&top,&bottom))return false;
    for(u32 screen=0;screen<2;++screen)for(u32 y=0;y<192*scale;++y)for(u32 x=0;x<256*scale;++x)
    {
        const u32 index=(screen*192*scale+y)*256*scale+x;
        const u32 control = controls->Rows[screen*192+y/scale][1];
        const u32 mode = (control >> 14) & 3u;
        const bool fade = (mode == 1u || mode == 2u) && (control & 31u);
        const u32 wanted = fade ? LateBrightness(expected[index], control) : expected[index];
        const u32 actual=static_cast<u32*>(screen?bottom:top)[y*256*scale+x];
        if(!Check(actual==wanted,"native scene -> final filtering -> late brightness ordering"))
        {std::fprintf(stderr,"scale=%u screen=%u x=%u y=%u actual=%08x expected=%08x\n",scale,screen,x,y,actual,wanted);return false;}
    }
    std::printf("Postprocessing %ux: both LCDs exact, area-resolved 3D, windows/priority/materials, final Spline36, late per-row brightness, GPU output and explicit readback\n",scale);
    return true;
}

bool CapturedInput(const Vulkan::Context& context,u32 scale)
{
    TestScenes::RasterFixture raster(context);if(!raster.Init(scale))return false;
    std::vector<u32> source(Pixels*scale*scale),native(Pixels*2);
    for(u32 y=0;y<192*scale;++y)for(u32 x=0;x<256*scale;++x)
        source[y*256*scale+x]=0x1F000000u|((x*7+y)&63)|(((y*11+x)&63)<<8)|(((x*3+y*5)&63)<<16);
    if(!raster.Paint(source))return false;
    TestScenes::ScanoutBatch batch(context,scale);
    if(!batch.Init()||!batch.Seed(0,raster.Raster.View))return false;
    auto& frame=batch.Frame();
#ifdef OGLRENDERER_ENABLED
    for(u32 screen=0;screen<2;++screen)for(u32 start:{0u,64u,128u,184u})
    {
        std::vector<u32> gl;
        if(!CaptureBGMosaicGLReference(1,source,0,screen?256*256:0,start*256,true,gl,
            {screen?-256:256,0,0,256},false,scale))return false;
        for(u32 y=0;y<8;++y)for(u32 x=0;x<256;++x)
        {
            const u32 sx=(screen?255-x:x)*scale+scale/2,sy=(start+y)*scale+scale/2;
            if(!Check((gl[y*256+x]&0x003F3F3Fu)==(source[sy*256*scale+sx]&0x003F3F3Fu),
                "native-center capture oracle differs from production GL fetch"))return false;
        }
    }
#endif
    for(u32 screen=0;screen<2;++screen)for(u32 y=0;y<192;++y)
    {
        auto& e=frame.Rows[y].Engines[screen];
        e.Display=0x10400;e.Layers=4;
        std::fill_n(e.BGMap,8,1);
        e.BG[2]={VulkanScanoutLayout::DirectBitmap,256|(256<<16),0,0,0,~0u,screen?256*256:0,
            s32(y*256),screen?-256:256,0,0,256};
        for(u32 x=0;x<256;++x)
        {
            const u32 sx=(screen?255-x:x)*scale+scale/2,sy=y*scale+scale/2;
            const u32 color=source[sy*256*scale+sx];
            native[(screen*192+y)*256+x]=((color<<18)&0xFC0000)|((color<<2)&0xFC00)|((color>>14)&0xFC)|0xFF000000u;
        }
    }
    // The retained product stores all phases. Sample the centre on the
    // native grid before applying the screen scaler.
    VulkanFinalUpscale reference(context,scale),actual(context,scale);
    if(!reference.Init()||!actual.Init())return false;
    void *rt,*rb,*top,*bottom;
    const auto compare=[&](u32 slot){
        if(!batch.Draw())return false;
        std::vector<u32> input(Pixels*2),lcd;
        for(u32 screen=0;screen<2;++screen){
            if(!batch.LCD(screen,lcd))return false;
            for(u32 y=0;y<192;++y)for(u32 x=0;x<256;++x)
                input[screen*Pixels+y*256+x]=lcd[(y*scale+scale/2)*256*scale+x*scale+(screen&&slot==0?scale-1-scale/2:scale/2)]&0xfffcfcfcu;
        }
        return reference.Render(slot,native.data(),native.data()+Pixels)&&reference.GetFramebuffers(slot,&rt,&rb)&&
            actual.Render(slot,input.data(),input.data()+Pixels)&&actual.GetFramebuffers(slot,&top,&bottom);
    };
    if(!compare(0))return false;
    for(u32 screen=0;screen<2;++screen)for(u32 p=0;p<Pixels*scale*scale;++p)
    {
        const u32 wanted=static_cast<u32*>(screen?rb:rt)[p];
        if(!Check(static_cast<u32*>(screen?bottom:top)[p]==wanted,"postprocessing uses guest capture instead of the retained capture's native-center samples"))return false;
    }

    std::printf("Postprocessing captured input %ux: native-center samples, reflected BG, final filter and both LCDs exact\n",scale);
    for(u32 screen=0;screen<2;++screen)
    {
        const s16 matrix[4]{s16(screen?-256:256),s16(screen?0:32),s16(screen?0:-32),256};
        const s32 left=screen?32:8,top=16;
        std::vector<u32> gl;
#ifdef OGLRENDERER_ENABLED
        if(!CaptureOBJGLReference(1,source,matrix,false,gl,scale,left,top))return false;
#endif
        for(u32 y=0;y<192;++y)
        {
            auto& e=frame.Rows[y].Engines[screen];
            e.Layers=16;e.Display=0x11000;e.Palette[0]=4|(16<<5)|(8<<10);
            e.OBJCount=y>=u32(top)&&y<u32(top+8)?8:0;
            e.OBJBase=(screen*192+y)*8;
            std::fill_n(e.OBJMap,8,1);
            // Express the native centre as a constant per-pixel phase,
            // independent of the enhanced output grid.
            const s32 dx=matrix[0],dy=matrix[2],hx=matrix[1],hy=matrix[3];
            const s32 tx=1024-4*dx+(s32(y)-top-4)*hx;
            const s32 ty=1024-4*dy+(s32(y)-top-4)*hy;
            for(int k=0;k<8;++k)
                frame.Objects[e.OBJBase+k]={left+k,left+k+1,tx+k*dx+(dx+hx)/2,ty+k*dy+(dy+hy)/2,
                    0,0,0,0,8|(8<<16),0,512,2,0,0xd0000020u,~0u,0};
            for(u32 x=0;x<256;++x)
            {
                u32 obj=0;
                if(e.OBJCount&&x>=u32(left)&&x<u32(left+8))
                {
                    const s32 sx=FloorAffineSample(AffinePixelCenterNumerator(tx-left*dx,dx,hx,x,0,0,1)*s32(scale),512);
                    const s32 sy=FloorAffineSample(AffinePixelCenterNumerator(ty-left*dy,dy,hy,x,0,0,1)*s32(scale),512);
                    if(sx>=0&&sy>=0&&sx<s32(8*scale)&&sy<s32(8*scale))obj=source[sy*256*scale+sx];
                }
#ifdef OGLRENDERER_ENABLED
                if(!Check((obj&0x003F3F3Fu)==(gl[y*256+x]&0x003F3F3Fu),"native captured OBJ phase differs from production GL sprite fetch"))return false;
#endif
                const u32 rgb=obj>>24?obj:0x00102008u;
                native[(screen*192+y)*256+x]=((rgb<<18)&0xFC0000)|((rgb<<2)&0xFC00)|((rgb>>14)&0xFC)|0xFF000000u;
            }
        }
    }
    if(!compare(1))return false;
    for(u32 screen=0;screen<2;++screen)for(u32 p=0;p<Pixels*scale*scale;++p)
    {
        const u32 actual=static_cast<u32*>(screen?bottom:top)[p];
        const u32 wanted=static_cast<u32*>(screen?rb:rt)[p];
        if(!Check(actual==wanted,"final-screen native composition ignores captured OBJ recipes or their native-center phase"))
        {std::fprintf(stderr,"scale=%u screen=%u pixel=%u actual=%08x expected=%08x\n",scale,screen,p,actual,wanted);return false;}
    }

    std::printf("Postprocessing captured OBJ %ux: both LCDs exact, GL native sprite phase, reflection, clipping and guest-color substitution\n",scale);
    return true;
}
}
int RunVulkanPostprocessingTests()
{
    if(!UploadCacheTransactions())return 1;
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="postprocessing";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    if(!PhysicalFilteredRGB6Range(context))return 1;
    using Algorithm = RendererSettings::GLScaleAlgorithm;
    for (u32 scale = 2; scale <= RendererSettings::MaxVulkanRasterScale; ++scale)
        for (auto algorithm : {Algorithm::Spline36, Algorithm::XBRZ, Algorithm::NNEDI3, Algorithm::CuNNy4x32})
            if (!ConstantEndpointResponse(context, scale, algorithm)) return 1;
    for (u32 scale : {2u, 5u})
        for (auto algorithm : {Algorithm::XBRZ, Algorithm::CuNNy4x32})
            if (!ConditionalEndpoints(context, scale, algorithm)) return 1;
    for (auto algorithm : {Algorithm::Spline36, Algorithm::XBRZ, Algorithm::NNEDI3,
                           Algorithm::CuNNy4x32, Algorithm::ArtCNN, Algorithm::ArtCNNDN})
        if (!RetainedPhysicalLCD(context, algorithm, 2) ||
            !SelectedFallbackRows(context, 2, algorithm)) return 1;
    // Exercise the final Spline36 pipeline specializations that failed Vulkan validation.
    for (u32 scale : {3u, 4u})
        if (!RetainedPhysicalLCD(context, Algorithm::Spline36, scale)) return 1;
    for (u32 scale : {3u, 4u, 5u})
        if (!SelectedFallbackRows(context, scale, Algorithm::NNEDI3)) return 1;
    if(!RetainedGPUFrames(context))return 1;
    for(u32 scale:{2u,3u,4u})if(!Case(context,scale)||!CapturedInput(context,scale))return 1;
    return RunVulkanPostprocessingNativeTests();
}
