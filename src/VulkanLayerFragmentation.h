// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "GPU.h"
#include "RendererSettings.h"
#include "VulkanBitmapLayer.h"
#include "WideCoverOBJ.h"
#include <algorithm>
#include <bitset>
#include <cstring>

namespace melonDS
{
class VulkanLayerFragmentation
{
public:
    using FragmentPolicy=RendererSettings::WholeScene2DFragmentationFallback;
    using Mode=RendererSettings::WholeScene2DScaleMode;
    enum class Route : u8 { Reconstruct, Final, Current };
    struct Transition { u32 Start; Route To; };

    void SetPolicy(FragmentPolicy policy,Mode mode)
    {
        if (policy!=SlowdownPolicy || mode!=SceneMode) Clear();
        SlowdownPolicy=policy;SceneMode=mode;
    }
    void Clear() { Engines={}; ClearWrites(); }
    bool Active() const { return SlowdownPolicy!=FragmentPolicy::Off; }
    Route GetRoute(u32 engine) const { return Engines[engine].Selected; }
    void RecordWrite(u32 bank,u32 offset,u32 bytes)
    {
        if (!Active() || !bytes || bank>=Writes.size()) return;
        for (u32 at=offset>>9;at<=(offset+bytes-1)>>9;++at) Writes[bank].set(at&255u);
        HasWrites=true;
    }
    void ClearWrites() { if (HasWrites) { Writes={}; HasWrites=false; } }

    std::optional<Transition> Observe(const GPU& GPU,u32 line,const GPU2D& engine)
    {
        auto& state=Engines[engine.Num];
        const u32 display=engine.DispCnt;
        const u32 layers=engine.LayerEnable | (u32(engine.Enabled)<<8) | (u32(engine.ForcedBlank)<<9);
        const u32 effects=engine.EVA|(engine.EVB<<8)|(engine.EVY<<16);
        bool boundary=((display^state.Display)&0x7F00E00F) || layers!=state.Layers ||
            engine.BlendCnt!=state.Blend || effects!=state.Effects;
        bool bitmap=false, changedSource=false, streamable=false;
        const auto* palette=GPU.Palette+engine.Num*0x400;
        const bool paletteChanged=std::memcmp(state.Palette.data()+1,palette+2,sizeof(state.Palette)-2)!=0;
        if(paletteChanged)std::memcpy(state.Palette.data(),palette,sizeof(state.Palette));
        const u32* mappings=engine.Num?GPU.VRAMMap_BBG:GPU.VRAMMap_ABG;
        const u32 mapSize=engine.Num?0x20000:0x80000;
        // Physical writes report value changes. Compare only blocks that feed an
        // active source in this engine, before software flattens and clears VRAM.
        const auto changedRange=[&](u32 start,u32 length){
            for(u32 pos=0;pos<length;pos+=512) {
                const u32 address=(start+pos)&(mapSize-1);
                u32 banks=mappings[address>>14];
                while(banks) {
                    const u32 bank=__builtin_ctz(banks);banks&=banks-1;
                    if(Writes[bank].test((address&GPU.VRAMMask[bank])>>9))return true;
                }
            }
            return false;
        };
        for(u32 bg=0;bg<4;++bg) {
            const u16 diff=engine.BGCnt[bg]^state.Background[bg];
            boundary|=diff!=0;
            state.Background[bg]=engine.BGCnt[bg];
            if (!HasWrites && !paletteChanged && SlowdownPolicy!=FragmentPolicy::AutoCurrentForBitmap)continue;
            const auto source=DescribeBitmapLayer(engine,bg);
            if(!source)continue;
            const auto& layout=source->Layout;
            if (paletteChanged && (source->Tiled ? source->Tiled->PalOffset==0 : !(source->Control&4)))boundary=true;
            if(!source->Tiled) {
                bitmap|=layout.Width>=256 && layout.Height>=192;
                if(HasWrites && changedRange(layout.MapOffset,layout.Width*layout.Height*((source->Control&4)?2u:1u))) {
                    changedSource=true;
                    const u32 rot=bg-2;
                    const BitmapRowSampling sampling{(source->Control&4)?5u:4u,layout.Width,layout.Height,layout.MapOffset,
                        engine.BGXRefInternal[rot],engine.BGYRefInternal[rot],engine.BGRotA[rot],engine.BGRotB[rot],
                        engine.BGRotC[rot],engine.BGRotD[rot],bool(engine.BGCnt[bg]&64)};
                    streamable=engine.LayerEnable==(1u<<bg) && !GPU.CaptureEnable &&
                        BitmapRowSourceAddress(sampling,mapSize)>=0;
                }
            }
            else if(HasWrites) {
                const auto& tile=*source->Tiled;
                changedSource|=changedRange(tile.MapOffset,tile.Width*tile.Height/64*(tile.Type==2?1:2)) ||
                    changedRange(tile.TileOffset,tile.Type==2?16384:tile.Type==0?32768:65536);
            }
        }
        const bool partial=line && state.Valid && (boundary || (changedSource&&!streamable));
        if(line==0) {
            state.RangeStart=0;
            state.Partial=0;
            if(state.FinalHold) --state.FinalHold;
            if(state.CurrentHold) --state.CurrentHold;
        }
        else if(partial)++state.Partial;
        state.Valid=true;state.Display=display;state.Layers=layers;state.Blend=engine.BlendCnt;state.Effects=effects;
        if (SlowdownPolicy==FragmentPolicy::AutoCurrentForBitmap && !bitmap &&
            engine.LayerEnable==16 && engine.OBJEnable && (state.Partial>=8 || state.CurrentHold)) {
            const auto bounds=WideCoverOBJBounds::Decode(reinterpret_cast<const u16*>(GPU.OAM)+engine.Num*512,display);
            int x0=256,y0=192,x1=0,y1=0,area=0;
            for(u32 i=0;i<bounds.Count;++i) {
                const auto& rect=bounds.Rectangles[i];
                const int l=std::max(0,rect.X),t=std::max(0,rect.Y),r=std::min(256,rect.X+rect.Width),b=std::min(192,rect.Y+rect.Height);
                if(r<=l||b<=t)continue;
                x0=std::min(x0,l);y0=std::min(y0,t);x1=std::max(x1,r);y1=std::max(y1,b);area+=(r-l)*(b-t);
            }
            bitmap=(x1-x0>=240 && y1-y0>=176) || area>=256*192*3/4;
        }
        bitmap&=engine.Enabled && !engine.ForcedBlank && ((display>>16)&(engine.Num?1:3))==1 &&
            (engine.Num || !(display&8) || !(layers&1));
        if(SceneMode==RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale &&
           SlowdownPolicy!=FragmentPolicy::AutoCurrentForBitmap && state.Partial>=8)state.FinalHold=13;
        if((SlowdownPolicy==FragmentPolicy::CurrentForSevere && state.Partial>=64) ||
           (SlowdownPolicy==FragmentPolicy::AutoCurrentForBitmap && bitmap && state.Partial>=8))state.CurrentHold=13;
        const auto prior=state.Selected;
        const bool current=state.CurrentHold && (SlowdownPolicy!=FragmentPolicy::AutoCurrentForBitmap || bitmap);
        state.Selected=current ? Route::Current : state.FinalHold ? Route::Final : Route::Reconstruct;
        if (!partial) return {};
        const u32 first=state.RangeStart;
        state.RangeStart=line;
        if (prior!=state.Selected && state.Selected!=Route::Reconstruct) return Transition{first,state.Selected};
        return {};
    }

private:
    struct EngineState
    {
        std::array<u16,4> Background{};
        std::array<u16,256> Palette{};
        u32 Display=0, Layers=0, Blend=0, Effects=0;
        u32 Partial=0, RangeStart=0, FinalHold=0, CurrentHold=0;
        bool Valid=false;
        Route Selected=Route::Reconstruct;
    };
    FragmentPolicy SlowdownPolicy=FragmentPolicy::Off;
    Mode SceneMode{};
    std::array<EngineState,2> Engines{};
    std::array<std::bitset<256>,9> Writes{};
    bool HasWrites=false;
};
}
