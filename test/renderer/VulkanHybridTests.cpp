// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanHybridCompositor.h"
#include "VulkanLayerProbe.h"
#include "VulkanRasterFixture.h"
#include "VulkanScanoutProbe.h"
#include "VulkanFinalUpscale.h"
#include "NativeSceneReference.h"
#include "VulkanArtworkReadback.h"
#include "VulkanNativeLayerUpscale.h"
#include "HybridCompositeGLReference.h"
#include "NDS.h"
#include "OBJSourceLayout.h"
#include <cstdio>
#include <vector>
using namespace melonDS;
namespace {
bool Check(bool ok,const char* why){if(!ok)std::fprintf(stderr,"Hybrid: %s\n",why);return ok;}
u32 DisplayColor(u32 rgb){return ((rgb&63u)<<18)|((rgb&0x3F00u)<<2)|((rgb>>14)&252u)|0xFF000000u;}
#ifdef OGLRENDERER_ENABLED
struct ComposedInputs {
    const TestScenes::SceneUpload& Scene;
    const TestScenes::Controls& Controls;
    const std::vector<u32>& Raster;
    const std::vector<VulkanNative3DProducts>& Roles;
    const std::array<std::vector<u32>,10>& Inputs;
    const u32* Meta;
    std::vector<u32>& Result;
};
bool SharedSelector(const Vulkan::Context& context,bool conservative=true,bool legacy=false,bool nativeProducer=false,bool debugTint=true,
    bool raw=false,bool strictRaw=true,u32 scale=2,bool singleChannel=false,const ComposedInputs* composed=nullptr)
{
    constexpr u32 pixels=256*192;
    const u32 scaled=pixels*scale*scale;
    auto scene=std::make_unique<TestScenes::SceneUpload>();auto controls=std::make_unique<TestScenes::Controls>();
    std::vector<VulkanNativeLayerPixel> metadata(pixels*2);
    std::vector<VulkanNative3DProducts> roles(pixels);
    std::array<std::vector<u32>,10> inputs;
    for(u32 i=0;i<10;++i)inputs[i].resize(i==3||i==4||i==7?pixels:scaled);
    const auto rgba=[](u32 rgb,u32 a=31){u32 result=((a*255u+15u)/31u)<<24;
        for(u32 c=0;c<3;++c)result|=(((((rgb>>(c*8))&63u)*255u+31u)/63u)<<(c*8));return result;};
    for(u32 row=0;row<384;++row){
        const u32 y=row%192,mode=(y/12)%4;
        scene->Rows[row].EnhancedMask=1u|(legacy?(1u<<28):0u);
        scene->Rows[row].Priorities=(y/9)%4|((((y/7)+1)%4)<<2);
        scene->Rows[row].Blend=((y/24)%2?17u:63u)|(63u<<8)|(mode<<6);
        scene->Rows[row].Factors=(y/6)%17|(((y/5)%17)<<8)|(((y/4)%17)<<16);
        controls->Rows[row]={~0u,(1u<<26)|((y%3)<<14)|(y%17),u32(int(y%13)-6),0};
    }
    for(u32 y=0;y<192;++y)for(u32 x=0;x<256;++x){
        const u32 p=y*256+x,mask=x%3==0?16u:2u,second=x%5==0?32u:4u;
        const u32 special=x%3==0?(x/7)%4:0u,priority=(x/11)%5,p2=(x/17)%5;
        const u32 flags=(x%13==0?0u:1u)|(x%7==0?0u:2u)|(((x/5+y/7)%5)<<2);
        inputs[3][p]=mask|(second<<8)|((special|(priority<<2)|(p2<<5))<<16)|(flags<<24);
        inputs[4][p]=rgba(0x00210B17u,(x/3)%32);
        inputs[7][p]=rgba(0x001C2C3Cu,(x/9+y/5)%32);
        metadata[p]=metadata[p+pixels]={inputs[4][p],rgba(0x001F172Bu),inputs[3][p]};
        roles[p]={inputs[7][p],inputs[7][p],inputs[7][p]};
    }
    std::vector<u32> high(scaled);
    for(u32 y=0;y<192*scale;++y)for(u32 x=0;x<256*scale;++x){
        const u32 p=y*256*scale+x;
        const u32 rgb=((x*3+y)&63u)|(((x+y*7)&63u)<<8)|(((x*5+y*11)&63u)<<16);
        high[p]=rgb|(((x/7+y/9)%32)<<24);inputs[2][p]=rgba(rgb,high[p]>>24);
        inputs[0][p]=rgba(0x000C0810u);inputs[1][p]=rgba(0x003D303Bu);
        inputs[5][p]=rgba(rgb);inputs[6][p]=rgba(0x001F2F13u);inputs[8][p]=rgba(0x0022170Eu);
        inputs[9][p]=legacy?rgba(0x00351027u):inputs[6][p];
    }
    if(composed){
        *scene=composed->Scene;*controls=composed->Controls;
        high=composed->Raster;roles=composed->Roles;inputs=composed->Inputs;
        std::memcpy(metadata.data(),composed->Meta,metadata.size()*sizeof(metadata[0]));
    }
    if(nativeProducer){
        std::vector<u32> native(pixels),normalized(pixels);
        for(u32 y=0;y<192;++y)for(u32 x=0;x<256;++x){const u32 p=y*256+x,source=(y*scale)*256*scale+x*scale;
            native[p]=high[source];normalized[p]=inputs[2][source];}
        high=std::move(native);inputs[2]=std::move(normalized);
    }
    TestScenes::RasterFixture raster(context);if(!raster.Init(nativeProducer?1:scale)||!raster.Paint(high))return false;
    struct Storage {
        const Vulkan::Context& Context;std::array<Vulkan::Buffer,11> Buffers{};
        ~Storage(){for(auto& buffer:Buffers)Vulkan::DestroyBuffer(Context.GetDevice(),buffer);}
        bool Put(u32 i,const void* data,VkDeviceSize size){if(!Vulkan::CreateHostBuffer(Context,Buffers[i],size,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT))return false;
            if(data)std::memcpy(Buffers[i].Mapped,data,size);return true;}
        VkDescriptorBufferInfo Info(u32 i){return {Buffers[i].Handle,0,Buffers[i].Size};}
    } storage{context};
    std::vector<u32> fallback(scaled*2);
    for(u32 p=0;p<scaled;++p){u32 rgba=inputs[6][p];fallback[p]=fallback[p+scaled]=
        (rgba&0xFF00FF00u)|((rgba&255u)<<16)|((rgba>>16)&255u);}
    // Scanout exports exactly four words per physical scanline. Keep
    // the independent GL inputs separate from the device layout.
    std::array<std::array<u32,4>,384> rows;
    for(u32 i=0;i<rows.size();++i){
        const auto& r=scene->Rows[i];
        rows[i]={r.EnhancedMask,r.Priorities,r.Blend,r.Factors};
    }
    if(!storage.Put(0,rows.data(),sizeof(rows))||!storage.Put(1,controls.get(),sizeof(*controls))||
        !storage.Put(2,metadata.data(),metadata.size()*sizeof(metadata[0]))||
        !storage.Put(3,roles.data(),roles.size()*sizeof(roles[0]))||
        !storage.Put(4,fallback.data(),fallback.size()*sizeof(u32))||!storage.Put(5,nullptr,fallback.size()*sizeof(u32)))return false;
    const u32 indices[]{0,1,5,8};
    for(u32 i=0;i<4;++i){std::vector<u32> bgra(scaled*2);for(u32 p=0;p<scaled;++p){u32 rgba=inputs[indices[i]][p];
        bgra[p]=bgra[p+scaled]=(rgba&0xFF00FF00u)|((rgba&255u)<<16)|((rgba>>16)&255u);}
        if(!storage.Put(6+i,bgra.data(),bgra.size()*sizeof(u32)))return false;
    }
    Vulkan::Buffer legacyBuffer;
    struct LegacyStorage{const Vulkan::Context& Context;Vulkan::Buffer& Buffer;~LegacyStorage(){Vulkan::DestroyBuffer(Context.GetDevice(),Buffer);}} legacyStorage{context,legacyBuffer};
    if(legacy){
        if(!Vulkan::CreateHostBuffer(context,legacyBuffer,scaled*2ull*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
        auto* data=static_cast<u32*>(legacyBuffer.Mapped);
        for(u32 p=0;p<scaled;++p){const u32 rgba=inputs[9][p];data[p]=data[p+scaled]=(rgba&0xFF00FF00u)|((rgba&255u)<<16)|(rgba>>16&255u);}
    }
    VulkanHybridCompositor hybrid(context,scale);
    if(!hybrid.Init(storage.Info(0),storage.Info(1),storage.Info(2),storage.Info(3),conservative,legacy)||
        (legacy&&!hybrid.BindLegacyCandidate({legacyBuffer.Handle,0,legacyBuffer.Size})))return false;
    if(!Check(bool(hybrid.GetInfo(VulkanHybridCompositor::Foreground).buffer)==conservative&&
        bool(hybrid.GetInfo(VulkanHybridCompositor::Base).buffer)==conservative,
        "Overlay must not allocate unused Hybrid foreground/base images"))return false;
    auto invalidRaster=raster.Raster;invalidRaster.Extent.width+=1;
    auto shortOutput=storage.Info(5);shortOutput.range-=4;
    if(!Check(!hybrid.Bind(invalidRaster,storage.Info(4),storage.Info(5))&&
        !hybrid.Bind(raster.Raster,storage.Info(4),shortOutput),"invalid raster/output must be rejected")||
        !hybrid.Bind(raster.Raster,storage.Info(4),storage.Info(5)))return false;
    // Foreground and base carry auxiliary data in the two low bits.
    // Only the original color codes go to the GL reference textures.
    for(u32 i:{5u,8u})for(auto& pixel:inputs[i])pixel&=0xfffcfcfcu;
    HybridCompositeGLReference reference;if(!reference.Init(scale,inputs,*scene,*controls,conservative))return false;
    struct Product {
        VulkanHybridCompositor& Hybrid;Storage& Buffers;VulkanHybridCompositor::Settings Settings;
        u32 Live = 0, Previous = 0, Parity = 0, RetainPresentation = 0;
        std::optional<u32> Backdrop;
        bool ReadCapture = false;
        void RecordUploads(VkCommandBuffer command){
            const VkMemoryBarrier reuse{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_READ_BIT,VK_ACCESS_TRANSFER_WRITE_BIT};
            vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&reuse,0,nullptr,0,nullptr);
            for(u32 i=0;i<4;++i){const auto target=Hybrid.GetInfo(static_cast<VulkanHybridCompositor::Product>(i));
                if(!target.buffer)continue;
                const VkBufferCopy copy{0,0,Buffers.Buffers[6+i].Size};vkCmdCopyBuffer(command,Buffers.Buffers[6+i].Handle,target.buffer,1,&copy);}
            Hybrid.Record(command,Settings,Live,Previous,Parity,Backdrop,RetainPresentation);
        }
        VkDescriptorBufferInfo GetReconstructedInfo(){return Buffers.Info(ReadCapture ? 10 : 5);}
    } product{hybrid,storage};
    if(composed){
        product.Settings={true,true,true,true};product.Settings.Conservative=conservative;
        return ReadReconstructedArtwork(context,product,0,scaled,composed->Result);
    }
    if (conservative && !nativeProducer && !legacy && !raw && hybrid.CanRetainRaster())
    {
        if (!storage.Put(10,nullptr,scaled*sizeof(u32))) return false;
        // Unused upper channel bits must never leak into guest capture.
        auto padded = high;
        for (auto& color : padded)
            if ((color >> 24) == 31) color |= 0x004080c0u;
        if (!raster.Paint(padded)) return false;
        const auto retained = storage.Info(10);
        std::vector<u32> previous, expected, output, capture;
        for (u32 screen = 0; screen < 2; ++screen)
        {
            product.Live = 1u << (screen ^ 1u);
            product.Previous = 0;
            product.Parity = 0;
            if (!ReadReconstructedArtwork(context,product,0,scaled*2,previous)) return false;
            product.Previous = screen ? product.Live : 0;
            product.Live = 1u << screen;
            product.Parity = 1;
            if (!ReadReconstructedArtwork(context,product,0,scaled*2,expected)) return false;
            product.Backdrop = 0x201B0825u;
            if (!hybrid.Bind(raster.Raster,storage.Info(4),storage.Info(5),&retained) ||
                !ReadReconstructedArtwork(context,product,0,scaled*2,output) ||
                !Check(output == expected,"retaining the shared raster changed an LCD")) return false;
            product.ReadCapture = true;
            if (!ReadReconstructedArtwork(context,product,0,scaled,capture)) return false;
            for (u32 y=0; y<192*scale; ++y) for (u32 x=0; x<256*scale; ++x)
            {
                const u32 color = high[y*256*scale+x];
                const u32 dest = (((y/scale)*256+x/scale)*scale+y%scale)*scale+x%scale;
                if (!Check(capture[dest] == ((color>>24) ? color : *product.Backdrop),
                           "retained raster color, alpha, backdrop or sample order")) return false;
            }
            product.ReadCapture = false;
            product.Backdrop.reset();
            if (!hybrid.Bind(raster.Raster,storage.Info(4),storage.Info(5))) return false;
        }
        product.Live = product.Previous = product.Parity = 0;
        if (!raster.Paint(high)) return false;
    }
    if (conservative && !nativeProducer && !legacy && !raw && hybrid.CanStoreCaptureOverlay())
    {
        // Both screens start with the same inputs, including row-varying brightness.
        // Fade the producer fully to white, then display its capture on the other LCD.
        std::vector<u32> expected, faded, received;
        if (!ReadReconstructedArtwork(context,product,0,scaled*2,expected)) return false;
        const bool extraPrecision = std::any_of(expected.begin(), expected.end(), [](u32 c) {
            return ((c ^ (c>>6)) & 0x00030303u) != 0;
        });
        if (!Check(!extraPrecision, "Hybrid LCD expands native RGB6 without stray low bits")) return false;
        auto& mapped = *static_cast<TestScenes::Controls*>(storage.Buffers[1].Mapped);
        for (u32 y=0; y<192; ++y) mapped.Rows[y][1] = (1u<<26) | (1u<<14) | 16u;
        product.RetainPresentation = 1;
        if (!ReadReconstructedArtwork(context,product,0,scaled*2,faded) ||
            !Check(std::all_of(faded.begin(),faded.begin()+scaled,[](u32 c){ return c == 0xffffffffu; }),
                   "producer LCD must be fully brightened")) return false;
        product.RetainPresentation = 0;
        product.Previous = 2;
        product.Parity = 1;
        if (!ReadReconstructedArtwork(context,product,0,scaled*2,received) ||
            !Check(std::equal(expected.begin(),expected.begin()+scaled,received.begin()+scaled),
                   "retained Hybrid pixels must use only the reader's row brightness")) return false;
        std::memcpy(&mapped,controls.get(),sizeof(mapped));
        product.Previous = product.Parity = 0;
    }
    u64 compared=0,different=0,multichannel=0;u32 maximum=0,maximumChannel=0;
    std::vector<u32> hashes((legacy||raw?32:16)*(debugTint?2:1));
    for(u32 variant=0;variant<hashes.size();++variant){const u32 flags=(variant&15u)|((legacy&&(variant&16u))?32u:0u)|
        ((raw&&(variant&16u))?16u:0u)|((variant&(legacy||raw?32u:16u))?64u:0u);
        product.Settings={bool(flags&1),bool(flags&2),bool(flags&4),bool(flags&8)};
        product.Settings.Conservative=conservative;
        product.Settings.CleanLegacy=(flags&32)!=0;
        product.Settings.DebugTint=(flags&64)!=0;
        product.Settings.LegacyUnderlay=(flags&16)!=0;
        std::vector<u32> frozen,current,actual;
        if(!reference.Render(0,flags,frozen)||!reference.Render(1,flags,current)||
            !Check(frozen==current,"GL backend wrapper changes the frozen selector")||
            !ReadReconstructedArtwork(context,product,0,scaled*2,actual))return false;
        for(u32 p=0;p<(raw?scaled*2:scaled);++p){
            const u32 sample=p%scaled,row=p/(256*scale)/scale,control=controls->Rows[row][1],mode=(control>>14)&3u,factor=control&31u;
            u32 rgb=(frozen[sample]>>2)&0x003F3F3Fu;
            for(u32 c=0;c<3;++c){u32 value=(rgb>>(c*8))&63u;
                if(mode==1)value+=((63-value)*factor)>>4;
                if(mode==2)value-=(value*factor+15u)>>4;
                rgb=(rgb&~(63u<<(c*8)))|(value<<(c*8));}
            if(!Check(((actual[p]^(actual[p]>>6))&0x00030303u)==0,
                "physical LCD must replicate the two high bits of each RGB6 code"))return false;
            actual[p]&=0xfffcfcfcu;
            const u32 expected=DisplayColor(rgb);
            // Approval is specific to raw-on enhanced color: one RGB6 code
            // per channel. Alpha, off-state and retained exact/single-channel probes
            // retain exact equality, including both LCDs in the raw fixture.
            u32 error=0,channelError=0,changedChannels=0;
            for(u32 shift:{2u,10u,18u}){
                const u32 delta=u32(std::abs(s32((actual[p]>>shift)&63u)-s32((expected>>shift)&63u)));
                error+=delta;channelError=std::max(channelError,delta);changedChannels+=delta!=0;
            }
            if(actual[p]!=expected){
                if(!raw||strictRaw||!(flags&16u)||channelError>1u||(singleChannel&&error>1u)||((actual[p]^expected)&0xFF030303u)){
                    std::fprintf(stderr,"Hybrid shared flags=%u row=%u p=%u actual=%08x expected=%08x RGB6-L1=%u\n",
                        flags,row,p,actual[p],expected,error);return false;
                }
                ++different;multichannel+=changedChannels>1;
            }
            ++compared;maximum=std::max(maximum,error);maximumChannel=std::max(maximumChannel,channelError);
            hashes[variant]=hashes[variant]*31u+actual[p];
        }
    }
    if (conservative) {
        bool guardChangedOutput = false;
        for (u32 i=0; i<16; ++i)
            if (!(i & 4u) && hashes[i] != hashes[i | 4u]) guardChangedOutput = true;
        if (!Check(guardChangedOutput, "the native 2D effect guard must change a displayed Hybrid edge")) return false;
    }
    if(legacy&&!Check(!std::equal(hashes.begin(),hashes.begin()+16,hashes.begin()+16),
        "shared selector fixture never selects the distinct clean candidate"))return false;
    if(raw&&!Check(!std::equal(hashes.begin(),hashes.begin()+16,hashes.begin()+16),
        "raw-underlay fixture must select a different endpoint"))return false;
    std::sort(hashes.begin(),hashes.end());
    const auto distinct=std::unique(hashes.begin(),hashes.end())-hashes.begin();
    if(!Check(conservative?distinct>4:distinct==((debugTint?2u:1u)*(raw?2u:1u)),"selector fixture must exercise Hybrid assists/debug tint/raw endpoint and leave assists inactive in Overlay"))return false;
    if(raw)std::printf("Raw underlay %ux Hybrid=%u native3D=%u strict=%u singleChannel=%u: %llu pixels, %llu different, %llu multichannel, maximum per-channel RGB6=%u L1=%u; both LCDs, frozen/current GL exact, raw-off exact\n",
        scale,u32(conservative),u32(nativeProducer),u32(strictRaw),u32(singleChannel),static_cast<unsigned long long>(compared),static_cast<unsigned long long>(different),static_cast<unsigned long long>(multichannel),maximumChannel,maximum);
    std::printf("%s selector: %u option combinations match frozen/current GL after exact row brightness, windows, roles, alpha/effects and scroll\n",conservative?"Hybrid":"Overlay",u32(hashes.size()));
    return true;
}
#endif
bool Sharp3D(const Vulkan::Context&,u32 scale,bool lateOrdinary=false,bool conservative=true)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto& renderer=static_cast<VulkanScanoutRenderer&>(gpu.GetRenderer());
    RendererSettings settings{};
    settings.ScaleFactor=scale;
    settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=true;
    settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
    using Mode=RendererSettings::WholeScene2DScaleMode;
    settings.VulkanSceneMode=conservative?Mode::ConservativeHybridUpscale:Mode::OverlayOperatorUpscale;
    settings.WholeScene2D.HybridStrictAffineHighRes=lateOrdinary;
    settings.WholeScene2D.HybridStrictAffineSourceEnhancement=lateOrdinary;
    settings.WholeScene2D.HybridAffineAlpha=RendererSettings::AffineAlphaReconstruction::Bilinear;
    renderer.SetRenderSettings(settings);
    gpu.ScreensEnabled=gpu.ScreenSwap=true;
    gpu.GPU3D.SetEnabled(true,true);
    auto& a=gpu.GPU2D_A;auto& b=gpu.GPU2D_B;
    a.Enabled=b.Enabled=true;a.ForcedBlank=b.ForcedBlank=false;
    a.DispCnt=b.DispCnt=1u<<16;
    gpu.WritePalette<u16>(0,0x886);gpu.WritePalette<u16>(1024,0x3882);
    const auto draw=[&](u32 rows=192){
        for(u32 y=0;y<rows;++y){
            gpu.VCount=y;renderer.DrawSprites(y);renderer.DrawScanline(y);
        }
        renderer.VBlank();renderer.SwapBuffers();
    };
    draw();
    if(!Check(!renderer.GetHybridEndpointScreens()&&renderer.GetFinalFilterScreens()==3,
        "a 2D-only preflight must filter both LCDs before live endpoints"))return false;
    const u32 size=256*192*scale*scale;
    const auto physical=[](u32 rgb){
        const auto c=DisplayColor(rgb);
        return c|((c>>6)&0x030303u);
    };
    std::vector<u32> high(size),old,opaque;
    TestScenes::RasterFixture upload(renderer.GetContext());
    std::vector<Vulkan::WindowPixels> retained;
    a.DispCnt=0x10108;a.LayerEnable=1;
    gpu.GPU3D.RenderClearAttr1=0x001f001fu;gpu.GPU3D.RenderClearAttr2=0x7fff;
    for(u32 frame=0;frame<(lateOrdinary?4u:2u);++frame){
        const u32 slot=std::min(frame,1u);
        for(u32 y=0;y<192*scale;++y)for(u32 x=0;x<256*scale;++x)
            high[y*256*scale+x]=0x1F000000u|((x+y+slot)&1?0x00031C3Du:0x003C2807u);
        renderer.Start3DRendering();
        auto& raster=VulkanScanoutProbe::Raster(renderer);
        const auto target=raster.GetScaledRasterImage();
        if(!target||!raster.WaitForRendering()||!upload.PaintImage(*target,high))return false;
        if(lateOrdinary&&frame==1){
            // A transparent ordinary sprite plus a transformed companion on
            // a second row. Adding them must leave the background exact.
            gpu.MapVRAM_CD(3,0x84);b.OBJEnable=true;b.DispCnt=0x11110;b.LayerEnable=17;
            gpu.MapVRAM_CD(2,0x84);b.BlendCnt=0xc1;b.EVY=8;
            for(u32 i=0;i<128;++i)gpu.WriteOAM<u16>(1024+8*i,0x200);
            gpu.WriteOAM<u16>(1024,20);gpu.WriteOAM<u16>(1026,24);
            gpu.WriteOAM<u16>(1032,0x140);gpu.WriteOAM<u16>(1034,96);
            gpu.WriteOAM<u16>(1030,128);gpu.WriteOAM<u16>(1054,192);
        }
        if(frame==3)gpu.WriteOAM<u16>(1026,25);
        const auto before=renderer.GetOrdinarySpriteReconstructionCount();
        draw();
        void *top,*bottom;int w,h;
        if(!renderer.GetPresentationFramebuffers(&top,&bottom,w,h)||w!=int(256*scale)||h!=int(192*scale))return false;
        if(!Check(renderer.GetHybridEndpointScreens()==1,"live raster must execute the endpoint consumer"))return false;
        if(lateOrdinary&&!Check(renderer.GetOrdinarySpriteReconstructionCount()==before+u64(frame==1||frame==3),
            "resolved sprite product must follow OAM changes and reuse identical rows"))return false;
        const auto* actual=static_cast<const u32*>(top);
        for(u32 p=0;p<size;++p){
            const u32 rgb=physical(high[p]);
            if(actual[p]!=rgb){
                std::fprintf(stderr,"Hybrid sharp scale=%u frame=%u p=%u actual=%08x expected RGB6=%08x\n",
                    scale,frame,p,actual[p],rgb);return false;
            }
        }
        const auto* other=static_cast<const u32*>(bottom);
        if(!Check(std::all_of(other,other+size,[&](u32 c){return c==physical(0x001C0804u);}),
            "2D-only screen must retain complete native output"))return false;
        if(frame==1)opaque.assign(actual,actual+size);
        if(frame==0){
            old.assign(actual,actual+size);
            if(!renderer.GetWindowPixels(retained)||retained.size()!=2)return false;
        }
        if(frame==1){
            struct Previous {
                VkDescriptorBufferInfo Source;
                void RecordUploads(VkCommandBuffer){}
                VkDescriptorBufferInfo GetReconstructedInfo()const{return Source;}
            } previous{retained[0].Buffer};
            std::vector<u32> pixels;
            if(!Check(retained[0].RowStride==256*scale&&
                ReadReconstructedArtwork(renderer.GetContext(),previous,retained[0].FirstPixel,size,pixels)&&pixels==old,
                "next frame changes previous retained display slot"))return false;
        }
    }
    a.BlendCnt=0x2041;a.EVA=0;a.EVB=8;
    draw();
    void *first,*second;int w,h;
    if(!renderer.GetPresentationFramebuffers(&first,&second,w,h))return false;
    // An opaque 3D fragment owns its blend coefficient. Zero EVA in
    // BLDCNT's regular alpha mode must not erase the live image.
    if(!Check(renderer.GetHybridEndpointScreens()==1 &&
        std::equal(opaque.begin(),opaque.end(),static_cast<u32*>(first)),
        "zero EVA changed opaque polygon coverage"))return false;
    renderer.Reset();draw(1);
    if(!Check(!renderer.GetHybridEndpointScreens(),"incomplete frame inherited live endpoints"))return false;
    std::printf("Scanout Hybrid %ux: sharp live raster, ordinary reuse, LCD slots, suppressed and incomplete frames passed\n",scale);
    return true;
}
#ifdef OGLRENDERER_ENABLED
bool ComposedFrame(const Vulkan::Context& context,u32 scale,RendererSettings::GLScaleAlgorithm algorithm,bool strict,bool conservative=true)
{
    constexpr u32 pixels=256*192;
    const u32 scaled=pixels*scale*scale;
    TestScenes::RasterFixture raster(context);if(!raster.Init(scale))return false;
    std::vector<u32> high(scaled),fallback(pixels);
    const auto normalized=[](u32 color){u32 out=0;for(u32 c=0;c<4;++c){const u32 d=c==3?31:63;
        out|=((((color>>(c*8))&d)*255u+d/2)/d)<<(c*8);}return out;};
    const auto toRGBA=[](u32 bgra){return (bgra&0xFF00FF00u)|((bgra&255u)<<16)|((bgra>>16)&255u);};
    for(u32 y=0;y<192*scale;++y)for(u32 x=0;x<256*scale;++x){
        const u32 a=(x/11+y/7)%3==0?0:(x/13)%2?16:31;
        high[y*256*scale+x]=((x+y)&63)|(((x*3+y*7)&63)<<8)|(((x*5+y*11)&63)<<16)|(a<<24);
    }
    if(!raster.Paint(high))return false;
    auto scene=std::make_unique<TestScenes::SceneUpload>();
    auto controls=std::make_unique<TestScenes::Controls>();
    for(u32 row=0;row<384;++row){
        const u32 y=row%192,screen=row/192;
        auto& state=scene->Rows[row];state.EnhancedMask=screen?0:1;
        state.Backdrop=0x001C0C08u;state.Priorities=(y/20)%4|(1u<<2)|(2u<<4)|(3u<<6);
        state.Blend=63u|(63u<<8)|(((y/24)%4)<<6);state.Factors=(conservative||y%16?9u:0u)|(7u<<8)|(12u<<16);
        controls->Rows[row]={~0u,(1u<<26)|(((y/32)%3)<<14)|(y%17),u32(int(y%5)-2),0};
        for(u32 x=0;x<256;++x){auto& pixel=scene->PixelsData[row*256+x];
            pixel.BG[1]=(x/9+y/7)%3?0x022C140Cu:0u;
            pixel.BG[2]=(x/17)%3?0x04121C2Au:0u;
            pixel.OBJ=(x/23+y/11)%3?0u:((x/47)%2?0x901C0C2Cu:0xD0202C0Cu);
            pixel.WindowPriority=((x/16)%3?63u:62u)|(((x/31)%4)<<8);
        }
    }
    TestScenes::ResolvedFrame connected(context);
    std::vector<u32> resolved;
    if(!connected.Run(*scene,*controls,raster.Raster,resolved))return false;
    // The reference consumes actual qualified resolve products, then completes
    // the native scene independently before executing the frozen GL selector.
    VulkanNative3DResolve resolve(context);
    if(!resolve.Init()||!resolve.SetSource(raster.Raster))return false;
    struct ResolveProduct {
        VulkanNative3DResolve& Resolve;
        void RecordUploads(VkCommandBuffer command){Resolve.Record(command,{});}
        VkDescriptorBufferInfo GetReconstructedInfo(){return Resolve.GetInfo();}
    } product{resolve};
    std::vector<u32> packed;if(!ReadReconstructedArtwork(context,product,0,pixels*3,packed))return false;
    std::vector<VulkanNative3DProducts> products(pixels);std::memcpy(products.data(),packed.data(),packed.size()*4);
    std::array<std::vector<u32>,10> inputs;
    for(u32 i=0;i<10;++i)inputs[i].resize(i==3||i==4||i==7?pixels:scaled);
    std::vector<u32> native(pixels*2);
    VulkanFinalUpscale reference(context,scale);if(!reference.Init(algorithm))return false;
    for(u32 endpoint=0;endpoint<3;++endpoint){
        auto source=products;
        if(endpoint)for(auto& p:source)p.Compositor=(p.Compositor&0xFF000000u)|(endpoint==2?0x00FFFFFFu:0u);
        for(u32 row=0;row<384;++row)for(u32 x=0;x<256;++x)
            native[row*256+x]=TestScenes::Expected(*scene,*controls,source,x,row,true,false);
        if(!Check(std::equal(native.begin(),native.end(),resolved.begin()+endpoint*pixels*2),
            "scanout scene or endpoint differs from CPU layer order"))return false;
        if(!reference.Render(0,native.data(),native.data()+pixels))return false;
        void *top,*bottom;if(!reference.GetFramebuffers(0,&top,&bottom))return false;
        auto& output=inputs[endpoint==0?6:endpoint==1?0:1];
        for(u32 p=0;p<scaled;++p)output[p]=toRGBA(static_cast<u32*>(top)[p]);
    }
    for(u32 p=0;p<pixels;++p){
        const auto& state=scene->Rows[p/256];const auto& pixel=scene->PixelsData[p];
        NativeLayerPair pair{state.Backdrop|0x20000000u,0u,26u,27u};
        for(u32 layer=1;layer<5;++layer){
            if(!(pixel.WindowPriority&(1u<<layer)))continue;
            const u32 priority=layer==4?(pixel.WindowPriority>>8)&3u:(state.Priorities>>(layer*2))&3u;
            pair=InsertNativeLayer(pair,layer==4?pixel.OBJ:pixel.BG[layer],layer,priority);
        }
        const u32 tag=pair.First>>24;
        inputs[3][p]=NativeLayerMetadata(pair,pixel.WindowPriority,state.Blend,state.Factors);
        inputs[4][p]=normalized((pair.First&0x003F3F3Fu)|((LayerTagSpecial(tag)==3?(tag&31u):31u)<<24));
        inputs[7][p]=products[p].Semantics;
    }
    const auto originalRows=scene->Rows;
    // Each native phase is an independently composited high-resolution raster
    // sample. Ordinary BG/OBJ inputs remain nearest for basic GL Hybrid.
    std::vector<VulkanNative3DProducts> phase(pixels);
    for(u32 sy=0;sy<scale;++sy)for(u32 sx=0;sx<scale;++sx){
        for(u32 y=0;y<192;++y)for(u32 x=0;x<256;++x){
            const u32 color=high[(y*scale+sy)*256*scale+x*scale+sx],rgba=normalized(color);
            phase[y*256+x]={rgba,rgba,rgba};
        }
        for(u32 base=0;base<2;++base){
            scene->Rows=originalRows;if(base)for(auto& row:scene->Rows)row.EnhancedMask=0;
            for(u32 y=0;y<192;++y)for(u32 x=0;x<256;++x){
                const u32 p=(y*scale+sy)*256*scale+x*scale+sx;
                inputs[base?8:5][p]=toRGBA(TestScenes::Expected(*scene,*controls,phase,x,y,false,false));
                inputs[2][p]=normalized(high[p]);inputs[9][p]=inputs[6][p];
            }
        }
    }
    scene->Rows=originalRows;
    HybridCompositeGLReference gl;if(!gl.Init(scale,inputs,*scene,*controls,conservative))return false;
    std::vector<u32> expected;if(!gl.Render(0,15u,expected))return false;
    std::vector<u32> lcd;
    ComposedInputs composed{*scene,*controls,high,products,inputs,resolved.data()+pixels*6,lcd};
    if(!SharedSelector(context,conservative,false,false,false,false,true,scale,false,&composed))return false;
    u32 differing=0,maxError=0;
    for(u32 p=0;p<scaled;++p){
        const u32 row=p/(256*scale)/scale,control=controls->Rows[row][1],mode=(control>>14)&3u,factor=control&31u;
        u32 color=expected[p];u32 rgb=0;
        for(u32 c=0;c<3;++c){u32 value=(color>>(c*8+2))&63u;
            if(mode==1)value+=((63-value)*factor)>>4;
            if(mode==2)value-=(value*factor+15)>>4;rgb|=value<<(c*8);}
        const u32 wanted=DisplayColor(rgb),actual=lcd[p]&0xfffcfcfcu;
        if(!Check(((lcd[p]^(lcd[p]>>6))&0x030303u)==0,"physical LCD replication"))return false;
        if(!Check((actual>>24)==255u,"Hybrid final output must stay opaque"))return false;
        if(actual!=wanted){
            for(u32 c=0;c<4;++c)maxError=std::max(maxError,u32(std::abs(int((actual>>(c*8))&255)-int((wanted>>(c*8))&255))));
            if(differing++<3)std::fprintf(stderr,"Hybrid connected scale=%u model=%u row=%u p=%u actual=%08x expected=%08x\n",
                scale,u32(algorithm),row,p,actual,wanted);
        }
    }
    std::printf("Hybrid connected %ux model %u: %u/%u differing enhanced pixels, max byte error %u; native scene exact\n",
        scale,u32(algorithm),differing,scaled,maxError);
    // Same-input selector checks above remain exact. Completed enhanced scenes
    // are qualified within one final RGB6 code; strict cross-API diagnostics
    // remain reproducible without relaxing native/guest comparisons.
    if(!Check(strict?differing==0:maxError<=4,"connected enhanced output exceeds its RGB6 numerical domain"))return false;
    return true;
}
#endif
}
int RunVulkanHybridTests(bool strict)
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="hybrid";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
#ifdef OGLRENDERER_ENABLED
    if(!SharedSelector(context)||!SharedSelector(context,true,false,true))return 1;
    for(auto algorithm:{RendererSettings::GLScaleAlgorithm::Spline36,RendererSettings::GLScaleAlgorithm::CuNNy4x32,
        RendererSettings::GLScaleAlgorithm::ArtCNN,RendererSettings::GLScaleAlgorithm::ArtCNNDN,
        RendererSettings::GLScaleAlgorithm::NNEDI3,RendererSettings::GLScaleAlgorithm::XBRZ})
        if(!ComposedFrame(context,2,algorithm,strict))return 1;
    if(!ComposedFrame(context,4,RendererSettings::GLScaleAlgorithm::Spline36,strict))return 1;
#endif
    for(u32 scale:{2u,4u})if(!Sharp3D(context,scale))return 1;
    return 0;
}
int RunVulkanHybridHighScaleTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="hybrid-high-scale";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{3u,5u,6u,8u,10u})if(!Sharp3D(context,scale))return 1;
#ifdef OGLRENDERER_ENABLED
    if(!ComposedFrame(context,5,RendererSettings::GLScaleAlgorithm::Spline36,false))return 1;
#endif
    return 0;
}
int RunVulkanHybridLateOrdinaryTests(){
    Vulkan::Context context;if(!context.Init())return 77;
    return Sharp3D(context,2,true)?0:1;
}
int RunVulkanHybridCleanLegacyTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="hybrid-clean-legacy";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
#ifdef OGLRENDERER_ENABLED
    if(!SharedSelector(context,true,true))return 1;
#endif
    return 0;
}
int RunVulkanOverlayTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="overlay";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
#ifdef OGLRENDERER_ENABLED
    if(!SharedSelector(context,false,false,false,false)||!SharedSelector(context,false,false,true,false))return 1;
    using A=RendererSettings::GLScaleAlgorithm;
    for(auto algorithm:{A::Spline36,A::CuNNy4x32,A::NNEDI3,A::ArtCNN,A::ArtCNNDN,A::XBRZ})
        if(!ComposedFrame(context,2,algorithm,false,false))return 1;
    if(!ComposedFrame(context,4,A::Spline36,false,false))return 1;
#endif
    for(u32 scale:{2u,3u,5u,10u})if(!Sharp3D(context,scale,false,false))return 1;
    return 0;
}
// Keep the original exact GL comparison, including the tint conversion boundary.
int RunVulkanOverlayDebugTintTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="overlay-debug-tint";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
    Vulkan::Context context;if(!context.Init())return 77;
    return SharedSelector(context,false)?0:1;
#else
    return 77;
#endif
}
// The strict entrypoint remains an ordinary failing diagnostic, outside CTest.
int RunVulkanRawUnderlayTests(bool strict,bool singleChannel){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="raw-underlay";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
    Vulkan::Context context;if(!context.Init())return 77;
    for(u32 scale:{2u,3u,4u,5u,10u})for(bool hybrid:{false,true})for(bool native:{false,true})
        if(!SharedSelector(context,hybrid,false,native,false,true,strict,scale,singleChannel))return 1;
    return 0;
#else
    return 77;
#endif
}
