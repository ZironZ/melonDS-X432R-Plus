// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanWideScene.h"
#include "GPU.h"
#include "GPU3D_Vulkan.h"
#include "VulkanWidePresentation.h"
#include "WindowScanlineLatch.h"
#include "WideDisplayPolicy.h"
#include "WideCapturePolicy.h"
#include "VulkanWideCapture.h"
#include "BitmapRowSampling.h"
#include "WideCaptureOBJ.h"
#include "WideCoverPolicy.h"
#include "NDS.h"
#include "Platform.h"
#include <cstring>
namespace melonDS
{
namespace
{
bool TextBG(u32 mode,u32 bg)
{
    return bg<2?mode!=6:bg==2?mode==0||mode==1||mode==3:mode==0;
}
bool WideBitmap(u32 mode,u32 bg,u32 control)
{
    return (bg==2?mode==5:mode>=3&&mode<=5)&&(control&0x84)==0x84;
}
// Identity copy only: source memory must cover the complete native image with
// one physical capture bank, never a mixed/aliased mapping or translated row.
WideCaptureHistory::Token FindWideBG(const GPU& gpu,const GPU2D& engine,const WideCaptureHistory& history,u32& layer)
{
    WideCaptureHistory::Token result;
    const u32 mode=engine.DispCnt&7;
    for(u32 bg=2;bg<4;++bg)
    {
        if(!(engine.LayerEnable&(1u<<bg)))continue;
        const u32 control=engine.BGCnt[bg];
        if(!WideBitmap(mode,bg,control))continue;
        const auto layout=ExtendedBitmapLayout::Decode(control);
        const u32 affine=bg-2;
        if(layout.Width!=256||layout.Height<192||(control&0x40)||engine.BGXRefInternal[affine]||
            engine.BGYRefInternal[affine]!=s32(gpu.VCount*256)||engine.BGRotA[affine]!=256||
            engine.BGRotB[affine]||engine.BGRotC[affine]||engine.BGRotD[affine]!=256)return {};
        const u32 mask=engine.Num?0x1FFFF:0x7FFFF;
        const u32* mapping=engine.Num?gpu.VRAMMap_BBG:gpu.VRAMMap_ABG;
        u32 bank=4;
        for(u32 page=0;page<6;++page)
        {
            const u32 address=(layout.MapOffset+page*0x4000)&mask;
            const u32 map=mapping[address>>14];
            if((address&0x1FFFF)!=page*0x4000||!map||(map&(map-1))||map>=16)return {};
            const u32 candidate=__builtin_ctz(map);
            if(bank<4&&bank!=candidate)return {};
            bank=candidate;
        }
        const auto token=history.Get(bank,WideMelon::Vertical());
        if(!token)continue;
        if(result)return {};
        result=token;layer=bg;
    }
    return result;
}

WideCaptureHistory::Token FindWideOBJ(const GPU& gpu,const GPU2D& engine,const WideCaptureHistory& history,bool identity)
{
    if(!identity||!engine.OBJEnable||!(engine.LayerEnable&16))return {};
    const auto* bgMapping=engine.Num?gpu.VRAMMap_BBG:gpu.VRAMMap_ABG;
    for(u32 bg=0;bg<4;++bg)if(engine.LayerEnable&(1u<<bg))
    {
        const u32 mode=engine.DispCnt&7;
        const bool direct=(bg==2?mode==5: bg==3&&mode>=3&&mode<=5)&&((engine.BGCnt[bg]&0x84)==0x84);
        if(!IsUnmappedWideBitmap(direct?5:0,bgMapping,engine.Num?8:32))return {};
    }
    const auto* mapping=engine.Num?gpu.VRAMMap_BOBJ:gpu.VRAMMap_AOBJ;
    const u32 map=mapping[0];if(!map||(map&(map-1))||map>=16)return {};
    for(u32 page=1;page<6;++page)if(mapping[page]!=map)return {};
    return history.Get(__builtin_ctz(map),WideMelon::Vertical());
}
}

void VulkanWideScene::MarkScanoutPrefix()
{
    SavedPrefix = {WideObservedRows, GPU.VCount, GPU.GPU3D.GetRenderSceneHash()};
}

void VulkanWideScene::Reset(ResetMode mode)
{
    WideFrameReady={};
    // The LCD prefix survives a same-frame load. Keep its latched live 3D
    // policy only while the matching rows and scene are still available.
    // Capture slots and whole-frame cover proofs cannot survive a reset.
    if (mode == ResetMode::Resume && GPU.VCount < 192 && SavedPrefix.Rows &&
        SavedPrefix.VCount == GPU.VCount && SavedPrefix.Scene == GPU.GPU3D.GetRenderSceneHash())
    {
        for (auto& engine : WideRows)
            for (u32 y = 0; y < engine.size(); ++y)
                if (y >= SavedPrefix.Rows || (engine[y].Display[3] & WideSceneRow::CaptureMask))
                    engine[y] = {};
    }
    else
    {
        WideRows={};
        SavedPrefix={};
    }
    WidePresentationFailed=false;
    if (mode == ResetMode::Reconfigure) WidePresentation.reset();
    WideCaptureProducts.Reset();WideCapture.reset();WideDrawLine=~0u;
    WideCopiedCaptures.Reset();WideCopiedFrames={};WideCopiedLogged=false;
    WideCoversReady=false;WideCoverLogged=false;WideObservedRows=0;
    WideCaptureLogged=false;WideFeedbackLogged=false;WideFeedbackRestartLogged=false;WideCaptureConsumersLogged=0;
}

void VulkanWideScene::Wait()
{
    if (WidePresentation) WidePresentation->Wait();
    if (WideCapture) WideCapture->Wait();
}

void VulkanWideScene::BeginLine(u32 line)
{
    if (line==0) BeginWideFrame();
    WideDrawLine=line;
    if (line<192) ObserveWideLine(line);
}

void VulkanWideScene::BeginCapture(u32 bank,u32 start,u32 size)
{
    const u32 source=(GPU.GPU2D_A.DispCnt>>18)&3;
    const u32 address=(GPU.VRAMMap_LCDC&(1u<<source))&&!(GPU.CaptureCnt&(1u<<25))?
        source*DisplayCaptureLayout::BankBytes+DisplayCaptureLayout::SourceBRowAddress(GPU.CaptureCnt,GPU.GPU2D_A.DispCnt,0):~0u;
    WideCaptureProducts.Begin({bank,start,size},GPU.CaptureCnt,address,WideMelon::Vertical());
}

void VulkanWideScene::InvalidateCapture(u32 bank,u32 blockMask)
{
    WideCaptureProducts.Invalidate(bank,blockMask);
}

void VulkanWideScene::VRAMWrite(u32 bank,u32 offset,u32 bytes)
{
    if (bank<WideVRAMVersions.size()&&bytes)++WideVRAMVersions[bank];
    if (bank>=4 || !bytes) return;
    u32 mask=0;
    for (u32 block=offset/0x8000;block<=(offset+bytes-1)/0x8000;++block) mask|=1u<<(block&3);
    InvalidateCapture(bank,mask);
}

void VulkanWideScene::BankMapping(u32 bank,u8 control)
{
    WideCopiedCaptures.InvalidateVRAMLinks();
    if ((bank==2||bank==3)&&(control&0x87)==0x82) InvalidateCapture(bank,15);
}

void VulkanWideScene::ObserveCopiedText(u32 engine,u32 line,const std::array<u32,4>& sources)
{
    auto& frame=WideCopiedFrames[engine];
    if (!frame.TextMask || frame.Proof.Rejected) return;
    if (frame.TextRows!=line) frame.Proof.Rejected=true;
    for (u32 bg=0;bg<4;++bg)
    {
        if (!(frame.TextMask&(1u<<bg))) continue;
        if (sources[bg]==~0u || (line&&sources[bg]!=frame.TextSources[bg])) frame.Proof.Rejected=true;
        frame.TextSources[bg]=sources[bg];
    }
    ++frame.TextRows;
}

void VulkanWideScene::ObserveCopiedTextMemory(u32 engine,u32 line,u64 vramRevision,u64 extendedPaletteRevision)
{
    auto& frame=WideCopiedFrames[engine];
    if (!frame.TextMask || frame.Proof.Rejected) return;
    const auto& palette=WideCoverSnapshots[engine].Palette;
    // Scanout stages raw sources instead of pinning decoded textures. A
    // bitmap DMA can advance the VRAM revision without changing companion text.
    if (frame.TextRows!=line || std::memcmp(palette.data(),GPU.Palette+engine*1024,palette.size()) ||
        (line && frame.TextExtPaletteRevision!=extendedPaletteRevision))
    {
        frame.Proof.Rejected=true;
        return;
    }
    if (!line || frame.TextVRAMRevision!=vramRevision)
    {
        const auto& state=engine ? GPU.GPU2D_B : GPU.GPU2D_A;
        const u8* memory=engine ? GPU.VRAMFlat_BBG : GPU.VRAMFlat_ABG;
        const u32 bytes=engine ? 0x20000 : 0x80000;
        for (u32 bg=0;bg<4;++bg)
        {
            if (!(frame.TextMask&(1u<<bg))) continue;
            const u32 control=state.BGCnt[bg];
            const u32 map=(engine ? 0u : ((state.DispCnt>>27u)&7u)*0x10000u)+((control>>8u)&31u)*0x800u;
            const u32 tiles=(engine ? 0u : ((state.DispCnt>>24u)&7u)*0x10000u)+((control>>2u)&15u)*0x4000u;
            const u32 mapBytes=0x800u<<(((control>>14u)&1u)+(control>>15u));
            const u32 tileBytes=(control&128u) ? 0x10000u : 0x8000u;
            auto& snapshot=frame.TextBytes[bg];
            if (!line) snapshot.resize(mapBytes+tileBytes);
            const auto stable=[&](u32 start,u32 size,u8* saved) {
                start&=bytes-1;
                const u32 first=std::min(size,bytes-start);
                if (line)
                    return std::memcmp(saved,memory+start,first)==0 &&
                           std::memcmp(saved+first,memory,size-first)==0;
                std::memcpy(saved,memory+start,first);
                std::memcpy(saved+first,memory,size-first);
                return true;
            };
            // A bitmap stream can reuse unused tiles in the address range
            // of an otherwise stable text plane. Prove the map and the tile
            // bytes it actually references, including offscreen map entries.
            const auto stableTiles=[&]() {
                if (stable(tiles,tileBytes,snapshot.data()+mapBytes)) return true;
                const u32 stride=tileBytes/1024;
                for (u32 entry=0;entry<mapBytes;entry+=2)
                {
                    const u32 tile=snapshot[entry]|((snapshot[entry+1]&3u)<<8);
                    if (!stable(tiles+tile*stride,stride,snapshot.data()+mapBytes+tile*stride)) return false;
                }
                return true;
            };
            if (!stable(map,mapBytes,snapshot.data()) || !stableTiles())
            {
                frame.Proof.Rejected=true;
                return;
            }
        }
    }
    frame.TextVRAMRevision=vramRevision;
    frame.TextExtPaletteRevision=extendedPaletteRevision;
    ++frame.TextRows;
}

void VulkanWideScene::BeginWideFrame()
{
    SavedPrefix={};
    WideRows={};WideCopiedFrames={};WideCaptureProducts.BeginFrame();
    WideObservedRows=0;WideCoversReady=false;WideFrameVRAMVersions=WideVRAMVersions;
    WideCoverOBJRows={};WideCoverOBJColumns={};
    WideFrameMappingVersion=GPU.VRAMMappingGeneration;
    for(u32 i=0;i<2;++i)
    {
        const auto& engine=i?GPU.GPU2D_B:GPU.GPU2D_A;auto& snapshot=WideCoverSnapshots[i];
        snapshot={};snapshot.Display=engine.DispCnt&0x7F000007;
        std::memcpy(snapshot.Palette.data(),GPU.Palette+i*1024,512);
        for(u32 bg=0;bg<4;++bg)snapshot.Control[bg]=engine.BGCnt[bg]&~3u;
    }
}

void VulkanWideScene::CheckWideCoverState(u32 i)
{
    const auto& engine=i?GPU.GPU2D_B:GPU.GPU2D_A;auto& snapshot=WideCoverSnapshots[i];
    if((engine.DispCnt&0x7F000007)!=snapshot.Display||
        std::memcmp(snapshot.Palette.data(),GPU.Palette+i*1024,512))snapshot.Unstable=15;
    for(u32 bg=0;bg<4;++bg)if((engine.BGCnt[bg]&~3u)!=snapshot.Control[bg])snapshot.Unstable|=1u<<bg;
}

WideFramePlan VulkanWideScene::BuildWideFramePlan(bool capture)
{
    auto plan=BuildWideLiveFramePlan(WideRows,WideMelon::Width(),WideMelon::Height(),capture,
                                     WideObservedRows==192,WideCoverOBJRows[0].data());
    // GL applies covers to horizontal live display and rectangular composed
    // display/capture. Horizontal feedback and vertical-only paths keep their
    // distinct existing source-composition rules.
    if(WideMelon::Width()<=256||!WideMelon::ExtendWindows||(capture&&!WideMelon::Rectangular())||WideObservedRows!=192)return plan;
    if(!WideCoversReady)
    {
        WidePatterns={};
        WideCoversReady=true;std::memset(WideHorizontalCovers,0,sizeof(WideHorizontalCovers));
        std::memset(WideVerticalCovers,0,sizeof(WideVerticalCovers));
        if(GPU.VRAMMappingGeneration!=WideFrameMappingVersion)return plan;
        for(u32 i=0;i<2;++i)
        {
            if(!std::any_of(WideRows[i].begin(),WideRows[i].end(),[&](const auto& row){
                return capture&&i==0?row.Enable3D&&row.BGPrio[0]!=~0u:bool(row.Display[3]&2);}))continue;
            CheckWideCoverState(i);
            const auto& engine=i?GPU.GPU2D_B:GPU.GPU2D_A;
            u8* vram;u32 mask;engine.GetBGVRAM(vram,mask);int captures[32];engine.GetCaptureInfo_BG(captures);
            const auto* mapping=i?GPU.VRAMMap_BBG:GPU.VRAMMap_ABG;
            WideTextCoverSource sources[4]{};
            u32 multicolor=0;
            for(u32 bg=1;bg<4;++bg)
            {
                const u32 control=engine.BGCnt[bg];
                if(!(engine.LayerEnable&(1u<<bg))||(WideCoverSnapshots[i].Unstable&(1u<<bg))||
                    !TextBG(engine.DispCnt&7,bg)||(control&0x40)||((control&0x80)&&(engine.DispCnt&(1u<<30))))continue;
                const u32 width=(control&0x4000)?512:256,height=(control&0x8000)?512:256;
                const u32 map=(i?0:((engine.DispCnt>>27)&7)<<16)+((control>>8)&31)*2048;
                const u32 tiles=(i?0:((engine.DispCnt>>24)&7)<<16)+((control>>2)&15)*16384;
                u32 banks=0;bool valid=true;
                const u32 ranges[]{tiles,(control&0x80)?65536u:32768u,map,width*height/32};
                for(u32 r=0;r<4;r+=2)for(u32 p=ranges[r]>>14;p<(ranges[r]+ranges[r+1]+0x3FFF)>>14;++p)
                {const u32 page=p&(mask>>14);banks|=mapping[page];valid=valid&&captures[page]<0;}
                // Physical write notifications cover all nine banks, including
                // CPU access through the smaller BG/OBJ and LCDC aliases.
                for(u32 b=0;b<WideVRAMVersions.size();++b)
                    if((banks&(1u<<b))&&WideVRAMVersions[b]!=WideFrameVRAMVersions[b])valid=false;
                if(!valid)continue;
                const WideTextCoverSource source{vram,mask,GPU.Palette+i*1024,width,height,map,tiles,bool(control&0x80)};
                u32 color;
                if (!source.UniformColor(color)) color = WideTextCoverSource::Transparent;
                sources[bg]=source;
                if (color==WideTextCoverSource::Transparent) multicolor |= 1u<<bg;
                BuildWideTextCoverPolicies(source,WideRows[i].data(),bg,color,0,192,WideHorizontalCovers[i],
                    WideMelon::Rectangular()?WideVerticalCovers[i]:nullptr,[&](int x,int y,bool nativePixel){
                        if(x==0||x==255)return bool((WideCoverOBJRows[i][y]>>(nativePixel?2:0))&(x?2:1));
                        if(y==0||y==191)return bool(WideCoverOBJColumns[i][y==191][x]);
                        return true;
                    });
            }
            if (!i)
                for (int bg=1;bg<4;++bg)
                    if (multicolor&(1u<<bg))
                        BuildWidePatternBands(sources,WideRows[0].data(),bg,BannerPermissions,0,192,WidePatterns);
        }
    }
    if (WideMelon::Rectangular())
        for (size_t y=0; y<WidePatterns.size(); ++y)
            if (!WideRows[0][y].Identity3D) WidePatterns[y]={};
    bool applied=false;
    for(u32 i=0;i<2;++i)for(u32 edge=0;edge<448;++edge)for(u32 side=0;side<2;++side)
    {
        const auto& row=WideRows[i][edge<192?edge:side?191:0];
        const bool canvas=capture&&i==0;
        if((!canvas&&(row.SourceLayer||!(row.Display[3]&2)))||
            (canvas&&(!row.Enable3D||row.BGPrio[0]==~0u))||(WideMelon::Rectangular()&&!row.Identity3D))continue;
        const u32 cover=edge<192?WideHorizontalCovers[i][edge][side]:WideVerticalCovers[i][edge-192][side];
        if(cover){plan.Edges[edge].Current[i*2+side]=cover;applied=true;}
        else if (!capture && i==0 && edge<192 && (WidePatterns[edge].Policy[side]&3)==3)
            plan.Edges[edge].Current[side]=WidePatterns[edge].Policy[side];
    }
    if(applied&&!WideCoverLogged)
    {Platform::Log(Platform::LogLevel::Info,"Vulkan: proved text-background widescreen covers active\n");WideCoverLogged=true;}
    return plan;
}

void VulkanWideScene::ObserveCopyDMA(u32 source,u32 destination,u32 bytes)
{
    const auto copy=GPU.ObserveCaptureCopy(WideCopiedCaptures,source,destination,bytes);
    for(size_t i=0;i<CaptureCopyTracker::Capacity;++i)
        if(!WideCopiedCaptures.Get(i).Generation)WideCaptureProducts.RetainCopy(i,{});
    if(!copy||!WideCapture)return;
    bool bitmapConsumer=false;
    for(const auto* engine:{&GPU.GPU2D_A,&GPU.GPU2D_B})for(u32 bg=2;bg<4;++bg)
    {
        const auto layout=ExtendedBitmapLayout::Decode(engine->BGCnt[bg]);
        bitmapConsumer|=(engine->LayerEnable&(1u<<bg))&&WideBitmap(engine->DispCnt&7,bg,engine->BGCnt[bg])&&
            layout.Width==256&&layout.Height==256;
    }
    const auto token=WideCaptureProducts.Get(copy->Bank);
    if(!bitmapConsumer||!token||!CaptureCopyTracker::IsOpaque(copy->Data))return;
    const auto slot=WideCopiedCaptures.Store(copy->RAMOffset,copy->Data);
    WideCaptureProducts.RetainCopy(slot,token);
}

void VulkanWideScene::ObserveWideCopiedLine(u32 engineIndex,u32 line)
{
    if(!WideCopiedCaptures.HasVRAMLinks())return;
    const auto& engine=engineIndex?GPU.GPU2D_B:GPU.GPU2D_A;
    auto& frame=WideCopiedFrames[engineIndex];
    const std::array<u32,13> presentation{engine.DispCnt,engine.LayerEnable,u32(engine.OBJEnable),engine.BlendCnt,
        engine.EVA,engine.EVB,engine.EVY,engineIndex?GPU.MasterBrightnessB:GPU.MasterBrightnessA,
        engine.BGCnt[0],engine.BGCnt[1],engine.BGCnt[2],engine.BGCnt[3],u32(GPU.ScreenSwap)};
    if(line==0){frame={};frame.Presentation=presentation;}
    if(frame.Proof.Rejected)return;
    const auto reject=[&](){frame.Proof.Rejected=true;};
    if(GPU.VCount!=line||!GPU.ScreensEnabled||!engine.Enabled||engine.ForcedBlank||
        ((engine.DispCnt>>16)&(engineIndex?1u:3u))!=1||
        (!engineIndex&&((engine.DispCnt&8)||GPU.CaptureEnable))||
        (engine.DispCnt&0xE000)||(engine.BlendCnt&0xC0)||presentation!=frame.Presentation)
    {reject();return;}
    std::optional<CaptureCopyTracker::Row> copied;
    for(u32 bg=2;bg<4;++bg)
    {
        if (!(engine.LayerEnable & (1u << bg)) || !WideBitmap(engine.DispCnt & 7, bg, engine.BGCnt[bg])) continue;
        const u32 companions = engine.LayerEnable & ~(1u << bg);
        if (companions & 16u) continue;
        bool textOnly = true;
        for (u32 layer = 0; layer < 4; ++layer)
            if ((companions & (1u << layer)) && !TextBG(engine.DispCnt & 7u, layer)) textOnly = false;
        if (!textOnly) continue;
        const auto layout=ExtendedBitmapLayout::Decode(engine.BGCnt[bg]);const u32 affine=bg-2;
        const BitmapRowSampling sampling{5,layout.Width,layout.Height,layout.MapOffset,
            engine.BGXRefInternal[affine],engine.BGYRefInternal[affine],engine.BGRotA[affine],
            engine.BGRotB[affine],engine.BGRotC[affine],engine.BGRotD[affine],bool(engine.BGCnt[bg]&0x40)};
        const int address=BitmapRowSourceAddress(sampling,engineIndex?0x20000:0x80000);
        if(address<0)continue;
        const u32 map=engineIndex?GPU.VRAMMap_BBG[address>>14]:GPU.VRAMMap_ABG[address>>14];
        copied=WideCopiedCaptures.MatchMapped((engineIndex?0x06200000:0x06000000)+address,address,map,GPU.VRAM,GPU.VRAMMask);
        if(copied){if(frame.Layer!=~0u&&frame.Layer!=bg){reject();return;}
            frame.Layer=bg;frame.TextMask=companions;break;}
    }
    frame.Proof.Observe(line,copied);
    if(copied)WideCaptureProducts.Pin(WideCaptureProducts.GetCopy(copied->Slot));
}

void VulkanWideScene::ApplyCopiedFrame()
{
    for(u32 i=0;i<2;++i)
    {
        auto& frame=WideCopiedFrames[i];
        if(!frame.Proof.Consume()||frame.Layer==~0u||(frame.TextMask && frame.TextRows!=192))continue;
        const auto& record=WideCopiedCaptures.Get(frame.Proof.Slot);
        const auto token=WideCaptureProducts.GetCopy(frame.Proof.Slot);
        if(!record.Generation||record.Generation!=frame.Proof.Generation||!token)continue;
        for(auto& row:WideRows[i])
        {
            row.SourceLayer=frame.Layer;
            row.Display[3]&=~(WideSceneRow::CaptureMask|WideSceneRow::ComposedCapture|WideSceneRow::DeferredCapture);
            row.Display[3]|=s32((token.Slot+1)<<WideSceneRow::CaptureShift);
            if(token.Feedback||!(token.Control&(1u<<24)))row.Display[3]|=WideSceneRow::ComposedCapture;
            if(!WideMelon::Vertical()&&!token.Feedback&&!(token.Control&(1u<<24)))row.Display[3]|=WideSceneRow::DeferredCapture;
        }
        if(!WideCopiedLogged)
        {Platform::Log(Platform::LogLevel::Info,"Vulkan: copied widescreen capture active (complete DMA row proof)\n");WideCopiedLogged=true;}
    }
}

void VulkanWideScene::ObserveCaptureLine(u32 control,u32 line,u32 sourceBAddress)
{
    const auto& engine=GPU.GPU2D_A;
    bool eligible=line==WideDrawLine&&GPU.GPU3D.GetRenderXPos()==0&&!GPU.GPU3D.AbortFrame;
    if(!(control&(1u<<24)))
    {
        u32 kinds=6;
        for(u32 bg=1;bg<4;++bg)if(!TextBG(engine.DispCnt&7,bg))kinds|=2u<<(bg*8);
        eligible=eligible&&engine.Enabled&&!engine.ForcedBlank&&
            !(engine.BGCnt[0]&0x40)&&CanRetainNativeCompositionWideSource(true,false,
                (engine.DispCnt&8)&&(engine.LayerEnable&1),engine.LayerEnable&15,kinds,0);
    }
    // Final LCD postprocessing owns the native center. The expanded raster
    // supplies the perimeter for later bitmap, sprite and direct VRAM readers.
    WideCaptureProducts.Record(control,line,eligible,sourceBAddress);
}

void VulkanWideScene::FinishCapture(const std::optional<VulkanRenderer3D::ExpandedRasterImage>& raster)
{
    if(!WideCaptureProducts.IsActive())return;
    // Unsupported controls and incomplete/unproved rows cannot use GPU margins.
    // Retire their pending history without building a perimeter plan or looking
    // up raster resources. Native guest capture has already followed its path.
    if(!WideCaptureProducts.CanPublish()){WideCaptureProducts.Finish(false);return;}
    const bool usesA=WideCaptureProducts.NeedsSourceA();
    WideFramePlan plan{};
    if(usesA)plan=BuildWideFramePlan(true);
    const bool restart=WideCaptureProducts.NeedsDarkRestartProof();
    const auto sourceB=WideCaptureProducts.SourceB();
    bool valid=(!usesA||(raster.has_value()&&!GPU.GPU3D.AbortFrame))&&
        (!sourceB||(WideCapture&&WideCapture->CanUseFeedback(sourceB)));
    // GL's vertical/rectangular source composition requires a complete perimeter
    // proof. Horizontal captures deliberately retain individually black rows.
    if(usesA&&!(WideCaptureProducts.ActiveControl()&(1u<<24))&&(WideMelon::Vertical()||sourceB))
    {
        const u32 begin=WideMelon::Rectangular()?0:192;
        const u32 end=WideMelon::Vertical()?448:192;
        const u32 first=WideMelon::Vertical()?begin:0;
        for(u32 edge=first;edge<end;++edge)for(u32 side=0;side<2;++side)
        {
            valid=valid&&plan.Edges[edge].Current[side]!=0&&
                (!sourceB||WideMelon::Vertical()||plan.Edges[edge].Captured[side]!=0);
            if(restart)valid=valid&&IsWidePolicyFullyDark(plan.Edges[edge].Current[side])&&
                IsWidePolicyFullyDark(plan.Edges[edge].Captured[side]);
        }
    }
    const auto token=WideCaptureProducts.Finish(valid,WideCapture?WideCapture->GetSlotCount():WideCaptureHistory::Slots);
    if(!token)return;
    const u32 scale=usesA?raster->View.width/WideMelon::Width():WideCapture->GetStorage().Scale;
    if(!WideCapture)
    {
        auto capture=std::make_unique<VulkanWideCapture>(Context,WideCaptureStorage{
            u32(WideMelon::Width()),u32(WideMelon::Height()),scale,
            u32(WideMelon::CaptureOverlap()),u32(WideMelon::VerticalCaptureOverlap())});
        if(capture->Init())WideCapture=std::move(capture);
    }
    if(!WideCapture||!WideCapture->Store(token,plan,raster,sourceB))
    {
        WideCaptureProducts.Invalidate(WideCaptureProducts.ActiveBank(),7);
        Platform::Log(Platform::LogLevel::Error,"Vulkan: auxiliary widescreen capture failed; retaining native capture\n");
    }
    else if(restart&&!WideFeedbackRestartLogged)
    {
        Platform::Log(Platform::LogLevel::Info,"Vulkan: retained widescreen feedback restarted at proved dark perimeter\n");
        WideFeedbackRestartLogged=true;
    }
    else if(token.Feedback&&!WideFeedbackLogged)
    {
        Platform::Log(Platform::LogLevel::Info,"Vulkan: retained widescreen feedback active (mode=%u, source slot=%u, destination slot=%u)\n",
            (token.Control>>29)&3,sourceB.Slot,token.Slot);
        WideFeedbackLogged=true;
    }
    else if(!token.Feedback&&!WideCaptureLogged)
    {
        Platform::Log(Platform::LogLevel::Info,"Vulkan: retained source-A widescreen capture active (%ux%u, %ux raster)\n",
            WideMelon::Width(),WideMelon::Height(),scale);
        WideCaptureLogged=true;
    }
}

void VulkanWideScene::ObserveWideLine(u32 line)
{
    const GPU2D* engines[]{&GPU.GPU2D_A,&GPU.GPU2D_B};
    for(u32 i=0;i<2;++i)
    {
        const auto& engine=*engines[i];auto& row=WideRows[i][line];row={};
        CheckWideCoverState(i);
        if((engine.DispCnt&(1u<<15))||(engine.LayerEnable&16))
        {
            const void* oam=GPU.OAM+i*1024;
            if(!WideOAMValid[i]||WideOBJControl[i]!=engine.DispCnt||std::memcmp(WideOAM[i].data(),oam,1024))
            {
                std::memcpy(WideOAM[i].data(),oam,1024);
                WideOBJProof[i]=WideOBJWindowProof(WideOAM[i].data());WideOAMValid[i]=true;
                WideOBJIdentity[i]=IsWideCaptureOBJLayout(WideOAM[i].data(),engine.DispCnt);
                WideCoverOBJ[i]=WideCoverOBJBounds::Decode(WideOAM[i].data(),engine.DispCnt);
                WideOBJControl[i]=engine.DispCnt;
            }
        }
        LatchWindowScanline(row,engine,WideOBJProof[i]);
        if (!i && (engine.DispCnt&8) && WideMelon::ExtendWindows && WideMelon::Width()>256)
            BannerPermissions[line]=WideBannerPermissions(row,line,[&](int x,int y){
                return WideOBJWindowAtPixel(GPU,engine,WideOAM[i].data(),x,y);
            });
        if(engine.LayerEnable&16)
        {
            const u32 bounds=WideCoverOBJ[i].HorizontalOverlap(line);
            u32 pixels=bounds;
            const int window=WideBannerWindow(row);
            if (bounds && !i && WideMelon::ExtendWindows && WideMelon::Width()>256 &&
                (engine.DispCnt&8) && (engine.LayerEnable&1) && window>=0)
                for (int side=0; side<2; ++side)
                    if ((side || row.WinPos[window*2]==1) && (bounds&(1u<<side)) &&
                        !WideCoverOBJAtPixel(GPU,engine,WideOAM[i].data(),side?255:0,line))
                        pixels &= ~(1u<<side);
            WideCoverOBJRows[i][line]=bounds|(pixels<<2);
            if(WideMelon::Rectangular()&&(line==0||line==191))
                WideCoverOBJColumns[i][line==191]=WideCoverOBJ[i].Columns(line);
        }
        for(u32 bg=0;bg<4;++bg)
        {
            row.BGPrio[bg]=(engine.LayerEnable&(1u<<bg))?engine.BGCnt[bg]&3u:~0u;
            row.BGOffset[bg][0]=engine.BGXPos[bg];row.BGOffset[bg][1]=GPU.VCount+engine.BGYPos[bg];
            row.BGMosaicEnable[bg]=!!(engine.BGCnt[bg]&0x40);
        }
        row.EnableOBJ=!!(engine.LayerEnable&16);row.Enable3D=!i&&!!(engine.DispCnt&8);
        row.BlendCnt=engine.BlendCnt;row.BlendCoef[0]=engine.EVA;row.BlendCoef[1]=engine.EVB;
        row.BlendCoef[2]=engine.EVY;row.BackColor=*reinterpret_cast<const u16*>(GPU.Palette+i*1024);
        const auto display=WideDisplayPresentation(GPU.ScreensEnabled,engine.Enabled,engine.ForcedBlank,i,
            engine.DispCnt,i?GPU.MasterBrightnessB:GPU.MasterBrightnessA);
        std::copy(display.begin(),display.end(),row.Display.begin());
        if(GPU.VCount>=192)row.Display={63,0,0,0};
        const bool live=GPU.VCount<192&&!i&&engine.Enabled&&!engine.ForcedBlank&&((engine.DispCnt>>16)&3)==1&&
            (engine.DispCnt&8)&&(engine.LayerEnable&1);
        row.Display[3]=(GPU.ScreenSwap?1:0)|(live?2:0);
        row.Identity3D=GPU.GPU3D.GetRenderXPos()==0&&!(engine.BGCnt[0]&0x40);
        if(!live&&row.Display[0]<0&&engine.Enabled&&!engine.ForcedBlank&&GPU.VCount<192)
        {
            WideCaptureHistory::Token token;
            if(!i&&((engine.DispCnt>>16)&3)==2)
            {
                const u32 bank=(engine.DispCnt>>18)&3;
                if(GPU.VRAMMap_LCDC&(1u<<bank))token=WideCaptureProducts.Get(bank,true);
                if(token)row.Display[3]|=WideSceneRow::DirectVRAM;
            }
            else if(((engine.DispCnt>>16)&1)==1)
            {
                token=FindWideBG(GPU,engine,WideCaptureProducts,row.SourceLayer);
                if(!token){token=FindWideOBJ(GPU,engine,WideCaptureProducts,WideOBJIdentity[i]);if(token)row.SourceLayer=4;}
            }
            if(token)
            {
                WideCaptureProducts.Pin(token);
                row.Display[3]|=s32((token.Slot+1)<<WideSceneRow::CaptureShift);
                if(token.Feedback||!(token.Control&(1u<<24)))row.Display[3]|=WideSceneRow::ComposedCapture;
                if(!WideMelon::Vertical()&&!token.Feedback&&!(token.Control&(1u<<24)))
                    row.Display[3]|=WideSceneRow::DeferredCapture;
            }
        }
        ObserveWideCopiedLine(i,line);
    }
    if(WideObservedRows==line&&GPU.VCount==line)++WideObservedRows;
    else if(WideObservedRows!=line+1)for(auto& snapshot:WideCoverSnapshots)snapshot.Unstable=15;
}

void VulkanWideScene::Present(u32 slot,const std::optional<VulkanRenderer3D::ExpandedRasterImage>& raster,u32 width,
                              VkDescriptorBufferInfo native,const void* top,const void* bottom)
{
    WideFrameReady[slot]=false;
    const u32 scale=width/256;
    if(!WidePresentation||WidePresentation->Width()!=WideMelon::Width()*scale||
        WidePresentation->Height()!=WideMelon::Height()*scale||
        WidePresentation->HorizontalOverlap()!=u32(WideMelon::CaptureOverlap())||
        WidePresentation->VerticalOverlap()!=u32(WideMelon::VerticalCaptureOverlap()))
    {
        if (WidePresentation) vkDeviceWaitIdle(Context.GetDevice());
        WidePresentation.reset();WideFrameReady={};
        auto wide=std::make_unique<VulkanWidePresentation>(Context,
            VkExtent2D{u32(WideMelon::Width()),u32(WideMelon::Height())},scale,
            WideMelon::CaptureOverlap(),WideMelon::VerticalCaptureOverlap());
        if(!wide->Init())
        {
            WidePresentationFailed=true;
            Platform::Log(Platform::LogLevel::Error,"Vulkan: expanded scene initialization failed\n");
            return;
        }
        WidePresentation=std::move(wide);
    }
    const auto plan=BuildWideFramePlan(false);
    const u32 targets=(WideMelon::WidenDisplay(0)?1u:0u)|(WideMelon::WidenDisplay(1)?2u:0u);
    VulkanWideCaptureSource captures;
    if(WideCapture&&std::any_of(plan.Display.begin(),plan.Display.end(),[](const auto& row){return row[3]&WideSceneRow::CaptureMask;}))
        captures=WideCapture->GetSource();
    const bool patterned = WideMelon::ExtendWindows && WideMelon::Width()>256 && WideCoversReady && WideObservedRows==192 &&
        std::any_of(WidePatterns.begin(),WidePatterns.end(),[](const auto& row){return row.Policy[0] || row.Policy[1];});
    WideFrameReady[slot]=WidePresentation->Render(slot,plan,raster,native,top,bottom,targets,captures,
        patterned ? &WidePatterns : nullptr);
    WidePresentationFailed=!WideFrameReady[slot];
    if(WideFrameReady[slot]&&captures.Pixels.buffer)
    {
        // Report only consumers in a successfully submitted scene, not merely
        // enabled settings or a source product that was never displayed.
        u32 consumers=0;
        for(u32 engine=0;engine<2;++engine)for(const auto& row:WideRows[engine])
            if((targets&(1u<<((row.Display[3]&1)?engine:engine^1u)))&&
                (row.Display[3]&WideSceneRow::CaptureMask))
                consumers|=(row.Display[3]&WideSceneRow::DirectVRAM)?4u:row.SourceLayer==4?2u:1u;
        const u32 first=consumers&~WideCaptureConsumersLogged;
        if(first)
        {
            Platform::Log(Platform::LogLevel::Info,"Vulkan: retained widescreen consumers active (BG=%u OBJ=%u VRAM=%u)\n",
                !!(first&1),!!(first&2),!!(first&4));
            WideCaptureConsumersLogged|=first;
        }
    }
    if(WideFrameReady[slot]&&!WideFrameLogged)
    {
        Platform::Log(Platform::LogLevel::Info,"Vulkan: experimental live expanded scene active (%ux%u)\n",
            WidePresentation->Width(),WidePresentation->Height());
        WideFrameLogged=true;
    }
    if(!WideFrameReady[slot])Platform::Log(Platform::LogLevel::Error,"Vulkan: expanded scene composition failed\n");
}

bool VulkanWideScene::GetWindowPixels(u32 slot,std::vector<Vulkan::WindowPixels>& sources) const
{
    if (!Ready(slot)) return false;
    const auto buffer=WidePresentation->GetOutput(slot);
    const u32 width=WidePresentation->Width(),height=WidePresentation->Height();
    const u32 scale=width/WideMelon::Width();
    const u32 offset=(height-192*scale)/2*width+(width-256*scale)/2;
    for (u32 screen=0;screen<2;++screen)
    {
        const bool wide=WideMelon::WidenDisplay(screen);
        sources.push_back({buffer,nullptr,wide?width:256*scale,wide?height:192*scale,
            screen*width*height+(wide?0:offset),width});
    }
    return true;
}

bool VulkanWideScene::GetFramebuffers(u32 slot,void** top,void** bottom,int& width,int& height)
{
    if (!Ready(slot)) return false;
    width=WidePresentation->Width();
    height=WidePresentation->Height();
    return WidePresentation->GetFramebuffers(slot,top,bottom);
}
}
