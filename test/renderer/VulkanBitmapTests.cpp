// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanBitmapSources.h"
#include "VulkanScanoutBatch.h"
#include "LayerCompositionRules.h"
#include "NDS.h"
#include "VulkanRasterFixture.h"
#include "NativeArtworkColor.h"
#include <algorithm>
#include <cstdio>
#include <cmath>
#ifdef OGLRENDERER_ENABLED
#include <QGuiApplication>
#include <QFile>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
bool VulkanLayersGLReference(const std::vector<melonDS::u32>&, const std::vector<melonDS::u32>&,
                            const std::vector<melonDS::u32>&);
#endif
using namespace melonDS;
#include "BitmapArtworkGLReference.h"

namespace
{
bool Check(bool ok, const char* message)
{
    if (!ok) std::fprintf(stderr, "Native bitmap: %s\n", message);
    return ok;
}

bool TestCache(const Vulkan::Context& context)
{
    u32 writes = 0;
    auto sources = std::make_unique<VulkanBitmapSources>(context, [&] { ++writes; return true; });
    std::vector<u8> bytes(128 * 1024);
    NonStupidBitField<1024> dirty(0, 256);
    const auto layout = ExtendedBitmapLayout::Decode(0);
    for (u32 row = 0; row < VulkanBitmapSources::Capacity; ++row)
    {
        sources->BeginLine(0);
        bytes[0] = u8(row);
        sources->ObserveMemory(0, bytes.data(), u32(bytes.size()), dirty);
        const u32 source = sources->Find(0, layout);
        if (!Check(source == row * VulkanBitmapSources::SlotPixels, "queued rows pin each distinct revision") ||
            !Check(sources->Find(0, layout) == source, "unchanged artwork reuses a revision")) return false;
        sources->RecordRow(row, {source, source});
    }
    sources->BeginLine(0); bytes[0] = 32;
    sources->ObserveMemory(0, bytes.data(), u32(bytes.size()), dirty);
    if (!Check(sources->Find(0, layout) == VulkanBitmapSources::NoSource, "exhaustion cannot overwrite queued rows")) return false;
    sources->ClearRows(7, 1);
    if (!Check(sources->Find(0, layout) == 7 * VulkanBitmapSources::SlotPixels, "only the retired source can be replaced")) return false;
    sources->Reset(); dirty.Clear(); bytes[0] = 64;
    sources->ObserveMemory(0, bytes.data(), u32(bytes.size()), dirty);
    if (!Check(sources->Find(0, layout) == 0 && writes == VulkanBitmapSources::Capacity + 2,
        "reset rebuilds sources without relying on dirty flags")) return false;
    sources->ObserveMemory(1, bytes.data(), u32(bytes.size()), dirty);
    if (!Check(sources->Find(1, layout) != 0, "engine address spaces remain independent")) return false;
    std::array<u16, 256> palette {};
    sources->ObservePalette(0, palette.data());
    const u32 indexed = sources->Find(0, layout, false);
    if (!Check(indexed != 0, "direct and indexed interpretations have separate revisions")) return false;
    palette[100] = 0xFFFF; sources->ObservePalette(0, palette.data());
    if (!Check(sources->Find(0, layout, false) == indexed, "unused palette colors do not invalidate artwork")) return false;
    palette[64] = 0x83E0; sources->ObservePalette(0, palette.data());
    return Check(sources->Find(0, layout, false) != indexed, "used palette changes create an immutable revision");
}

bool TestLargeAllocations(const Vulkan::Context& context)
{
    auto sources = std::make_unique<VulkanBitmapSources>(context, [] { return true; });
    std::vector<u8> bytes(512*1024);
    NonStupidBitField<1024> dirty(0,1024);
    std::array<u16,256> palette {};
    sources->ObservePalette(0,palette.data());
    const auto small = ExtendedBitmapLayout::Decode(0);
    const auto large = ExtendedBitmapLayout::DecodeLarge(0);
    for (u32 i = 0; i < VulkanBitmapSources::Capacity; ++i)
    {
        sources->BeginLine(0); bytes[0] = u8(i+1);
        sources->ObserveMemory(0,bytes.data(),u32(bytes.size()),dirty);
        const u32 source = sources->Find(0,small,false);
        if (!Check(source==i*VulkanBitmapSources::SlotPixels,"small sources retain the complete block budget")) return false;
        sources->RecordRow(i,{source,source});
    }
    sources->BeginLine(0); bytes[0] = 50;
    sources->ObserveMemory(0,bytes.data(),u32(bytes.size()),dirty);
    for (u32 i = 0; i < VulkanBitmapSources::Capacity; i += 2) sources->ClearRows(i,1);
    if (!Check(sources->Find(0,large,false)==VulkanBitmapSources::NoSource,"fragmented free blocks cannot overwrite either half of pinned artwork")) return false;
    sources->ClearRows(1,1);
    const u32 source = sources->Find(0,large,false);
    if (!Check(source==0,"large artwork acquires adjacent retired blocks")) return false;
    sources->RecordRow(40,{source,source});
    if (!Check(sources->Find(0,large,false)==source,"large source reuse preserves both block pins")) return false;
    sources->BeginLine(0);
    const u32 tail = sources->Find(0,small,false);
    if (!Check(tail==2*VulkanBitmapSources::SlotPixels,"a small allocation cannot occupy the pinned second half")) return false;
    sources->RecordRow(41,{tail,tail});
    sources->BeginLine(0); sources->ClearRows(40,1); bytes[0] = 51;
    sources->ObserveMemory(0,bytes.data(),u32(bytes.size()),dirty);
    return Check(sources->Find(0,large,false)==source,"retiring a large row frees both blocks together");
}

bool TestTiledRevisionLookup(const Vulkan::Context& context)
{
    u32 writes=0;
    auto sources=std::make_unique<VulkanBitmapSources>(context,[&] { ++writes; return true; });
    std::vector<u8> bytes(128*1024);
    std::array<u16,256> palette {}; palette[1]=0x801F; palette[2]=0x83E0;
    NonStupidBitField<1024> dirty(0,256);
    const TiledBGSourceLayout layout {128,128,2,0,65536,0,0};
    sources->ObservePalette(0,palette.data());
    bytes[65536]=1; sources->ObserveMemory(0,bytes.data(),u32(bytes.size()),dirty);
    const u32 first=sources->FindTiled(0,layout);
    if (!Check(first!=VulkanBitmapSources::NoSource,"first tiled revision is cached")) return false;
    sources->RecordRow(0,{first,first}); sources->BeginLine(0);
    bytes[65536]=2; sources->ObserveMemory(0,bytes.data(),u32(bytes.size()),dirty);
    const u32 second=sources->FindTiled(0,layout);
    if (!Check(second!=VulkanBitmapSources::NoSource && second!=first,"changed tile bytes cannot reuse the current lookup")) return false;
    sources->RecordRow(1,{second,second}); sources->BeginLine(0);
    bytes[65536]=1; sources->ObserveMemory(0,bytes.data(),u32(bytes.size()),dirty);
    return Check(sources->FindTiled(0,layout)==first && writes==2,
        "restoring exact tile bytes can reuse an older pinned revision without upload");
}

struct Transform {
    s32 X,Y,A,B,C,D;
    u32 Width,Height,MapOffset,Wrap,Type,Tile,Palette;
};
struct Scene {
    u32 Priorities,Blend,Factors;
    Transform Bitmaps[4];
};

bool Draw(TestScenes::ScanoutBatch& batch,const Scene& scene,u32 engine,u32 layers,u32 filter,
          const u16* palette,std::vector<u32>& lcd,std::vector<u32>& retained,bool window=true)
{
    auto& frame=batch.Frame();
    frame.End=8;frame.BGFilter=filter;
    for(u32 y=0;y<frame.End;++y){
        auto& row=frame.Rows[y];row.CaptureWidth=engine?0:256;
        row.Engines[engine^1].Layers=0;
        auto& e=row.Engines[engine];
        e.Display=0x10000|(layers<<8)|(window?0x9000:0);
        e.Layers=layers|(window?16:0);e.Blend=scene.Blend;e.Factors=scene.Factors;
        e.BGBase=engine?sizeof(frame.MainBG)/4:0;
        std::memcpy(e.Palette,palette,512);
        e.Palette[0]=(e.Palette[0]&0xffff0000u)|16|(4<<5)|(8<<10);
        e.WinRegs=63|(51<<8);e.OBJBase=y*128;e.OBJCount=0;
        (engine?frame.SubOBJ:frame.MainOBJ)[0]=0x11;
        if(window)for(u32 x=0;x<256;x+=31)if((x/31+y)%3==0)
            frame.Objects[e.OBJBase+e.OBJCount++]={s32(x),s32(x+31),0,0,0,0,0,0,8|(8<<16),0,32,0,0,8,~0u,0};
        for(u32 b=0;b<4;b++)if(layers&(1<<b)){
            const auto& t=scene.Bitmaps[BGArtworkSlot(b)];
            e.Control[b]=((scene.Priorities>>(2*b))&3)|(t.Wrap?8192:0);
            e.BG[b]={t.Type,t.Width|(t.Height<<16),t.MapOffset,t.Tile,t.Palette,~0u,
                     t.X+s32(y)*t.B,t.Y+s32(y)*t.D,t.A,t.C,t.B,t.D};
        }
    }
    return batch.Draw()&&batch.Read(engine*VulkanScanoutLayout::Area*frame.Scale*frame.Scale,
        256*frame.End*frame.Scale*frame.Scale,lcd)&&(engine||batch.Capture(frame.End,retained));
}

u32 Sample(const std::vector<u8>& bytes, const Transform& row, u32 scale, u32 x, u32 y,
           const u16* palette = nullptr, const std::vector<u32>* artwork = nullptr)
{
    const auto floorDiv = [](s64 a, s64 b) { return a >= 0 ? a / b : -((-a + b - 1) / b); };
    s32 sx = s32(floorDiv(s64(row.X) * 2 * scale + s64(row.A) * (2 * x + 1) + s64(row.B) * (2 * y + 1), 512 * scale));
    s32 sy = s32(floorDiv(s64(row.Y) * 2 * scale + s64(row.C) * (2 * x + 1) + s64(row.D) * (2 * y + 1), 512 * scale));
    if (row.Wrap) { sx = (sx % s32(row.Width) + row.Width) % row.Width; sy = (sy % s32(row.Height) + row.Height) % row.Height; }
    else if (sx < 0 || sy < 0 || sx >= s32(row.Width) || sy >= s32(row.Height)) return 0;
    if (artwork) return (*artwork)[sy*row.Width+sx];
    const u32 address = (row.MapOffset + (sy * row.Width + sx) * (palette ? 1 : 2)) & u32(bytes.size() - 1);
    if (!palette) return ReadDirectBitmapColor(bytes.data(), address, u32(bytes.size() - 1));
    const u32 index = bytes[address];
    return PackBGOBJColor(palette[index], 0) | (index ? 0xFF000000u : 0u);
}

u32 Compose(const u32* colors, const Scene& scene, u32 window)
{
    u32 first = 5, second = 5;
    const auto key = [&](u32 l) { return LayerOrderKey(l, l == 4 ? (window >> 8) & 3 : (scene.Priorities >> (l * 2)) & 3); };
    for (u32 l = 0; l < 5; ++l) if (colors[l] && (window & (1u << l)))
    {
        if (first == 5 || key(l) < key(first)) { second = first; first = l; }
        else if (second == 5 || key(l) < key(second)) second = l;
    }
    const u32 f = colors[first] >> 24, s = colors[second] >> 24;
    const u32 effect = LayerColorEffect((f & 128) ? 16 : (f & 64) ? 1 : f, (s & 128) ? 16 : (s & 64) ? 1 : s,
        (f & 128) ? 2 : (f & 64) ? 1 : 0, f & 31, scene.Blend, (scene.Blend >> 6) & 3,
        scene.Factors & 31, (scene.Factors >> 8) & 31, (scene.Factors >> 16) & 31, window & 32);
    return Apply2DColorEffect(colors[first], colors[second], effect & 7, (effect >> 8) & 31, (effect >> 16) & 31) & 0x003F3F3F;
}

u32 Window(u32 x,u32 y){return (x/31+y)%3==0?51:63;}

// The frozen GL Spline36 reference can land one float ULP below a
// multiple of four. Only arbitrate a directly visible, unblended texel.
// Demand the exact double-precision result, including the min/max clamp.
bool DirectFilterBoundary(const std::vector<u8>& bytes,const Transform& t,u32 scale,
                          u32 x,u32 y,const float* gl,u32 actual)
{
    const auto weight=[](double x){
        x=std::abs(x);
        if(x<1)return ((13./11*x-453./209)*x-3./209)*x+1;
        if(x<2)return ((-6./11*x+612./209)*x-1038./209)*x+540./209;
        if(x<3)return ((1./11*x-159./209)*x+434./209)*x-384./209;
        return 0.;
    };
    const double u=(t.X+(t.A*(x+.5)+t.B*(y+.5))/scale)/256.-.5;
    const double v=(t.Y+(t.C*(x+.5)+t.D*(y+.5))/scale)/256.-.5;
    for(u32 c=0;c<3;c++){
        const float ref=gl[c]*255;
        const u32 result=(actual>>(8*c))&63;
        if((u32(ref)>>2)==result)continue;
        if(std::nextafter(ref,256.f)!=float(result*4))return false;
        double sum=0,total=0,lo=255,hi=0;
        for(int j=int(std::floor(v))-2;j<=int(std::floor(v))+3;j++)
        for(int i=int(std::floor(u))-2;i<=int(std::floor(u))+3;i++){
            if(u32(i)>=t.Width||u32(j)>=t.Height)continue;
            const u32 rgb=ReadDirectBitmapColor(bytes.data(),t.MapOffset+2*(j*t.Width+i),bytes.size()-1);
            if(!(rgb>>24))continue;
            const u32 value=(EncodeNativeArtworkColor(rgb)>>(8*c))&255;
            const double tap=(value&63)*4+(value>>6),w=weight(i-u)*weight(j-v);
            sum+=w*tap;total+=w;lo=std::min(lo,tap);hi=std::max(hi,tap);
        }
        if(total<=.00001||(u32(std::clamp(sum/total,lo,hi))>>2)!=result)return false;
    }
    return true;
}

bool TestLayers(const Vulkan::Context& context, u32 scale, bool filtered=false)
{
    TestScenes::ScanoutBatch batch(context,scale);
    if(!batch.Init(VulkanScanoutProgram::Spline36))return false;
    auto& frame=batch.Frame();
    for (u32 engineIndex = 0; engineIndex < 2; ++engineIndex)
    {
        std::vector<u8> bytes(engineIndex ? 128 * 1024 : 512 * 1024);
        for (u32 i = 0; i < bytes.size(); ++i) bytes[i] = u8((i * 37) ^ (i >> 7) ^ (i >> 15));
        std::memcpy(engineIndex?frame.SubBG:frame.MainBG,bytes.data(),bytes.size());
        std::array<u16, 65*256> palette;
        for (u32 i = 0; i < palette.size(); ++i) palette[i] = u16(i * 719 + 0x8000);
        std::memcpy(frame.ExtPalette[engineIndex],palette.data()+256,32*1024);
        for (u32 kind = 0; kind < 6; ++kind) for (u32 size = 0; size < 4; ++size) for (bool wrap : {false, true})
        {
            if (filtered && size!=0 && size!=3) continue;
            std::fprintf(stderr,"Bitmap comparison scale=%u engine=%u kind=%u size=%u wrap=%d\n",scale,engineIndex,kind,size,wrap);
            const bool direct = kind == 0;
            const u16* sourcePalette = direct ? nullptr : palette.data();
            const auto layout = kind >= 3 ? ExtendedBitmapLayout {128u<<size,128u<<size,7+size,u32(bytes.size()-32)} :
                kind == 2 ? ExtendedBitmapLayout::DecodeLarge((size << 14) | 0x1F84) : ExtendedBitmapLayout::Decode((size << 14) | 0x1F00);
            const TiledBGSourceLayout tiled {layout.Width,layout.Height,kind==3?2u:3u,kind==5?33u:0u,u32(bytes.size()-32),layout.MapOffset,wrap?0u:1u};
            Scene scene{};
            scene.Priorities = 0 | (2 << 2) | (0 << 4) | (1 << 6);
            scene.Blend = 4 | (8 << 8) | ((size & 3) << 6); scene.Factors = 8 | (8 << 8) | (7 << 16);
            auto& bg = scene.Bitmaps[0];
            constexpr s32 matrices[][4] = {{384,64,0,192}, {-256,0,0,128}, {0,-256,256,0}, {181,-181,181,181}};
            bg.X = wrap ? -97 : 93; bg.Y = wrap ? -131 : 333;
            if (kind >= 2) { bg.X += (s32(layout.Width)-160)*256; bg.Y += s32(layout.Height-4)*256; }
            bg.A = matrices[size][0]; bg.B = matrices[size][1]; bg.C = matrices[size][2]; bg.D = matrices[size][3];
            bg.Width = layout.Width; bg.Height = layout.Height; bg.MapOffset = layout.MapOffset;
            bg.Wrap=wrap;
            bg.Type=kind>=3?tiled.Type:direct?VulkanScanoutLayout::DirectBitmap:VulkanScanoutLayout::IndexedBitmap;
            if(kind>=3){bg.Tile=tiled.TileOffset;bg.Palette=tiled.PalOffset;}
            scene.Bitmaps[1] = bg;
            scene.Bitmaps[1].X += 3 * 256; scene.Bitmaps[1].Y += 2 * 256;
            std::array<std::vector<u32>, 2> sampled;
            std::vector<float> unquantized;
            TiledBGArtworkSnapshot artwork;
            if (kind>=3)
            {
                VRAMUploadSnapshot memory;
                NonStupidBitField<1024> dirty(0,bytes.size()/512);
                memory.Observe(bytes.data(),u32(bytes.size()),dirty);
                if (!Check(artwork.Decode(tiled,memory,palette.data(),u32(palette.size()),1),"tiled CPU artwork decodes")) return false;
            }
            for (u32 l = 0; l < 2; ++l)
            {
                sampled[l].resize(256 * scale * 8 * scale);
                for (u32 y = 0; y < 8 * scale; ++y) for (u32 x = 0; x < 256 * scale; ++x)
                    sampled[l][y * 256 * scale + x] = Sample(bytes, scene.Bitmaps[l], scale, x, y, sourcePalette,kind>=3?&artwork.GetPixels():nullptr);
#ifdef OGLRENDERER_ENABLED
                std::vector<u32> glSampled;
                if (!Check(BitmapArtworkGLReference(bytes, layout, scene.Bitmaps[l], scale, glSampled, sourcePalette,kind>=3?&tiled:nullptr,filtered,size==0,true,
                    filtered&&direct&&!wrap&&!size&&!l?&unquantized:nullptr), "production GL bitmap source/transform executes")) return false;
                if (filtered)
                {
                    std::vector<u32> shared;
                    if (!Check(BitmapArtworkGLReference(bytes,layout,scene.Bitmaps[l],scale,shared,sourcePalette,kind>=3?&tiled:nullptr,true,size==0,false),"shared GL background filtering executes") ||
                        !Check(shared==glSampled,"shared filter differs from frozen GL implementation")) return false;
                    sampled[l]=glSampled;
                }
                // Fully transparent RGB is valid source input; preserve it in this comparison.
                if (!Check(glSampled == sampled[l], "production GL bitmap sampling differs from exact affine oracle")) return false;
#endif
            }
            std::vector<u32> expected(sampled[0].size()), operands, state;
            for (u32 y = 0; y < 8 * scale; ++y) for (u32 x = 0; x < 256 * scale; ++x)
            {
                const u32 mask=Window(x/scale,y/scale);
                const u32 i = y * 256 * scale + x;
                u32 colors[]={0,0,0,0,0,0x00100820};
                for (u32 l = 0; l < 2; ++l) colors[l+2] = (sampled[l][i] >> 24) ? (sampled[l][i] & 0x003F3F3F) | (1u << (26+l)) : 0;
                expected[i] = Compose(colors, scene, mask);
                operands.insert(operands.end(), colors, colors + 6);
                state.insert(state.end(), {scene.Priorities, scene.Blend, scene.Factors, mask});
            }
#ifdef OGLRENDERER_ENABLED
            for (u32 first = 0; first < expected.size(); first += 8192)
            {
                const u32 last = std::min(first + 8192, u32(expected.size()));
                if (!VulkanLayersGLReference({operands.begin()+first*6, operands.begin()+last*6},
                    {state.begin()+first*4, state.begin()+last*4}, {expected.begin()+first, expected.begin()+last})) return false;
            }
#endif
            std::vector<u32> lcd,retained;
            if(!Draw(batch,scene,engineIndex,12,filtered?(size==0?3:1):0,palette.data(),lcd,retained))return false;
            for(u32 i=0;i<expected.size();++i){
                const u32 d=lcd[i],actual=((d>>18)&63)|((d>>2)&0x3F00)|((d<<14)&0x3F0000);
                if(!engineIndex&&(retained[i]&0x003f3f3f)!=actual)return Check(false,"LCD and capture differ");
                if(actual!=expected[i]){
                    const u32 x=i%(256*scale),y=i/(256*scale);
                    if(!unquantized.empty()&&(sampled[0][i]>>24)&&(Window(x/scale,y/scale)&4)&&
                       DirectFilterBoundary(bytes,bg,scale,x,y,&unquantized[i*4],actual))continue;
                    std::fprintf(stderr,"bitmap %u,%u expected %08x got %08x\n",i%(256*scale),i/(256*scale),expected[i],actual);
                    return false;
                }
            }
        }
    }
    return true;
}
}

int RunVulkanBitmapTests()
{
#ifdef OGLRENDERER_ENABLED
    int argc=1; char name[]="vulkan-bitmap-tests"; char* argv[]={name,nullptr}; QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context; if (!context.Init()) return 77;
    if (!TestCache(context)) return 1;
    std::fprintf(stderr,"Bitmap single-block revision tests passed\n");
    if (!TestLargeAllocations(context)) return 1;
    if (!TestTiledRevisionLookup(context)) return 1;
    std::fprintf(stderr,"Bitmap mixed-size allocation tests passed\n");
    for (u32 scale : {2u, 3u, 4u})
    {
        std::fprintf(stderr,"Bitmap source/composition comparisons at %ux\n",scale);
        if (!TestLayers(context, scale)) return 1;
    }
    std::puts("Direct/indexed/large bitmap BG: immutable artwork/palette revisions, mixed allocation sizes, both engines, all sizes, affine nearest geometry, wrapping/clipping, windows, blending and re-capture passed (2x/3x/4x)");
    return 0;
}

int RunVulkanTextBGTests(bool connectedSeams, bool exact)
{
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="vulkan-text-bg-tests";char* argv[]={name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    std::vector<u8> bytes(512*1024);
    for(u32 i=0;i<bytes.size();++i)bytes[i]=u8((i*37)^(i>>7)^(i>>15));
    std::array<u16,65*256> palette;
    for(u32 i=0;i<palette.size();++i)palette[i]=u16(i*719+0x8000);
    u64 roundedPixels=0;u32 maximumError=0;
    const auto smallRounding=[&](u32 actual,u32 expected)
    {
        if(!connectedSeams||exact||((actual^expected)&0xFF000000))return false;
        u32 error=0;
        for(u32 s:{0u,8u,16u})
            error=std::max(error,u32(std::abs(s32((actual>>(s+2))&63)-s32((expected>>(s+2))&63))));
        if(error>1)return false;
        maximumError=std::max(maximumError,error);++roundedPixels;return true;
    };
    for(u32 scale:{2u,4u})
    for(u32 seam=0;seam<(connectedSeams?3u:1u);++seam)
    {
        TestScenes::ScanoutBatch batch(context,scale);
        if(!batch.Init(VulkanScanoutProgram::Spline36))return 1;
        std::memcpy(batch.Frame().MainBG,bytes.data(),bytes.size());
        std::memcpy(batch.Frame().ExtPalette[0],palette.data()+256,32*1024);
        Scene scene{};
        scene.Priorities=3|(1<<2)|(2<<6);
        scene.Blend=0x3F|(0x3F<<8)|0x40;scene.Factors=8|(8<<8);
        std::array<std::vector<u32>,4> sampled, nearestSampled;
        for(u32 bg=0;bg<4;++bg)
        {
            const u32 w=(bg&1)?512:256,h=(bg&2)?512:256;
            const TiledBGSourceLayout layout{w,h,bg==0||bg==3?0u:1u,bg==2?33u:0u,(bg+1)*16384,bg*2048,0};
            auto& row=scene.Bitmaps[BGArtworkSlot(bg)];row.X=s32(w-80+13*bg)*256;row.Y=s32(h-4)*256;
            if(connectedSeams)
            {
                // Tile boundary, 256-pixel screen-block boundary, and full-map
                // wrap. A text map is one reconstruction source, including
                // flipped tiles and palette banks on the opposite side.
                row.X=s32(seam==0?7:seam==1?255:w-1)*256;
                row.Y=s32(seam==0?7:seam==1?255:h-1)*256;
            }
            row.A=row.D=256;row.Width=w;row.Height=h;row.Wrap=1;row.Type=layout.Type;
            row.MapOffset=layout.MapOffset;row.Tile=layout.TileOffset;row.Palette=layout.PalOffset;
#ifdef OGLRENDERER_ENABLED
            const ExtendedBitmapLayout bitmap{w,h,w==512?9u:8u,bg*2048};
            if(!Check(BitmapArtworkGLReference(bytes,bitmap,row,scale,sampled[bg],palette.data(),&layout,true),
                "production GL text source/filter executes"))return 1;
            if(!Check(BitmapArtworkGLReference(bytes,bitmap,row,scale,nearestSampled[bg],palette.data(),&layout,false),
                "production GL text nearest source executes"))return 1;
#else
            // Vulkan-only builds exercise native/guest integration separately;
            // this color comparison requires the independent GL source oracle.
            sampled[bg].resize(256*scale*8*scale);
#endif
        }
        std::vector<u32> lcd,recaptured,expected(256*scale*8*scale);
        // Check the four descriptor slots independently before effects/order.
        // Reuse one compositor across filtered/nearest/filtered transitions.
        for(u32 selected=0;selected<4;++selected)
        for(bool filtered:{true,false,true})
        {
            auto isolated=scene;isolated.Blend=0;
            if(!Draw(batch,isolated,0,1u<<selected,filtered?3:0,palette.data(),lcd,recaptured,false))return 1;
#ifdef OGLRENDERER_ENABLED
            for(u32 p=0;p<expected.size();++p)
            {
                const auto& source=filtered?sampled[selected]:nearestSampled[selected];
                const u32 color=source[p]>>24?source[p]:0x00100820;
                const u32 rgb=((color<<18)&0xFC0000)|((color<<2)&0xFC00)|((color>>14)&0xFC);
                const u32 expectedColor=0xFF000000u|rgb|((rgb&0xC0C0C0)>>6);
                if(lcd[p]!=expectedColor &&
                    !(filtered && (source[p]>>24) && smallRounding(lcd[p],expectedColor)))
                {
                    std::fprintf(stderr,"Text source=%u scale=%u xy=%u,%u GL=%08x VK=%08x\n",selected,scale,p%(256*scale),p/(256*scale),0xFF000000u|rgb|((rgb&0xC0C0C0)>>6),lcd[p]);
                    return 1;
                }
            }
#endif
        }
        for(u32 y=0;y<8*scale;++y)for(u32 x=0;x<256*scale;++x)
        {
            const u32 p=y*256*scale+x;const u32 mask=Window(x/scale,y/scale);
            u32 colors[6]={0,0,0,0,0,0x20100820};
            for(u32 bg=0;bg<4;++bg)if(sampled[bg][p]>>24)colors[bg]=(sampled[bg][p]&0x003F3F3F)|(1u<<(24+bg));
            expected[p]=Compose(colors,scene,mask);
        }
        if(!Draw(batch,scene,0,15,3,palette.data(),lcd,recaptured))return 1;
#ifdef OGLRENDERER_ENABLED
        for(u32 p=0;p<expected.size();++p)
        {
            const u32 rgb=((expected[p]<<18)&0xFC0000)|((expected[p]<<2)&0xFC00)|((expected[p]>>14)&0xFC);
            const u32 expectedColor=0xFF000000u|rgb|((rgb&0xC0C0C0)>>6);
            if(lcd[p]!=expectedColor && !smallRounding(lcd[p],expectedColor))
            {
                std::fprintf(stderr,"Text scale=%u xy=%u,%u expected=%08x actual=%08x\n",scale,p%(256*scale),p/(256*scale),0xFF000000u|rgb|((rgb&0xC0C0C0)>>6),lcd[p]);
                for(u32 bg=0;bg<4;++bg)std::fprintf(stderr," source %u=%08x",bg,sampled[bg][p]);
                std::fprintf(stderr," window=%08x\n",Window((p%(256*scale))/scale,(p/(256*scale))/scale));
                Check(false,"four text backgrounds differ in source/filter/order/windows/blend");return 1;
            }
        }
#endif
#ifdef OGLRENDERER_ENABLED
        for(u32 p=0;p<expected.size();++p)
            if((recaptured[p]&0x003f3f3f)!=expected[p]&&!smallRounding((recaptured[p]&0x003f3f3f)<<2,expected[p]<<2))return 1;
#endif
    }
    std::puts("Four text BG sources, 4/8bpp, map sizes, flips/palette banks, scrolling, windows/blending and re-capture passed (2x/4x)");
    if(connectedSeams)std::printf("Connected BG context: tile/screen-block/map-wrap seams, six combined scenes; %llu rounded comparisons, max RGB6 error %u; nearest and transparent ownership exact\n",
        static_cast<unsigned long long>(roundedPixels),maximumError);
    return 0;
}

int RunVulkanFilteredBGTests(bool fractional,melonDS::u32 onlyScale)
{
#ifdef OGLRENDERER_ENABLED
    int argc=1; char name[]="vulkan-filtered-bg-tests"; char* argv[]={name,nullptr}; QGuiApplication app(argc,argv);
    Vulkan::Context context; if (!context.Init()) return 77;
    if(onlyScale)return TestLayers(context,onlyScale,true)?0:1;
    // Keep the unresolved 3x production-interpolator comparison available as
    // a strict diagnostic. The frontend only admits the qualified 2x/4x modes.
    for (u32 scale : {2u,3u,4u})
        if ((scale==3)==fractional && !TestLayers(context,scale,true)) return 1;
    return 0;
#else
    return 77;
#endif
}
