// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanResolvedOBJ.h"
#include "VulkanScanoutProbe.h"
#include "VulkanScanoutBatch.h"
#include "VulkanArtworkReadback.h"
#include "NativeArtworkColor.h"
#include "NDS.h"
#include "OBJSourceDecoder.h"
#include "VulkanRasterFixture.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
bool ReconstructResolvedOBJWithGL(const std::vector<u32>& rgba,u32 scale,RendererSettings::GLScaleAlgorithm algorithm,
    RendererSettings::AffineAlphaReconstruction alpha,std::vector<u32>& output,bool premultipliedRGB);
#endif
using namespace melonDS;
namespace {
constexpr u32 pixels=256*192;
bool Check(bool ok,const char* message){if(!ok)std::fprintf(stderr,"Resolved OBJ: %s\n",message);return ok;}
// Build native input with real OAM and VRAM on both engines. The dedicated
// ordinary pass resolves two logical planes even when the LCD route changes.
struct OrdinaryScene
{
    std::array<u32,3*256> Colors{};
    std::vector<u32> Expected,Metadata;
    std::unique_ptr<NDS> Console=std::make_unique<NDS>();
    VulkanScanoutRenderer& Renderer() {return static_cast<VulkanScanoutRenderer&>(Console->GPU.GetRenderer());}
    bool Init()
    {
        Console->Reset();auto& gpu=Console->GPU;
        gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*Console));
        RendererSettings settings{};settings.ScaleFactor=2;Renderer().SetRenderSettings(settings);
        gpu.ScreensEnabled=true;
        gpu.MapVRAM_AB(0,0x82);gpu.MapVRAM_CD(3,0x84);
        Expected.resize(pixels*2);Metadata.resize(pixels*2);
        auto& expected=Expected;auto& metadata=Metadata;auto& colors=Colors;
        for(u32 plane=0;plane<2;++plane){
            auto& engine=plane?gpu.GPU2D_B:gpu.GPU2D_A;
            engine.Enabled=engine.OBJEnable=true;engine.ForcedBlank=false;
            engine.LayerEnable=16;engine.DispCnt=0x11010;
            auto* oam=reinterpret_cast<u16*>(gpu.OAM+plane*1024);
            for(u32 id=0;id<128;++id)oam[id*4]=0x200;
            oam[3]=oam[15]=256;
            const s32 left=plane==1?-3:20,top=12+plane*9;
            for(u32 k=1;k<256;++k){
                const u16 rgb=(k*37u+(k/7)*301u)&32767u;
                gpu.WritePalette<u16>(512+plane*1024+2*k,rgb);
            }
            for(u32 i=0;i<3;++i){
                const u32 id=(2u<<i)-1u;
                auto* obj=oam+4*id;
                obj[0]=0x2000|(top+(i==2?4:0))|(i==0?0x100:0)|(plane==1&&i==2?0x400:0);
                obj[1]=0x4000|((left+(i==2?8:0))&511)|(plane==1&&i==1?0x1000:0);
                obj[2]=i*8|(i==2?1024:0);
                for(u32 y=0;y<16;++y)for(u32 x=0;x<16;++x){
                    const u32 index=(x+y*3+i)%7<2?0u:1u+(x*7+y*13+i*19)%255;
                    const u32 address=i*256+((y/8)*2+x/8)*64+(y%8)*8+x%8;
                    if(plane)gpu.WriteVRAM_BOBJ<u8>(address,index);
                    else gpu.WriteVRAM_AOBJ<u8>(address,index);
                    const u32 rgb=(index*37u+(index/7)*301u)&32767u;
                    const u32 color=((rgb&31)<<1)|(((rgb>>5)&31)<<9)|(((rgb>>10)&31)<<17);
                    colors[i*256+y*16+x]=index?EncodeNativeArtworkColor(color|0xFF000000u):0u;
                }
            }
            // Independent back-to-front rectangle rasterization with explicit
            // source flips, transparent holes and native screen clipping.
            for(u32 i:{2u,1u}){const s32 x0=left+(i==2?8:0),y0=top+(i==2?4:0);
                for(s32 dy=0;dy<16;++dy)for(s32 dx=0;dx<16;++dx){
                    const s32 x=x0+dx,y=y0+dy;if(x<0||x>=256||y<12||y>=64)continue;
                    const u32 sx=plane==1&&i==1?15-dx:dx,color=colors[i*256+dy*16+sx];
                    if(!color)continue;
                    const u32 p=(plane*192+y)*256+x;expected[p]=color;
                    metadata[p]=1024u|(i==1?3u:7u)|(i==2?128u:0u)|(plane==1&&i==2?512u:0u);
                }
            }
        }
        for(u32 y=0;y<192;++y){
            gpu.ScreenSwap=y<24;gpu.VCount=y;
            Renderer().DrawSprites(y);Renderer().DrawScanline(y);
        }
        Renderer().VBlank();Renderer().SwapBuffers();
        void *a,*b;
        return Renderer().GetFramebuffers(&a,&b);
    }
};
bool Case(OrdinaryScene& scene,u32 scale,RendererSettings::GLScaleAlgorithm algorithm,
    RendererSettings::AffineAlphaReconstruction alpha,bool premultipliedRGB=false){
    auto& context=scene.Renderer().GetContext();
    const auto& expected=scene.Expected;
    const auto& metadata=scene.Metadata;
    bool ok=true;
    {
        VulkanResolvedOBJ resolved(context,scale,algorithm,alpha,premultipliedRGB);
        ok=resolved.InitScanout(VulkanScanoutProbe::DeviceInputs(scene.Renderer()));
        struct Product {
            VulkanResolvedOBJ& Resolved;u32 First,Count;bool Native=false,Record=true;
            void RecordUploads(VkCommandBuffer command){if(Record)Resolved.Record(command,First,Count);}
            VkDescriptorBufferInfo GetReconstructedInfo(){return Native?Resolved.GetNativeInfo():Resolved.GetInfo();}
        } product{resolved,0,2};
        std::vector<u32> output,native,tags,retained;
        const u32 planePixels=pixels*scale*scale;
        for(const auto range:{std::array<u32,2>{0,2},{1,1},{0,1}}){
            product.First=range[0];product.Count=range[1];product.Native=false;product.Record=true;
            if(!ok||!ReadReconstructedArtwork(context,product,range[0]*planePixels,range[1]*planePixels,output)){ok=false;break;}
            product.Native=true;product.Record=false;
            if(!ReadReconstructedArtwork(context,product,range[0]*pixels,range[1]*pixels,native)||
               !Check(std::equal(native.begin(),native.end(),expected.begin()+range[0]*pixels),"native OAM surface changes ordering, clipping, holes or affine exclusion")){ok=false;break;}
            product.Native=false;
            if(!ReadReconstructedArtwork(context,product,3*planePixels+range[0]*pixels,range[1]*pixels,tags)||
               !Check(std::equal(tags.begin(),tags.end(),metadata.begin()+range[0]*pixels),"ordinary native identity/priority metadata differs")){ok=false;break;}
#ifdef OGLRENDERER_ENABLED
            for(u32 plane=0;plane<range[1]&&ok;++plane){
                std::vector<u32> rgba(pixels),reference;
                for(u32 p=0;p<pixels;++p){u32 c=native[plane*pixels+p],v=c&0xFF000000u;
                    for(u32 shift:{0u,8u,16u}){const u32 channel=(c>>shift)&255u;v|=((channel&63u)*4u+(channel>>6u))<<shift;}
                    rgba[p]=v;
                }
                if(!ReconstructResolvedOBJWithGL(rgba,scale,algorithm,alpha,reference,premultipliedRGB)){ok=false;break;}
                for(u32 p=0;p<planePixels&&ok;++p){const u32 a=output[plane*planePixels+p],b=reference[p];
                    for(u32 shift:{0u,8u,16u})if(std::abs(s32(((a>>shift)&255u)>>2)-s32(((b>>shift)&255u)>>2))>1)ok=false;
                    if(std::abs(s32(a>>24)-s32(b>>24))>1)ok=false;
                    if(!ok)std::fprintf(stderr,"Resolved OBJ GL scale=%u model=%u alpha=%u plane=%u p=%u VK=%08x GL=%08x\n",scale,u32(algorithm),u32(alpha),range[0]+plane,p,a,b);
                }
            }
#endif
            if(range[0]==0&&range[1]==2)retained=output;
            if(range[0]==0&&range[1]==1&&!Check(std::equal(output.begin(),output.end(),retained.begin()),"later engine plane or scratch reuse changes retained LCD output")){ok=false;break;}
        }
        if(ok)std::printf("Resolved OBJ %ux model=%u alpha=%u premult=%u: native OAM/metadata exact; GL color/coverage qualified; logical engine ranges and scratch reuse stable\n",scale,u32(algorithm),u32(alpha),u32(premultipliedRGB));
    }
    return ok;
}
}
int RunVulkanResolvedOBJSceneTests(bool effects,bool backgroundBlend,bool live3D){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="resolved-obj-scene";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
    Vulkan::Context context;if(!context.Init())return 77;
    using Algorithm=RendererSettings::GLScaleAlgorithm;using Alpha=RendererSettings::AffineAlphaReconstruction;
    // Use DS-representable RGB6 colors in the actual scanout palette.
    constexpr u32 background=0x00340806u,backdrop=0x00020610u;
    const std::vector<u32> modes=backgroundBlend?std::vector<u32>{1u}:effects?std::vector<u32>{2u,3u}:std::vector<u32>{0u};
    for(u32 scale:{2u,4u})for(u32 effect:modes){
        const bool affectBackground=backgroundBlend||effect==3u;
        const auto applyEffect=[&](u32 value,bool selected,u32 shift){
            if(selected&&effect==1u)value=std::min((value*7+((backdrop>>shift)&63u)*9+8)>>4,63u);
            if(selected&&effect==2u)value+=((63u-value)*7u+8u)>>4u;
            if(selected&&effect==3u)value-=(value*7u+7u)>>4u;
            return value;
        };
        auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;auto& engine=gpu.GPU2D_A;
        gpu.MapVRAM_AB(0,0x82);engine.Enabled=engine.OBJEnable=true;engine.DispCnt=(1u<<16)|0x1000;engine.LayerEnable=24;
        for(u32 i=0;i<3;++i){gpu.WritePalette<u16>(0x202+i*2,31u<<(i*5));
            for(u32 y=0;y<8;++y)for(u32 x=0;x<8;++x){
                const bool present=(x+y*3+i)%7>=2;const u32 address=i*32+y*4+x/2;
                gpu.WriteVRAM_AOBJ<u8>(address,gpu.ReadVRAM_AOBJ<u8>(address)|(present?(i+1)<<((x&1)*4):0));
            }
        }
        TestScenes::ScanoutBatch batch(context,scale);
        VulkanResolvedOBJ resolved(context,scale,Algorithm::Spline36,Alpha::Bilinear);
        if(!batch.Init()||!resolved.InitScanout(batch.DeviceInputs()))return 1;
        TestScenes::RasterFixture raster(context);
        std::vector<u32> direct(pixels*scale*scale);
        if(live3D){
            for(u32 y=0;y<192*scale;++y)for(u32 x=0;x<256*scale;++x)
                direct[y*256*scale+x]=0x1F000000u|((x*7+y*3)&63u)|(((x*3+y*11)&63u)<<8)|(((x*13+y*5)&63u)<<16);
            if(!raster.Init(scale)||!raster.Paint(direct))return 1;
        }
        std::vector<u8> bytes(256*1024);std::copy_n(gpu.VRAM_A,128*1024,bytes.data());
        std::vector<u32> decoded[3];
        const s32 left[]{20,24,29},top[]{20,22,23};
        std::vector<u32> native(pixels),rgba(pixels),reference;std::vector<u8> overlap(pixels);
        for(u32 i=0;i<3;++i){
            const auto layout=OBJSourceLayout::Decode(0,0,i,engine.DispCnt);
            decoded[i].resize(64);DecodeOBJSource(layout,bytes.data(),0x3FFFF,reinterpret_cast<const u16*>(gpu.Palette+0x200),nullptr,decoded[i].data(),8);
            gpu.WriteOAM<u16>(i*8,top[i]);gpu.WriteOAM<u16>(i*8+2,left[i]);gpu.WriteOAM<u16>(i*8+4,i);
        }
        for(int i=2;i>=0;--i)for(u32 y=0;y<8;++y)for(u32 x=0;x<8;++x){const u32 color=decoded[i][y*8+x];
            if(color>>24){const u32 p=(top[i]+y)*256+left[i]+x;native[p]=EncodeNativeArtworkColor(color);++overlap[p];}
        }
        for(u32 p=0;p<pixels;++p){const u32 c=native[p];u32 value=c&0xFF000000u;
            for(u32 shift:{0u,8u,16u}){const u32 channel=(c>>shift)&255u;value|=((channel&63u)*4u+(channel>>6u))<<shift;}
            rgba[p]=value;
        }
        if(!ReconstructResolvedOBJWithGL(rgba,scale,Algorithm::Spline36,Alpha::Bilinear,reference,false))return 1;
        for(u32 id=3;id<128;++id)gpu.WriteOAM<u16>(id*8,0x200);
        auto& frame=batch.Frame();
        std::copy_n(bytes.data(),sizeof(frame.MainOBJ),frame.MainOBJ);
        std::copy_n(bytes.data(),sizeof(frame.SubOBJ),frame.SubOBJ);
        std::fill_n(frame.MainBG,256,1);
        u32 objects=0;
        const auto to555=[](u32 c){return ((c>>1)&31)|((c>>4)&992)|((c>>7)&31744);};
        for(u32 y=0;y<192;++y){
            auto& row=frame.Rows[y];
            row.RasterEnabled=live3D;
            ScanoutOBJPrefetch prefetch;
            prefetch.Latch(engine,reinterpret_cast<const u16*>(gpu.OAM),y);
            for(auto& e:row.Engines){
                e.Display=engine.DispCnt;
                e.Control[3]=3;
                e.Factors=backgroundBlend?7u|(9u<<8u):7u<<16u;
                e.Palette[0]=to555(backdrop)|(to555(background)<<16);
                std::memcpy(e.Palette+128,gpu.Palette+512,512);
                e.BG[3]={VulkanScanoutLayout::IndexedBitmap,256u|(256u<<16),0,0x80000000u,0,~0u,0,0,256,0,0,256};
                e.OBJBase=objects;e.OBJCount=prefetch.Count;
                std::copy_n(prefetch.Objects.begin(),prefetch.Count,frame.Objects+objects);
                objects+=prefetch.Count;
            }
        }
        const auto draw=[&](u32 engines,bool fractional,bool capture,bool forcedBlend=false){
            for(auto& row:frame.Rows){
                row.CaptureWidth=capture?256:0;
                for(u32 id=0;id<2;++id){
                    auto& e=row.Engines[id];
                    e.StackOptions=fractional?VulkanScanoutLayout::AffineArtworkCoverage:0;
                    e.Blend=!(engines&(1u<<id)) ? 0u :
                        backgroundBlend?(1u<<6u)|8u|(32u<<8u):(effect<<6u)|16u|(affectBackground?8u:0u);
                    if (forcedBlend)
                    {
                        e.Blend = 0x0840; // mode-1 OBJ over BG3, no ordinary first target
                        e.Factors = 6u | (10u << 8);
                    }
                    e.Layers=8;
                    if(engines&(1u<<id))e.Layers|=16|u32(live3D);
                    e.BG[0].Type=live3D?VulkanScanoutLayout::Raster3D:VulkanScanoutLayout::NoBG;
                }
            }
            VulkanScanoutPass::CaptureTransfers transfers{};
            transfers.OrdinaryPlanes=engines;
            transfers.OrdinarySprites=resolved.GetInfo();
            transfers.PrepareScanoutSource=[&](VkCommandBuffer command){
                for(u32 id=0;id<2;++id)if(engines&(1u<<id))resolved.Record(command,id,1);
            };
            return batch.Draw(transfers,live3D?raster.Raster.View:VK_NULL_HANDLE);
        };
        std::vector<u32> display,second;
        if(!draw(3,true,false)||!batch.LCD(0,display)||!batch.LCD(1,second)||
            !Check(display==second,"ordinary resolved LCD planes differ"))return 1;
        u32 maximum=0,partial=0,exterior=0,partialOverlap=0;
        for(u32 y=0;y<192*scale;++y)for(u32 x=0;x<256*scale;++x){
            const u32 p=y*256*scale+x;const bool present=native[(y/scale)*256+x/scale]>>24;
            const s32 bx=s32(std::floor((double(x)+.5)/scale-.5)),by=s32(std::floor((double(y)+.5)/scale-.5));
            bool hasPresent=false,hasEmpty=false;
            for(s32 dy=0;dy<2;++dy)for(s32 dx=0;dx<2;++dx){const s32 tx=bx+dx,ty=by+dy;
                const bool opaque=tx>=0&&ty>=0&&tx<256&&ty<192&&(native[ty*256+tx]>>24);hasPresent|=opaque;hasEmpty|=!opaque;}
            const double alpha=present||(hasPresent&&hasEmpty)?double(reference[p]>>24)/255.:0.;
            partial+=alpha>0&&alpha<1;exterior+=!present&&alpha>0;
            partialOverlap+=overlap[(y/scale)*256+x/scale]>1&&alpha>0&&alpha<1;
            const u32 d=display[p],actual=((d>>18)&63)|((d>>2)&0x3F00)|((d<<14)&0x3F0000);
            const u32 underlay=live3D?direct[p]:background;
            for(u32 shift:{0u,8u,16u}){const u32 expected=u32(std::floor(applyEffect(((reference[p]>>shift)&255u)/4u,!backgroundBlend,shift)*alpha+applyEffect((underlay>>shift)&63u,affectBackground,shift)*(1-alpha)+.5));
                const u32 error=std::abs(s32((actual>>shift)&63u)-s32(expected));maximum=std::max(maximum,error);
                if(error>1){std::fprintf(stderr,"Resolved scene %ux xy=%u,%u alpha=%f VK=%08x GLRGB=%08x expected=%u\n",scale,x,y,alpha,actual,reference[p],expected);return 1;}}
        }
        if(!Check(partial&&exterior&&partialOverlap,"ordinary scene must exercise fractional overlapping union coverage and exterior candidates"))return 1;
        // The captured operand precedes presentation-only edge coverage.
        // Compare it to a separate scanout with coverage disabled, then
        // verify enabling coverage has no effect on that retained operand.
        std::vector<u32> opaque,recaptured,again;
        const u32 offset=VulkanScanoutLayout::LCDWords*scale*scale;
        if(!draw(3,false,true)||!batch.LCD(0,opaque)||!batch.Read(offset,display.size(),recaptured)||
           !draw(3,true,true)||!batch.Read(offset,display.size(),again)||!batch.LCD(0,second)||
           !Check(recaptured==again&&second==display,"capture and LCD coverage paths interfere"))return 1;
        for(u32 y=0;y<192*scale;++y)for(u32 x=0;x<256*scale;++x){
            const u32 d=opaque[y*256*scale+x],rgb=((d>>18)&63)|((d>>2)&0x3F00)|((d<<14)&0x3F0000);
            const u32 p=((y/scale)*256+x/scale)*scale*scale+(y%scale)*scale+x%scale;
            if(!Check((recaptured[p]&0x003F3F3F)==rgb,"resolved ordinary capture differs from pre-coverage LCD"))return 1;
        }
        const u32 expanded=(background<<2u)|((background>>4u)&0x030303u);
        const u32 emptyColor=0xFF000000u|((expanded&255u)<<16u)|(expanded&0xFF00u)|(expanded>>16u);
        for(u32 activeEngine:{0u,1u}){
            std::vector<u32> active,empty;
            if(!draw(1u<<activeEngine,true,false)||!batch.LCD(activeEngine,active)||!batch.LCD(activeEngine^1u,empty))return 1;
            if(!Check(active==display,"single-engine ordinary reconstruction changes its completed image"))return 1;
            if(!Check(std::all_of(empty.begin(),empty.end(),[&](u32 color){return color==emptyColor;}),
                "an inactive ordinary engine reads the other engine's retained source"))return 1;
        }
        if (!effect && !live3D)
        {
            // Only change the order tags of the same resolved palette pixels.
            // Adjacent pieces must match a single mode-1 surface. A gap
            // leaves room for an unknown participant and must block the join.
            for (u32 i = 0; i < objects; ++i)
                frame.Objects[i].Flags = (frame.Objects[i].Flags & 0x00FFFFFFu) | 0x80000000u;
            std::vector<u32> adjacent, gap, unified;
            if (!draw(3, true, true, true) || !batch.LCD(0, adjacent) ||
                !batch.Read(offset, display.size(), recaptured)) return 1;
            for (u32 i = 0; i < objects; ++i)
                frame.Objects[i].Flags += frame.Objects[i].Flags & 0x7F00u;
            if (!draw(3, true, false, true) || !batch.LCD(0, gap)) return 1;
            for (u32 i = 0; i < objects; ++i) frame.Objects[i].Flags &= ~0x7F00u;
            if (!draw(3, true, true, true) || !batch.LCD(0, unified) ||
                !batch.Read(offset, display.size(), again)) return 1;
            if (!Check(adjacent == unified && adjacent != gap,
                       "forced-blend exterior must join consecutive OAM pieces only") ||
                !Check(recaptured == again, "joining mode-1 edges changed capture")) return 1;
        }
        std::printf("Resolved ordinary scene %ux effect=%u BG target=%u: GL source -> completed RGB6 max=%u; %u partial/%u exterior samples; pre-coverage capture exact\n",scale,effect,u32(affectBackground),maximum,partial,exterior);
    }
    return 0;
#else
    return 77;
#endif
}
int RunVulkanResolvedOBJTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="resolved-obj";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    OrdinaryScene scene;if(!scene.Init())return 1;
    using Algorithm=RendererSettings::GLScaleAlgorithm;using Alpha=RendererSettings::AffineAlphaReconstruction;
    for(u32 scale:{2u,4u})for(auto algorithm:{Algorithm::Spline36,Algorithm::CuNNy4x32,Algorithm::NNEDI3,Algorithm::ArtCNN,Algorithm::ArtCNNDN,Algorithm::XBRZ})
        if(!Case(scene,scale,algorithm,algorithm==Algorithm::XBRZ?Alpha::XBRZ:algorithm==Algorithm::Spline36?Alpha::Spline36:Alpha::NNEDI3))return 1;
    for(auto alpha:{Alpha::NativeMask,Alpha::Bilinear})if(!Case(scene,2,Algorithm::Spline36,alpha))return 1;
    for(u32 scale:{2u,4u})if(!Case(scene,scale,Algorithm::NNEDI3,Alpha::NNEDI3,true))return 1;
    return 0;
}
