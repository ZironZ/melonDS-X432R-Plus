// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "GPU_VulkanScanout.h"
#include "GPU.h"
#include "GPU2D.h"
#include "NDS.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
#endif
using namespace melonDS;
namespace {
bool Check(bool ok,const char* what){if(!ok)std::fprintf(stderr,"Resolved blend native: %s\n",what);return ok;}

constexpr u32 AffineOffset = 93; // BG3 horizontal origin in DS 8.8 coordinates
constexpr u32 RearOBJ = 3, MosaicFlag = 5, ActiveMosaic = 6;

// Each eight-texel tile is solid on the left and clear on the right.
// The mask cache quantizes bilinear coverage to eight bits before scanout
// samples it again at the affine position. A uniform native pair is exact.
double StripeCoverage(u32 x, u32 scale, u32 offset)
{
    const auto solid = [](int texel) { return (u32(texel) & 4u) == 0; };
    const auto cached = [&](u32 sample)
    {
        const double pos = (sample + 0.5) / scale - 0.5;
        const int left = int(std::floor(pos));
        const double frac = pos - left;
        return std::round(255 * (solid(left) * (1 - frac) + solid(left + 1) * frac)) / 255;
    };
    const double shift = offset / 256.0;
    const int left = int(std::floor((x + 0.5) / scale + shift - 0.5));
    if (solid(left) == solid(left + 1)) return solid(left);
    const double pos = x + shift * scale;
    const u32 base = u32(pos);
    const double frac = pos - base;
    return cached(base) * (1 - frac) + cached(base + 1) * frac;
}

// Evaluate the four binary visibility cases independently. BG1 is red,
// BG3 green and the backdrop blue. Apply EVA/EVB in RGB6 before weighting.
u32 BlendReference(u32 x, u32 scale, bool backdropTarget, bool rearSprite = false)
{
    const double text = StripeCoverage(x, scale, 0);
    const double affine = StripeCoverage(x, scale, AffineOffset);
    const double both = text * affine, textOnly = text * (1 - affine);
    const double affineOnly = (1 - text) * affine, neither = (1 - text) * (1 - affine);
    constexpr u32 full = 62, eva = full * 8 / 16, evb = full * 5 / 16;
    const auto expand = [](double value)
    {
        const u32 channel = u32(std::round(value));
        return (channel << 2) | (channel >> 4);
    };
    // A priority-3 white sprite replaces the blue backdrop under both
    // backgrounds. It is never selected as an EVB operand in this fixture.
    const bool blendThrough = backdropTarget && !rearSprite;
    const double white = rearSprite ? neither * full : 0;
    const u32 red = expand(both * eva + textOnly * (blendThrough ? eva : full) + white);
    const u32 green = expand(both * evb + affineOnly * full + white);
    const u32 blue = expand(neither * full + textOnly * (blendThrough ? evb : 0));
    return 0xff000000u | (red << 16) | (green << 8) | blue;
}

bool Run(bool backdropOnly=false,bool combined=false){
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));auto& renderer=gpu.GetRenderer();
    u32 admitted=0,rejected=0;
    for(u32 scale:{2u,4u})for(u32 mode=0;mode<=ActiveMosaic;++mode){
        // These positive backdrop scenes isolate admitted material types.
        // Rejected preparation can still use ordinary fractional BG coverage;
        // admission exclusions are checked independently by the policy suite.
        if((backdropOnly&&mode!=0&&mode!=1&&mode!=4)||(combined&&mode!=0&&mode!=1&&mode!=3))continue;
        std::vector<u32> native,uncovered,blended;std::vector<u8> guest;
        // Native authority, enhanced native coverage, enhanced fractional coverage.
        // Exercise the same blend with equivalent and unequal rear targets,
        // plus an unblended control. Each has its own native and VRAM reference.
        for(u32 variant=0;variant<(backdropOnly?3u:9u);++variant){
            renderer.PostSavestate(SavestateBoundary::Load);RendererSettings settings{};settings.ScaleFactor=scale;
            const bool enhance=variant%3!=0;
            settings.VulkanHighResolutionCapture=enhance;
            settings.VulkanFinalNativeUpscale=settings.VulkanFinal3DResolve=enhance;
            settings.VulkanFinalUpscaleAlgorithm=RendererSettings::GLScaleAlgorithm::Spline36;
            settings.VulkanSceneMode=RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
            auto& policy=settings.WholeScene2D;
            policy.HybridStrictAffineHighRes=enhance;
            policy.HybridStrictAffineSourceEnhancement=enhance;
            policy.HybridStrictAffineTopTextBG=true;
            policy.HybridAffineAlpha=variant%3==2?RendererSettings::AffineAlphaReconstruction::Bilinear:
                RendererSettings::AffineAlphaReconstruction::NativeMask;
            renderer.SetRenderSettings(settings);gpu.ScreensEnabled=true;gpu.ScreenSwap=false;
            gpu.MapVRAM_AB(0,0x81);gpu.MapVRAM_AB(1,0x82);gpu.MapVRAM_CD(2,0x84);gpu.MapVRAM_CD(3,0x80);gpu.MapVRAM_I(8,0x82);
            for(u32 bank:{0u,1u,2u,3u,8u}){const u32 bytes=bank==8?16*1024:128*1024;std::fill_n(gpu.VRAM[bank],bytes,0);gpu.VRAMDirty[bank].SetRange(0,bytes/VRAMDirtyGranularity);}
            for(u32 bank:{0u,2u}){
                for(u32 i=0;i<1024;++i){const u16 tile=1;std::memcpy(gpu.VRAM[bank]+i*2,&tile,2);}
                std::fill_n(gpu.VRAM[bank]+32768,256,1);
                for(u32 y=0;y<8;++y)for(u32 x=0;x<8;++x){
                    gpu.VRAM[bank][16384+64+y*8+x]=x<4?1:0;
                    gpu.VRAM[bank][49152+64+y*8+x]=x<4?2:0;
                }
            }
            std::fill_n(gpu.VRAM_B,32,0x11);std::fill_n(gpu.VRAM_I,32,0x11);
            for(u32 i=0;i<1024;++i)gpu.WritePalette<u16>(i*2,0);
            for(u32 engine=0;engine<2;++engine){
                const u32 offset=engine*0x400;gpu.WritePalette<u16>(offset,0x7C00);gpu.WritePalette<u16>(offset+2,0x001F);
                gpu.WritePalette<u16>(offset+4,0x03E0);gpu.WritePalette<u16>(offset+0x202,0x7FFF);
                auto* oam=reinterpret_cast<u16*>(gpu.OAM+engine*0x400);
                for(u32 i=0;i<128;++i)oam[i*4]=0x200;
                if(mode){oam[0]=40|(mode==4?0x400:mode>=MosaicFlag?0x1000:0);oam[1]=32;oam[2]=(mode==RearOBJ?3u:mode==2?1u:0u)<<10;}
            }
            renderer.Start3DRendering();
            gpu.CaptureCnt=(1u<<31)|(3u<<20)|(3u<<16);
            // Test guest writes during capture, then exercise LCD reconstruction
            // without the capture writer reserving part of the physical screen.
            const auto drawFrame = [&](bool armHiddenBG = false) {
                gpu.StartScanline(0);nds->CancelEvent(Event_LCD);
                for(u32 y=0;y<192;++y){
                    gpu.VCount=y;
                    for(u32 i=0;i<2;++i){auto& engine=i?gpu.GPU2D_B:gpu.GPU2D_A;
                        engine.Enabled=true;engine.ForcedBlank=false;engine.DispCnt=(1u<<16)|1|((backdropOnly?8u:10u)<<8)|(mode?1u<<12:0);
                        engine.LayerEnable=(backdropOnly?8:10)|(mode?16:0);engine.OBJEnable=mode!=0;
                        // Mode 5 sets the OBJ mosaic bit at 1x1. Mode 6 enables a 2x1 block.
                        engine.OBJMosaicSize[0] = mode == ActiveMosaic ? 1 : 0;
                        engine.BGCnt[1]=4|0x80|1;engine.BGXPos[1]=engine.BGYPos[1]=0;
                        engine.BGCnt[3]=0x1000|12|2|0x2000;
                        engine.BGXRefInternal[1]=AffineOffset;engine.BGYRefInternal[1]=y*256;
                        engine.BGRotA[1]=engine.BGRotD[1]=256;engine.BGRotB[1]=engine.BGRotC[1]=0;
                        engine.BlendCnt=armHiddenBG ? 0x2842 : backdropOnly||variant/3==1 ? 0 : variant<3 ? 0x2842 : 0x0842;
                        engine.EVA=8;engine.EVB=5;engine.EVY=0;
                    }
                    renderer.DrawSprites(y);renderer.DrawScanline(y);
                }
                gpu.StartScanline(192);nds->CancelEvent(Event_LCD);renderer.SwapBuffers();
            };
            drawFrame();
            renderer.SyncVRAMCapture(3,0,3,true,false);
            gpu.CaptureCnt=0;
            drawFrame();
            void *top,*bottom;
            if(!renderer.GetFramebuffers(&top,&bottom))return false;
            std::vector<u32> frame(static_cast<u32*>(top),static_cast<u32*>(top)+256*192);
            frame.insert(frame.end(),static_cast<u32*>(bottom),static_cast<u32*>(bottom)+256*192);
            std::vector<u8> memory;for(u32 bank:{0u,1u,2u,3u,8u})memory.insert(memory.end(),gpu.VRAM[bank],gpu.VRAM[bank]+(bank==8?16*1024:128*1024));
            if(!enhance){
                if(mode>=1&&mode<=3){
                    for(u32 screen=0;screen<2;++screen){u32 opaque=0;
                        for(u32 y=40;y<48;++y)for(u32 x=32;x<40;++x)
                            // Native RGB555 white becomes RGB6=62, expanded to 251.
                            opaque+=frame[screen*256*192+y*256+x]==0xFFFBFBFBu;
                        if(!Check(opaque==(mode==3?32u:64u),"native fixture must expose the opaque OBJ on each screen")){
                            std::fprintf(stderr,"scale=%u mode=%u screen=%u opaque=%u\n",scale,mode,screen,opaque);return false;
                        }
                    }
                }
                native=frame;guest=memory;continue;
            }
            if(!Check(frame==native&&memory==guest,"enhanced blend changes native framebuffer or guest VRAM"))return false;
            int width,height;if(!Check(renderer.GetPresentationFramebuffers(&top,&bottom,width,height)&&width==int(256*scale)&&height==int(192*scale),"enhanced blend scene unavailable"))return false;
            std::vector<u32> enhanced(static_cast<u32*>(top),static_cast<u32*>(top)+width*height);
            enhanced.insert(enhanced.end(),static_cast<u32*>(bottom),static_cast<u32*>(bottom)+width*height);
            if (backdropOnly && mode<=1 && variant==2) {
                // Arm BG1 over BG3/backdrop without enabling BG1. Neither
                // engine should change the filtered edge during this gap.
                drawFrame(true);
                if (!renderer.GetPresentationFramebuffers(&top,&bottom,width,height) ||
                    width!=int(256*scale) || height!=int(192*scale)) return false;
                const size_t bytes=size_t(width)*height*sizeof(u32);
                if (!Check(!std::memcmp(top,enhanced.data(),bytes) &&
                           !std::memcmp(bottom,enhanced.data()+width*height,bytes),
                           "disabled first target changed the affine backdrop")) return false;
            }
            if (!backdropOnly && variant/3!=1) {
                if (variant%3==1) blended=enhanced;
                else {
                    const bool backdropTarget = variant == 2;
                    std::vector<u32> reference(8 * scale);
                    for (u32 x = 0; x < reference.size(); ++x)
                        reference[x] = BlendReference(x, scale, backdropTarget);
                    bool filtered[2]{};
                    for (u32 p=0;p<enhanced.size();++p) {
                        const auto x=p%width/scale,y=p/width%height/scale;
                        const u32 screen = p / (width * height);
                        // Keep the rear sprite's solid interior. The bilinear
                        // fringe needs a separate sprite coverage calculation.
                        const bool rearSprite = mode == RearOBJ && x>=33 && x<39 && y>=41 && y<47;
                        if (mode && !rearSprite && x>=31 && x<41 && y>=39 && y<49) continue;
                        // Equal rear targets allow the green/blue underlay to
                        // be filtered as one opaque source. Only red is then
                        // independent of its RGB filter. Rear, translucent and
                        // mosaic sprites prevent that shortcut on their rows.
                        const bool spriteRow = y >= 40 && y < 48;
                        const bool separate = !backdropTarget || (spriteRow && mode >= RearOBJ);
                        const bool binary = separate && mode == ActiveMosaic;
                        const u32 column = (p % width) % reference.size();
                        const u32 expected = rearSprite ? BlendReference(column, scale, backdropTarget, true) :
                                             binary ? blended[p] : reference[column];
                        const u32 channels = separate ? 0xffffffffu : 0xffff0000u;
                        if ((enhanced[p]^expected)&channels) {
                            std::fprintf(stderr,"Blend %ux mode=%u variant=%u screen=%u pixel=%u,%u expected=%08x actual=%08x\n",
                                scale,mode,variant,screen,p%width,p/width%height,expected,enhanced[p]);
                            return false;
                        }
                        filtered[screen]|=((enhanced[p]^blended[p])&0xffffu)!=0;
                    }
                    const bool expectFilter = backdropTarget || mode != ActiveMosaic;
                    if (!Check(filtered[0] == expectFilter && filtered[1] == expectFilter,
                               "unexpected BG filtering or mosaic fallback")) return false;
                }
                continue;
            }
            if(variant==1||variant==4){uncovered=enhanced;continue;}
            u32 changed[2]{};
            for(u32 screen=0;screen<2;++screen)for(u32 y=40*scale;y<48*scale;++y)for(u32 x=0;x<256*scale;++x){
                const u32 p=screen*width*height+y*width+x;changed[screen]+=enhanced[p]!=uncovered[p];
            }
            // Only an active mosaic block excludes ordered coverage.
            const bool eligible=mode!=ActiveMosaic;
            for(u32 screen=0;screen<2;++screen)if(!Check(eligible?changed[screen]!=0:changed[screen]==0,"ordered coverage or mosaic fallback is not exercised on each engine")){
                std::fprintf(stderr,"scale=%u mode=%u screen=%u changed=%u\n",scale,mode,screen,changed[screen]);return false;
            }
            admitted+=eligible;rejected+=!eligible;
            std::printf("Composition native backdrop=%u combined=%u %ux OBJ mode=%u: exact both-engine native/guest; screen0=%u screen1=%u enhanced pixels changed\n",backdropOnly,combined,scale,mode,changed[0],changed[1]);
        }
    }
    return Check(admitted==(backdropOnly||combined?6u:12u)&&rejected==(combined||backdropOnly?0u:2u),"native blend fixtures must exercise their admitted and rejected OBJ states");
}
}
int RunVulkanResolvedBlendNativeTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-resolved-bg-blend-native";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    return Run()?0:1;
}

int RunVulkanBackdropNativeTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-backdrop-native";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    return Run(true)?0:1;
}
int RunVulkanCombinedFractionalNativeTests(){
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-combined-fractional-native";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    return Run(false,true)?0:1;
}
