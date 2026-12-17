// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdio>
#include <cstring>
#include <memory>

#include "CaptureCopyTracker.h"
#include "CaptureCrossfade.h"
#include "CapturePresentation.h"
#include "DisplayCaptureLayout.h"
#include "EngineAPresentation.h"
#include "GPU_Soft.h"
#include "GPU_ColorOp.h"
#include "NDS.h"

namespace
{

using namespace melonDS;

// Exercise the native capture path without a GPU device or shader cache.
class CaptureTestRenderer final : public SoftRenderer
{
public:
    explicit CaptureTestRenderer(NDS& nds) : SoftRenderer(nds, true)
    {
        CapturePresentationFullPrecision = true;
    }
    using SoftRenderer::SetCaptureLayers;
    using SoftRenderer::PrepareEngineALayerOperands;
};

void CaptureFrame(NDS& nds, u32 control)
{
    auto& gpu = nds.GPU;
    auto& renderer = gpu.GetRenderer();
    gpu.CaptureCnt = control | (1u << 31);
    gpu.StartScanline(0);
    nds.CancelEvent(Event_LCD);
    for (u32 line = 0; line < 192; ++line)
    {
        gpu.VCount = line;
        renderer.DrawScanline(line);
    }
    gpu.StartScanline(192);
    nds.CancelEvent(Event_LCD);
}

u32 ReadFramePixel(Renderer& renderer, u32 line, bool top)
{
    renderer.SwapBuffers();
    void* topPixels;
    void* bottomPixels;
    renderer.GetFramebuffers(&topPixels, &bottomPixels);
    return static_cast<const u32*>(top ? topPixels : bottomPixels)[line * 256];
}

bool Check(bool result, const char* message)
{
    if (!result)
        std::fprintf(stderr, "Native capture: %s\n", message);
    return result;
}

bool TestSharedCapturePolicy()
{
    using namespace CapturePresentation;
    // Compare the old GL bitmap gate and the shared intent for the two
    // possible foreground layers, every target pair and limiting weights.
    for (u32 bits = 0; bits < 0x4000; ++bits)
    for (u32 eva : {0u, 8u, 16u})
    for (u32 evb : {0u, 8u, 16u})
    {
        const u32 mode = (bits >> 6) & 3;
        const bool alpha = mode == 1 && (eva != 16 || evb != 0);
        const bool bitmap = alpha && (bits & 4) && (bits & 0x2000);
        const bool sprite = alpha && (bits & 16) && (bits & 0x2400);
        if (!Check((ClassifyEffect(4, 32, bits, eva, evb, 8) == Effect::Blend) == bitmap &&
                   (ClassifyEffect(16, 36, bits, eva, evb, 8) == Effect::Blend) == sprite,
                   "bitmap and foreground blend classification")) return false;
    }
    if (!Check(!MasterActive(0x4000) && !MasterActive(0x8000) && !MasterActive(31) &&
               MasterActive(0x4001) && MasterActive(0x801f) &&
               !MosaicActive(true,0,0) && MosaicActive(true,0,1) &&
               ClassifyEffect(4,32,0x84,0,0,0) == Effect::None &&
               ClassifyEffect(4,32,0x84,0,0,1) == Effect::Brightness &&
               ClassifyEffect(64,4,0x400,16,0,0) == Effect::Blend &&
               ClassifyEffect(128,4,0x400,8,8,0) == Effect::Blend &&
               ClassifyEffect(0xd0,4,0x400,8,8,0) == Effect::None,
               "inactive controls, brightness and forced alpha")) return false;

    for (u32 mode = 0; mode < 4; ++mode)
    for (u32 a = 0; a < 32; ++a)
    for (u32 b = 0; b < 32; ++b)
    {
        const u32 control = (mode << 29) | (3u << 20) | (b << 8) | a;
        const auto sources = DisplayCaptureLayout::DecodeSources(control);
        const bool onlyA = mode == 0 || (mode >= 2 && a && !b);
        const bool full = mode == 0 || (mode >= 2 && a >= 16 && !b);
        if (!Check(sources.ReadsA() == (mode != 1) &&
                   sources.ReadsB() == (mode != 0) &&
                   sources.UsesA() == (mode == 0 || (mode >= 2 && a)) &&
                   DisplayCaptureLayout::IsFullCompositeAOnly(control | (1u << 18)) == onlyA &&
                   !DisplayCaptureLayout::IsFullCompositeAOnly(control | (1u << 24)) &&
                   DisplayCaptureLayout::IsFullSourceAOnly(control | (1u << 24)) == onlyA &&
                   sources.UsesB() == (mode == 1 || (mode >= 2 && b)) &&
                   DisplayCaptureLayout::IsFullSourceAOnly(control) == onlyA &&
                   DisplayCaptureLayout::IsFullSceneA(control) == full &&
                   !DisplayCaptureLayout::IsFullSceneA(control | (1u << 18)) &&
                   !DisplayCaptureLayout::IsFullSceneA(control | (1u << 24)),
                   "capture mode, coefficients and authority")) return false;
        if (full && mode >= 2)
            for (u32 c = 0; c < 32; ++c)
            {
                const u16 pixel = 0x8000 | (c * 0x421);
                if (!Check(BlendCaptureColor(pixel, 0xffff, sources.EVA, sources.EVB) == pixel,
                           "saturated opaque source A is unchanged")) return false;
            }
    }
    return Check(BlendCaptureColor(0x1234,0xffff,16,0) != 0x1234 &&
                 BlendCaptureColor(0xffff,0x1234,0,16) != 0x1234,
                 "a zero weight on the other input does not prove transparent RGB identity");
}

bool TestCaptureReaders()
{
    using namespace CapturePresentation;
    const auto none = Effect::None, blend = Effect::Blend, bright = Effect::Brightness;
    if (!Check(Select(false,none,none,false,false) == Product::Complete &&
               Select(false,bright,none,false,false) == Product::Native &&
               Select(true,bright,bright,false,false) == Product::BackgroundWithUI &&
               Select(true,none,blend,false,false) == Product::Native &&
               Select(true,none,blend,false,true) == Product::Endpoints &&
               Select(true,none,none,true,true) == Product::Endpoints &&
               Select(true,none,none,true,false) == Product::Native &&
               AboveBitmap(4,2,2,2) && !AboveBitmap(3,2,2,2) && AboveBitmap(1,2,2,2),
               "ownership, endpoint capability and priority ties")) return false;
    for (u32 y = 0; y < 192; ++y)
    {
        if (!Check(IdentityBitmapRow(y,0,y*256,256,0,0,256,false) &&
                   !IdentityBitmapRow(y,1,y*256,256,0,0,256,false) &&
                   !IdentityBitmapRow(y,0,y*256,256,0,0,256,true) &&
                   !IdentityBitmapRow(y,0,y*256,256,1,0,256,false) &&
                   !IdentityBitmapRow(y,0,y*256+256,256,0,0,256,false),
                   "fixed-point bitmap reader")) return false;
        u32 mask = 0;
        for (int x : {192, 64, 0, 64})
            mask |= IdentityOBJSpan(x,y,64,y*512+x*2);
        if (!Check(mask != ~0u && (mask | IdentityOBJSpan(128,y,64,y*512+256)) == ~0u &&
                   !IdentityOBJSpan(128,y,64,y*512) && !IdentityOBJSpan(-8,y,64,0),
                   "duplicates do not fill a hole, tile order is immaterial")) return false;
    }
    return true;
}

bool TestCaptureCrossfade()
{
    // Synthetic direct capture, unrelated data on either side of the RAM
    // bitmap, and an LCDC reader that ignores changes to bit 15.
    constexpr u32 count = CaptureCrossfade::Pixels, offset = 1028;
    std::vector<u16> source(count), bitmap(count), display(count);
    std::vector<u8> ram(CaptureCrossfade::Bytes + offset + 20);
    u32 seed = 1234;
    for (u32 i = 0; i < count; ++i)
    {
        seed = seed * 1664525 + 1013904223;
        source[i] = u16(seed >> 16);
        bitmap[i] = u16(seed);
    }
    std::memcpy(ram.data() + offset, bitmap.data(), CaptureCrossfade::Bytes);
    const auto mix = [&](u32 i, u32 k) {
        u16 rgb = 0;
        for (u32 shift : {0u, 5u, 10u})
        {
            const u32 a = (source[i] >> shift) & 31, b = (bitmap[i] >> shift) & 31;
            rgb |= ((a * (32-k) + b * k) / 32) << shift;
        }
        return rgb;
    };
    CaptureCrossfade fade;
    for (auto reason : {CaptureSync::Bulk, CaptureSync::Reallocate, CaptureSync::Read})
    {
        fade.Capture(1, 0, 3, 1u << 24);
        fade.Displayed(1, 1);
        fade.OnSync(1, 0, 3, true, reason != CaptureSync::Read, reason, nullptr);
        if (!Check(!fade.Armed() && fade.Displaying() == (reason == CaptureSync::Read),
                   "non-write sync must not arm the transition")) return false;
    }
    const auto begin = [&] {
        fade.Capture(1, 0, 3, 1u << 24);
        fade.Displayed(1, 1);
        fade.OnSync(1, 0, 3, true, true, CaptureSync::BeforeWrite, reinterpret_cast<const u8*>(source.data()));
        for (u32 i = 0; i < count; ++i) display[i] = mix(i, 3);
    };
    const auto observe = [&](int lcd = 1) {
        return fade.Observe(1, lcd, [&](u32 y) { return &display[y * 256]; }, ram.data(), ram.size());
    };
    begin();
    auto first = observe();
    if (!Check(first && first->First && first->Initial == 3, "prove initial CPU blend")) return false;
    const auto before = ram;
    std::fill(ram.begin(), ram.end(), 0);
    // The CPU catches scanout inside one row. The prefix and suffix of
    // that row come from different steps, as do the rows on either side.
    const auto weight = [](u32 i) { return (i < 7680 || (i >= 7856 && i < 7936)) ? 3u : 6u; };
    for (u32 i = 0; i < count; ++i) display[i] = mix(i, weight(i)) | 0x8000;
    const auto split = observe();
    if (!Check(split && !split->First, "cached endpoints survive RAM reuse")) return false;
    for (u32 i = 0; i < count; ++i)
    {
        u32 phase = 0;
        for (u32 cut : split->Cuts) phase += i >= cut;
        const u32 k = (phase & 1) ? split->Alternate : split->Initial;
        if (!Check(mix(i, k) == (display[i] & 0x7fff), "preserve sub-row blend changes")) return false;
    }
    for (u32 step : {32u, 32u, 17u, 8u, 0u})
    {
        for (u32 i = 0; i < count; ++i) display[i] = mix(i, step);
        if (!Check(observe().has_value(), "repeated endpoint and reverse fade")) return false;
    }
    display[12203] ^= 1;
    if (!Check(!observe() && !fade.Watching(), "one changed overlay pixel retires the fade")) return false;
    begin();
    if (!Check(!observe(), "unavailable bitmap keeps ordinary scaling")) return false;
    ram = before;
    begin();
    display.back() ^= 1;
    if (!Check(!observe(), "reject an almost matching bitmap")) return false;
    begin();
    if (!Check(!observe(0), "screen change rejects old image")) return false;
    begin();
    fade.Reset();
    if (!Check(!observe(), "reset discards old endpoints")) return false;
    begin();
    fade.Capture(1, 0, 3, (2u << 29) | (1u << 24));
    return Check(!fade.Watching() && !observe() && ram == before, "blended recapture and read-only guest RAM");
}

bool TestRemappedCaptureView()
{
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    const auto sample = [&]() {
        auto dirty = gpu.VRAMDirty_ABG.DeriveState(gpu.VRAMMap_ABG, gpu);
        gpu.MakeVRAMFlat_ABGCoherent(dirty);
        return gpu.VRAMFlat_ABG[0x20000];
    };
    gpu.MapVRAM_CD(2, 0x89);
    gpu.WriteVRAM_ABG<u8>(0x20000, 0x11);
    if (!Check(sample() == 0x11, "initial main bitmap")) return false;
    // The main BG is disabled while the sub engine reads new bank C data.
    // No main scanline observes the intermediate mapping.
    gpu.MapVRAM_CD(2, 0x84);
    gpu.WriteVRAM_BBG<u8>(0, 0x42);
    auto dirty = gpu.VRAMDirty_BBG.DeriveState(gpu.VRAMMap_BBG, gpu);
    gpu.MakeVRAMFlat_BBGCoherent(dirty);
    if (!Check(gpu.VRAMFlat_BBG[0] == 0x42, "sub bitmap consumed bank changes")) return false;
    gpu.MapVRAM_CD(2, 0x89);
    return Check(sample() == 0x42, "returning main bitmap must refresh after remap");
}

bool TestSmallBankSourceDependencies()
{
    struct Observer final : SoftRenderer
    {
        struct Write { u32 Bank, Offset, Bytes; bool Changed; };
        std::vector<Write> Writes;
        explicit Observer(NDS& nds):SoftRenderer(nds,true){}
        void NotifyVRAMWrite(u32 bank,u32 offset,u32 bytes,bool changed) override
        {
            Writes.push_back({bank,offset,bytes,changed});
            SoftRenderer::NotifyVRAMWrite(bank,offset,bytes,changed);
        }
    };
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<Observer>(*nds));
    auto& observer=static_cast<Observer&>(gpu.GetRenderer());
    const auto map=[&](u32 bank,u8 mode){
        if(bank<2)gpu.MapVRAM_AB(bank,mode);else if(bank<4)gpu.MapVRAM_CD(bank,mode);
        else if(bank==4)gpu.MapVRAM_E(bank,mode);else if(bank<7)gpu.MapVRAM_FG(bank,mode);
        else if(bank==7)gpu.MapVRAM_H(bank,mode);else gpu.MapVRAM_I(bank,mode);
    };
    // Epoch changes are API-independent and retain remap/restore events even
    // when end-of-row VRAMCNT bytes happen to match the initial snapshot.
    for(u32 bank=0;bank<9;++bank)
    {
        auto generation=gpu.VRAMMappingGeneration;map(bank,0x80);
        if(!Check(gpu.VRAMMappingGeneration==generation+1,"mapping generation misses a bank"))return false;
        generation=gpu.VRAMMappingGeneration;map(bank,0x80);
        if(!Check(gpu.VRAMMappingGeneration==generation,"identical mapping write changes source epoch"))return false;
        map(bank,0);map(bank,0x80);
        if(!Check(gpu.VRAMMappingGeneration==generation+2,"remap/restore must retain both dependency changes"))return false;
    }
    const u32 lcdc[]{0x06880000,0x06890000,0x06894000,0x06898000,0x068A0000};
    for(u32 bank=4;bank<9;++bank)
    {
        observer.Writes.clear();const u32 offset=gpu.VRAMMask[bank]-1;
        gpu.WriteVRAM_LCDC<u16>(lcdc[bank-4]+offset,0x7351);
        gpu.WriteVRAM_LCDC<u16>(lcdc[bank-4]+offset,0x7351);
        if(!Check(observer.Writes.size()==2&&observer.Writes[0].Bank==bank&&
            observer.Writes[0].Offset==offset&&observer.Writes[0].Bytes==2&&
            observer.Writes[0].Changed&&!observer.Writes[1].Changed,"small-bank LCDC writes lose offset/change provenance"))return false;
        map(bank,0);gpu.WriteVRAM_LCDC<u16>(lcdc[bank-4]+offset,0x1234);
        if(!Check(observer.Writes.size()==2,"unmapped LCDC write incorrectly notifies a source change"))return false;
        const u8 bgMode=bank==5||bank==6?0x91:0x81;
        map(bank,bgMode);observer.Writes.clear();
        const u32 bgAddress=bank==5||bank==6?0x10002:bank==8?0x8002:2;
        if(bank<7)gpu.WriteVRAM_ABG<u16>(bgAddress,0x3517);else gpu.WriteVRAM_BBG<u16>(bgAddress,0x3517);
        bool found=false;for(const auto& w:observer.Writes)found|=w.Bank==bank&&w.Offset==2&&w.Bytes==2;
        if(!Check(found&&*reinterpret_cast<u16*>(gpu.VRAM[bank]+2)==0x3517,"small-bank BG write/mirror misses dependency notification"))return false;
        if(bank!=7)
        {
            map(bank,bank==5||bank==6?0x92:0x82);observer.Writes.clear();
            if(bank<7)gpu.WriteVRAM_AOBJ<u32>(bank==5||bank==6?0x10004:4,0x12345678);
            else gpu.WriteVRAM_BOBJ<u32>(4,0x12345678);
            found=false;for(const auto& w:observer.Writes)found|=w.Bank==bank&&w.Offset==4&&w.Bytes==4;
            if(!Check(found&&*reinterpret_cast<u32*>(gpu.VRAM[bank]+4)==0x12345678,"small-bank OBJ alias misses dependency notification"))return false;
        }
        map(bank,0);
    }
    gpu.MapVRAM_FG(5,0x81);gpu.MapVRAM_FG(6,0x81);observer.Writes.clear();
    gpu.WriteVRAM_ABG<u16>(2,0x2468);u32 banks=0;
    for(const auto& w:observer.Writes)banks|=1u<<w.Bank;
    if(!Check(banks==((1u<<5)|(1u<<6))&&gpu.ReadVRAM_ABG<u16>(2)==0x2468,
        "aliased BG writes must notify both physical sources without changing OR-read semantics"))return false;
    auto generation=gpu.VRAMMappingGeneration;gpu.Reset();
    return Check(gpu.VRAMMappingGeneration==generation+1,"cache reconstruction must retire source mapping proofs");
}

bool TestLayerRecording()
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<CaptureTestRenderer>(*nds));
    auto& renderer=static_cast<CaptureTestRenderer&>(gpu.GetRenderer());
    gpu.ScreensEnabled=true;gpu.ScreenSwap=true;gpu.GPU2D_B.Enabled=true;
    gpu.MapVRAM_CD(2,0x84);
    auto& engine=gpu.GPU2D_B;engine.DispCnt=(1u<<16)|5;engine.LayerEnable=12;
    engine.BGCnt[2]=0x4085;engine.BGCnt[3]=0x4486;
    for(u32 i=0;i<2;++i){engine.BGRotA[i]=256;engine.BGRotB[i]=engine.BGRotC[i]=engine.BGRotD[i]=0;
        engine.BGXRefInternal[i]=engine.BGYRefInternal[i]=0;}
    engine.BlendCnt=4|(8<<8)|(1<<6);engine.EVA=engine.EVB=8;
    auto* bg2=reinterpret_cast<u16*>(gpu.VRAM_C);
    auto* bg3=reinterpret_cast<u16*>(gpu.VRAM_C+0x10000);
    for(u32 x=0;x<256;++x){bg2[x]=x%2?0:0x801F;bg3[x]=x%3?0x83E0:0;}
    gpu.VRAMDirty[2][0]=true;
    gpu.VRAMDirty[2][4]=true;
    const std::vector<u8> guest(gpu.VRAM_C,gpu.VRAM_C+0x20000);
    void *top,*bottom;
    gpu.VCount=0;renderer.DrawSprites(0);renderer.DrawScanline(0);renderer.SwapBuffers();renderer.GetFramebuffers(&top,&bottom);
    const std::vector<u32> baseline(static_cast<u32*>(bottom),static_cast<u32*>(bottom)+256);
    std::array<DisplayCaptureLayerPixel,256> pixels{};
    renderer.SetCaptureLayers(1,pixels.data());renderer.DrawScanline(0);renderer.SetCaptureLayers(1,nullptr);
    renderer.SwapBuffers();renderer.GetFramebuffers(&top,&bottom);
    bool ok=Check(std::equal(baseline.begin(),baseline.end(),static_cast<u32*>(bottom)),"layer recording preserves native framebuffer")&&
        Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_C),"layer recording preserves guest VRAM");
    for(u32 x=0;x<256;++x)
        ok&=Check(pixels[x].BG[2]==(x%2?0u:0x0400003Eu)&&pixels[x].BG[3]==(x%3?0x08003E00u:0u),
                  "layer recording retains hidden backgrounds and transparent holes independently");
    const auto unmasked=pixels;
    engine.DispCnt|=1u<<13;engine.Win0Active=1;engine.Win0Coords[0]=64;engine.Win0Coords[1]=192;
    engine.WinCnt[0]=0;engine.WinCnt[2]=0x3F;
    renderer.DrawScanline(0);renderer.SwapBuffers();renderer.GetFramebuffers(&top,&bottom);
    const std::vector<u32> windowed(static_cast<u32*>(bottom),static_cast<u32*>(bottom)+256);
    engine.Win0Active=1;
    renderer.SetCaptureLayers(1,pixels.data());renderer.DrawScanline(0);renderer.SetCaptureLayers(1,nullptr);
    for(u32 x=0;x<256;++x)for(u32 bg:{2u,3u})
        ok&=Check(pixels[x].BG[bg]==(x>=64&&x<192?0u:unmasked[x].BG[bg]),
            "windowed operand production preserves transparent holes and hidden-layer masking");
    engine.Win0Active=1;
    renderer.SetCaptureLayers(1,pixels.data(),true);renderer.DrawScanline(0);renderer.SetCaptureLayers(1,nullptr);
    renderer.SwapBuffers();renderer.GetFramebuffers(&top,&bottom);
    ok&=Check(std::equal(windowed.begin(),windowed.end(),static_cast<u32*>(bottom)),
        "unwindowed observation preserves native windowed display");
    ok&=Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_C),"unwindowed observation preserves guest VRAM");
    for(u32 x=0;x<256;++x)
        ok&=Check(pixels[x].BG[2]==unmasked[x].BG[2]&&pixels[x].BG[3]==unmasked[x].BG[3]&&
            (pixels[x].WindowPriority&63u)==(x>=64&&x<192?0u:63u),
            "unwindowed operands retain hidden colors and authoritative native window permissions");
    gpu.MapVRAM_CD(3,0x84);std::memset(gpu.VRAM_D,0x11,32);gpu.VRAMDirty[3][0]=true;
    reinterpret_cast<u16*>(gpu.Palette+0x600)[1]=0x001F;
    auto* oam=reinterpret_cast<u16*>(gpu.OAM+0x400);
    for(u32 i=0;i<128;++i)oam[i*4]=0x0200;
    oam[0]=0;oam[1]=60;oam[2]=2u<<10;
    engine.DispCnt|=1u<<12;engine.LayerEnable|=16;engine.OBJEnable=true;
    for(bool unwindowed:{false,true})
    {
        engine.Win0Active=1;renderer.DrawSprites(0);renderer.DrawScanline(0);
        renderer.SwapBuffers();renderer.GetFramebuffers(&top,&bottom);
        const std::vector<u32> native(static_cast<u32*>(bottom),static_cast<u32*>(bottom)+256);
        engine.Win0Active=1;renderer.DrawSprites(0);renderer.SetCaptureLayers(1,pixels.data(),unwindowed);
        renderer.DrawScanline(0);renderer.SetCaptureLayers(1,nullptr);
        renderer.SwapBuffers();renderer.GetFramebuffers(&top,&bottom);
        ok&=Check(std::equal(native.begin(),native.end(),static_cast<u32*>(bottom)),
            "observed OBJ colors and priority selection preserve native blending and windows");
        for(u32 x=60;x<68;++x)
            ok&=Check((pixels[x].OBJ&0x003F3F3Fu)==(unwindowed||x<64?0x3Eu:0u),
                "OBJ operand is resolved once while hidden samples retain their observation policy");
    }
    return ok;
}

bool TestAffineDisplayOperands()
{
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.SetRenderer(std::make_unique<CaptureTestRenderer>(*nds));
    auto& renderer = static_cast<CaptureTestRenderer&>(gpu.GetRenderer());
    auto& engine = gpu.GPU2D_A;
    gpu.MapVRAM_AB(0, 0x81);
    gpu.ScreensEnabled = engine.Enabled = true;
    engine.LayerEnable = 0x0f;
    gpu.VCount = 17;
    for (u32 at = 0; at < 0x20000; at += 2)
        gpu.WriteVRAM_ABG<u16>(at, u16(at * 37 + (at >> 4)));
    for (u32 i = 1; i < 256; ++i) gpu.WritePalette<u16>(2 * i, u16(i * 113));
    for (u32 r = 0; r < 2; ++r)
    {
        engine.BGXRefInternal[r] = -127;
        engine.BGYRefInternal[r] = 17 * 256;
        engine.BGRotA[r] = 192;
        engine.BGRotD[r] = 256;
        engine.BGRotC[r] = -32;
    }
    engine.BGMosaicSize[0] = 2;
    for (u32 mode = 0; mode <= 5; ++mode)
        for (u16 format : {0u, 0x80u, 0x84u})
        {
            engine.DispCnt = (1u << 16) | 8u | mode;
            engine.BGCnt[2] = 0x6101 | format;
            engine.BGCnt[3] = 0x6242 | format;
            std::array<DisplayCaptureLayerPixel, 256> expected {}, actual {};
            renderer.SetCaptureLayers(0, expected.data());
            renderer.DrawScanline(gpu.VCount);
            renderer.SetCaptureLayers(0, nullptr);
            EngineAPresentationLine line {};
            renderer.PrepareEngineALayerOperands(gpu.VCount, line, actual.data());
            for (u32 bg : {2u, 3u})
            {
                bool visible = false;
                for (u32 x = 0; x < 256; ++x)
                {
                    if (actual[x].BG[bg] != expected[x].BG[bg]) return Check(false, "affine display operand mismatch");
                    visible |= actual[x].BG[bg] != 0;
                }
                if (!Check(visible, "affine operand fixture must exercise visible samples")) return false;
            }
        }
    return true;
}

bool TestRepeatedEngineAOperands()
{
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.SetRenderer(std::make_unique<CaptureTestRenderer>(*nds));
    auto& renderer = static_cast<CaptureTestRenderer&>(gpu.GetRenderer());
    auto& engine = gpu.GPU2D_A;
    gpu.MapVRAM_AB(0, 0x81); // BG tiles
    gpu.MapVRAM_AB(1, 0x82); // OBJ tiles
    gpu.MapVRAM_E(4, 0x84);  // BG extended palettes
    gpu.MapVRAM_FG(5, 0x85); // OBJ extended palettes
    gpu.ScreensEnabled = engine.Enabled = engine.OBJEnable = true;
    gpu.VCount = 0;
    engine.DispCnt = 0xC001100Du; // live 3D, mode 5, extended palettes
    engine.LayerEnable = 0x19;
    engine.BGCnt[3] = 1u << 8;
    engine.BGRotA[1] = engine.BGRotD[1] = 256;
    gpu.WriteVRAM_ABG<u16>(0x800, 1);
    gpu.WriteVRAM_ABG<u16>(64, 0x0201);
    auto* bgPalette = reinterpret_cast<u16*>(gpu.VRAM_E + 3 * 8192);
    auto* objPalette = reinterpret_cast<u16*>(gpu.VRAM_F);
    bgPalette[1] = objPalette[1] = 0x001F;
    bgPalette[2] = 0x03E0;
    gpu.VRAMDirty[4][3 * 8192 / VRAMDirtyGranularity] = true;
    gpu.VRAMDirty[5][0] = true;
    gpu.WriteVRAM_AOBJ<u16>(0, 0x0101);
    auto* oam = reinterpret_cast<u16*>(gpu.OAM);
    for (unsigned i = 0; i < 128; ++i) oam[i * 4] = 0x0200;
    oam[0] = 1u << 13;
    oam[1] = oam[2] = 0;
    renderer.DrawSprites(0);

    std::array<DisplayCaptureLayerPixel, 256> pixels;
    auto check = [&](u32 bg, u32 obj) {
        EngineAPresentationLine line {};
        std::memset(pixels.data(), 0xCD, sizeof(pixels));
        renderer.PrepareEngineALayerOperands(0, line, pixels.data());
        return Check((pixels[0].BG[3] & 0x003F3F3F) == bg &&
                     (pixels[0].OBJ & 0x003F3F3F) == obj && line.Blend == engine.BlendCnt,
                     "repeated Engine A row must use current BG, prefetched OBJ and live blend");
    };
    if (!check(0x3E, 0x3E)) return false;
    const auto revision = gpu.EngineAOperandRevision;
    gpu.WriteVRAM_ABG<u16>(64, 0x0201);
    engine.BlendCnt = 0x0088;
    if (!check(0x3E, 0x3E) || !Check(revision == gpu.EngineAOperandRevision, "identical tile rewrite")) return false;
    gpu.WriteVRAM_ABG<u16>(64, 0x0102);
    if (!check(0x3E00, 0x3E)) return false;
    engine.BGXRefInternal[1] = 256;
    if (!check(0x3E, 0x3E)) return false;
    bgPalette[1] = 0x7C00;
    gpu.VRAMDirty[4][3 * 8192 / VRAMDirtyGranularity] = true;
    auto bgDirty = gpu.VRAMDirty_ABGExtPal.DeriveState(gpu.VRAMMap_ABGExtPal, gpu);
    gpu.MakeVRAMFlat_ABGExtPalCoherent(bgDirty); // Another renderer consumer observes the change first.
    if (!check(0x3E0000, 0x3E)) return false;
    objPalette[1] = 0x7C00;
    gpu.VRAMDirty[5][0] = true;
    if (!check(0x3E0000, 0x3E0000)) return false;
    engine.DispCnt &= ~(1u << 30);
    gpu.WritePalette<u16>(2, 0x001F);
    if (!check(0x3E, 0x3E0000)) return false;
    gpu.WritePalette<u16>(2, 0x03E0);
    if (!check(0x3E00, 0x3E0000)) return false;
    oam[1] = 8;
    if (!check(0x3E00, 0x3E0000)) return false;
    renderer.DrawSprites(0);
    if (!check(0x3E00, 0)) return false;
    gpu.MapVRAM_AB(0, 0);
    return check(0, 0);
}

bool TestRepeatedTextRows()
{
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.SetRenderer(std::make_unique<CaptureTestRenderer>(*nds));
    auto& renderer = static_cast<CaptureTestRenderer&>(gpu.GetRenderer());
    gpu.ScreensEnabled = gpu.ScreenSwap = true;
    gpu.VCount = 0;
    gpu.MapVRAM_CD(2, 0x84);
    auto& engine = gpu.GPU2D_B;
    engine.Enabled = true;
    engine.DispCnt = 1u << 16;
    engine.LayerEnable = 1;
    engine.BGCnt[0] = 1u << 8;
    gpu.WritePalette<u16>(0x402, 0x001F);
    gpu.WritePalette<u16>(0x404, 0x03E0);
    gpu.WriteVRAM_BBG<u16>(0x800, 1);
    gpu.WriteVRAM_BBG<u16>(32, 0x2121);
    std::array<DisplayCaptureLayerPixel, 256> reference, candidate;
    auto draw = [&](auto& operands) {
        renderer.SetCaptureLayers(1, operands.data());
        renderer.DrawScanline(0);
        renderer.SetCaptureLayers(1, nullptr);
        renderer.SwapBuffers();
        void *top, *bottom;
        renderer.GetFramebuffers(&top, &bottom);
        return std::vector<u32>(static_cast<u32*>(bottom), static_cast<u32*>(bottom) + 256);
    };
    auto check = [&] {
        // With only BG0 and OBJ active, mode 1 produces the same text row
        // through the uncached decoder, including its exact layer operands.
        engine.DispCnt |= 1u;
        const auto expected = draw(reference);
        engine.DispCnt &= ~1u;
        const auto result = draw(candidate);
        return Check(expected == result && !std::memcmp(reference.data(), candidate.data(), sizeof(reference)),
                     "repeated text scanline differs from a fresh native and layer draw");
    };
    if (!check() || !check() || !Check((candidate[0].BG[0] & 0x003F3F3F) == 0x3E,
                                       "text fixture should start on the red tile sample")) return false;
    engine.DispCnt |= 1u << 30;
    engine.BGCnt[1] = 0x80; // A disabled 8bpp layer does not use its palette.
    if (!check()) return false;
    gpu.MapVRAM_H(7, 0x82);
    auto* bgPalette = reinterpret_cast<u16*>(gpu.VRAM[7]);
    engine.BGCnt[0] |= 0x80;
    gpu.WriteVRAM_BBG<u16>(64, 0x0101);
    for (u16 color : {0x03E0, 0x7C00})
    {
        bgPalette[1] = color;
        gpu.VRAMDirty[7][0] = true;
        if (!check() || !Check((candidate[0].BG[0] & 0x003F3F3F) == (color == 0x03E0 ? 0x3E00u : 0x3E0000u),
                               "8bpp text must see extended palette changes immediately")) return false;
    }
    engine.BGCnt[0] &= ~0x80;
    if (!check()) return false;
    const auto revision = gpu.FlatBBGRevision;
    gpu.WriteVRAM_BBG<u16>(32, 0x2121);
    if (!check() || !Check(gpu.FlatBBGRevision == revision, "identical text rewrite invalidates rows")) return false;
    gpu.WriteVRAM_BBG<u16>(32, 0x1212);
    if (!check() || !Check(gpu.FlatBBGRevision != revision && (candidate[0].BG[0] & 0x003F3F3F) == 0x3E00,
                           "changed text tile should select the green sample immediately")) return false;
    gpu.WritePalette<u16>(0x404, 0x7C00);
    if (!check()) return false;
    engine.BGXPos[0] = 1;
    if (!check()) return false;
    engine.BlendCnt = (2 << 6) | 1;
    engine.EVY = 8;
    if (!check()) return false;
    // OBJ indices are latched at prefetch, but their palette is read at draw.
    gpu.MapVRAM_CD(3, 0x84);
    gpu.MapVRAM_I(8, 0x83);
    gpu.WriteVRAM_BOBJ<u16>(0, 0x0101);
    auto* oam = reinterpret_cast<u16*>(gpu.OAM + 0x400);
    for (u32 i = 0; i < 128; ++i) oam[i * 4] = 0x0200;
    oam[0] = 1u << 13; // 256-color OBJ
    oam[1] = oam[2] = 0;
    engine.OBJEnable = true;
    engine.LayerEnable |= 16;
    engine.DispCnt |= (1u << 31) | (1u << 12);
    auto* extended = reinterpret_cast<u16*>(gpu.VRAM[8]);
    extended[1] = 0x001F;
    gpu.VRAMDirty[8][0] = true;
    renderer.DrawSprites(0);
    if (!check()) return false;
    extended[1] = 0x7C00;
    gpu.VRAMDirty[8][0] = true;
    if (!check() || !Check((candidate[0].OBJ & 0x003F3F3F) == 0x3E0000,
                           "prefetched OBJ must use the updated extended palette")) return false;
    oam[1] = 8;
    renderer.DrawSprites(0);
    if (!check() || !Check(candidate[0].OBJ == 0, "moved OBJ left a stale sample")) return false;
    gpu.MapVRAM_CD(2, 0);
    return check();
}

bool TestOptionalCaptureComposition()
{
    struct Observer final : SoftRenderer
    {
        explicit Observer(NDS& nds):SoftRenderer(nds){ObserveCaptureLines=true;}
        using SoftRenderer::ObserveCapture3DComposition;
        u32 Calls=0,Recipes=0;
        void ObserveCaptureLine(const CaptureLine& line)override{++Calls;Recipes+=line.Composition!=nullptr;}
    };
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.SetRenderer(std::make_unique<Observer>(*nds));
    auto& renderer=static_cast<Observer&>(gpu.GetRenderer());
    gpu.ScreensEnabled=true;gpu.ScreenSwap=true;
    gpu.GPU2D_A.Enabled=gpu.GPU2D_B.Enabled=true;
    gpu.GPU2D_A.DispCnt=(1u<<16)|0x108;gpu.GPU2D_A.LayerEnable=1;
    gpu.GPU3D.SetEnabled(true,true);gpu.GPU3D.AbortFrame=false;
    gpu.GPU3D.RenderClearAttr1=31u|(31u<<16);
    gpu.MapVRAM_AB(0,0x80);
    renderer.Start3DRendering();
    const auto capture=[&] {
        renderer.Calls=renderer.Recipes=0;CaptureFrame(*nds,3u<<20);renderer.SwapBuffers();
        void *top,*bottom;renderer.GetFramebuffers(&top,&bottom);
        const auto* a=static_cast<const u32*>(top);const auto* b=static_cast<const u32*>(bottom);
        std::vector<u32> pixels(a,a+256*192);pixels.insert(pixels.end(),b,b+256*192);return pixels;
    };
    if(!Check(renderer.ObserveCapture3DComposition,"software capture keeps legacy composition by default"))return false;
    const auto reference=capture();
    std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+256*192*2);
    if(!Check(renderer.Calls==192&&renderer.Recipes==192,"software capture fixture observes live 3D recipes"))return false;
    renderer.ObserveCapture3DComposition=false;
    const auto withoutRecipe=capture();
    if(!Check(withoutRecipe==reference&&!std::memcmp(guest.data(),gpu.VRAM_A,guest.size())&&
        renderer.Calls==192&&renderer.Recipes==0,
        "optional recipe suppression changes native LCD, guest VRAM or capture observations"))return false;
    renderer.ObserveCapture3DComposition=true;
    if(!Check(capture()==reference&&!std::memcmp(guest.data(),gpu.VRAM_A,guest.size())&&renderer.Recipes==192,
        "capture recipe fallback fails after suppression"))return false;
    return true;
}

}

int RunNativeCaptureRendererTests()
{
    if (!TestSharedCapturePolicy()) return 1;
    if (!TestCaptureReaders()) return 1;
    if (!TestCaptureCrossfade() || !TestRemappedCaptureView() || !TestSmallBankSourceDependencies() || !TestLayerRecording() || !TestAffineDisplayOperands() || !TestRepeatedEngineAOperands() || !TestRepeatedTextRows() ||
        !TestOptionalCaptureComposition()) return 1;
    auto nds = std::make_unique<melonDS::NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.SetRenderer(std::make_unique<CaptureTestRenderer>(*nds));
    auto& renderer = gpu.GetRenderer();
    gpu.ScreensEnabled = true;
    gpu.ScreenSwap = true;
    gpu.GPU2D_A.Enabled = true;
    gpu.GPU2D_B.Enabled = true;
    gpu.GPU2D_A.ForcedBlank = true;

    constexpr u32 regularDisplay = 1u << 16;
    constexpr u32 vramDisplay = 2u << 16;
    constexpr u32 whiteRGB6 = 0xFFFFFFFF;
    constexpr u32 whiteRGB555 = 0xFFFBFBFB;

    gpu.MapVRAM_AB(0, 0x80);
    gpu.MapVRAM_AB(1, 0x80);
    gpu.GPU2D_A.DispCnt = regularDisplay;

    // A 256x128 capture starting in block 3 wraps to block 0.
    CaptureFrame(*nds, (2u << 20) | (3u << 18));
    const auto* bankA = reinterpret_cast<const u16*>(gpu.VRAM_A);
    bool ok = Check(bankA[0] == 0xFFFF && bankA[0xC000] == 0xFFFF && bankA[0x4000] == 0,
                    "wrapped capture writes only the selected guest blocks");

    constexpr u32 oneBlockBankB = (1u << 20) | (1u << 16);
    constexpr u32 sourceB = 1u << 29;
    gpu.GPU2D_A.DispCnt = vramDisplay;
    CaptureFrame(*nds, oneBlockBankB | sourceB);
    gpu.GPU2D_A.DispCnt = vramDisplay | (1u << 18);
    CaptureFrame(*nds, oneBlockBankB | sourceB);
    ok &= Check(ReadFramePixel(renderer, 0, true) == whiteRGB6,
                "same-bank feedback presents the captured row before overwriting it");
    gpu.VCount = 0;
    renderer.DrawScanline(0);
    ok &= Check(ReadFramePixel(renderer, 0, true) == whiteRGB6,
                "source B preserves RGB6 across banks and same-bank feedback");
    const auto* bankB = reinterpret_cast<const u16*>(gpu.VRAM_B);
    ok &= Check(bankB[0] == 0xFFFF && bankB[0x4000] == 0,
                "source B leaves the hardware RGB555 product in guest VRAM");

    // The LCD consumes the preceding white row while source A writes black.
    // Source B is disabled, so the capture blend cannot supply that old row.
    gpu.GPU2D_A.ForcedBlank = false;
    gpu.GPU2D_A.LayerEnable = 0;
    gpu.WritePalette<u16>(0, 0);
    CaptureFrame(*nds, oneBlockBankB);
    ok &= Check(ReadFramePixel(renderer, 0, true) == whiteRGB6 && bankB[0] == 0x8000,
                "same-bank VRAM display retains the previous RGB6 row during a source-A write");
    gpu.GPU2D_A.ForcedBlank = true;
    gpu.GPU2D_A.DispCnt = vramDisplay;
    CaptureFrame(*nds, oneBlockBankB | sourceB);
    gpu.GPU2D_A.DispCnt = vramDisplay | (1u << 18);

    CaptureFrame(*nds, oneBlockBankB | (2u << 29) | (8u << 8) | 8u);
    gpu.VCount = 0;
    renderer.DrawScanline(0);
    ok &= Check(bankB[0] == 0xFFFF && ReadFramePixel(renderer, 0, true) == whiteRGB555,
                "blended capture uses the five-bit hardware blend in presentation and guest VRAM");

    gpu.GPU2D_A.DispCnt = regularDisplay;
    CaptureFrame(*nds, 3u << 20);
    constexpr u32 ramAddress = 0x10000;
    constexpr u32 lcdcAddress = 0x06800000;
    constexpr u32 subBGAddress = 0x06200000;
    constexpr u32 rowBytes = CaptureCopyTracker::RowBytes;
    std::memcpy(nds->MainRAM + ramAddress, gpu.VRAM_A, CaptureCopyTracker::ImageBytes);
    // The destination write matters even if its source is not a complete capture.
    CaptureCopyTracker tracker;
    constexpr u32 destination = 0x02000000 + ramAddress;
    const auto copy = gpu.ObserveCaptureCopy(tracker, lcdcAddress, destination, CaptureCopyTracker::ImageBytes);
    if (!Check(copy && copy->Bank == 0 && copy->RAMOffset == ramAddress && copy->Data == nds->MainRAM + ramAddress,
               "bank zero is a valid capture copy source")) return false;
    const auto slot = tracker.Store(copy->RAMOffset, copy->Data);
    ok &= Check(!gpu.ObserveCaptureCopy(tracker, 0x02000000, destination + 2, 2) &&
                !tracker.Get(slot).Generation, "a partial overwrite must retire the previous capture");
    ok &= Check(!gpu.ObserveCaptureCopy(tracker, lcdcAddress + DisplayCaptureLayout::BankBytes,
                                      destination, CaptureCopyTracker::ImageBytes),
                "a one-block allocation cannot supply an entire captured image");
    renderer.NotifyDMA9Copy(lcdcAddress, destination, CaptureCopyTracker::ImageBytes);

    gpu.MapVRAM_CD(2, 0x84);
    gpu.GPU2D_B.DispCnt = regularDisplay | 5;
    gpu.GPU2D_B.LayerEnable = 1u << 2;
    gpu.GPU2D_B.BGCnt[2] = 0x4084; // Direct-color 256x256 BG2.
    gpu.GPU2D_B.BGRotA[0] = 256;
    gpu.GPU2D_B.BGRotD[0] = 0;
    std::memcpy(gpu.VRAM_C, gpu.VRAM_A, rowBytes);
    gpu.VRAMDirty[2][0] = true;
    for (const u32 line : {36u, 37u, 38u, 111u, 112u, 113u})
    {
        if (line == 37 || line == 112)
            renderer.NotifyDMA9Copy(0x02000000 + ramAddress + line * rowBytes, subBGAddress, rowBytes);
        gpu.VCount = line;
        renderer.DrawScanline(line);
    }
    renderer.SwapBuffers();
    void* topPixels;
    void* bottomPixels;
    renderer.GetFramebuffers(&topPixels, &bottomPixels);
    const auto* bottom = static_cast<const u32*>(bottomPixels);
    for (const u32 line : {36u, 37u, 38u, 111u, 112u, 113u})
        ok &= Check(bottom[line * 256] == (line == 37 || line == 112 ? whiteRGB6 : whiteRGB555),
                    "copied capture updates only the rows with matching DMA provenance");

    // A mapped capture can be reused by Engine A without affecting the
    // guest's next capture. Brightness exposes the low RGB bit before packing.
    gpu.MapVRAM_AB(0, 0x81);
    gpu.GPU2D_A.ForcedBlank = false;
    gpu.GPU2D_A.DispCnt = regularDisplay | 5;
    gpu.GPU2D_A.LayerEnable = 1u << 2;
    gpu.GPU2D_A.BGCnt[2] = 0x4084;
    gpu.GPU2D_A.BGRotA[0] = 256;
    gpu.GPU2D_A.BGRotD[0] = 0;
    gpu.GPU2D_A.BlendCnt = (3u << 6) | (1u << 2);
    gpu.GPU2D_A.EVY = 8;
    CaptureFrame(*nds, oneBlockBankB);
    ok &= Check(bankB[0] == 0xBDEF, "Engine A capture reads raw RGB555 VRAM for the guest");
    ok &= Check(ReadFramePixel(renderer, 0, true) == 0xFF828282,
                "Engine A presents the retained RGB6 bitmap through its brightness effect");

    return ok ? 0 : 1;
}
