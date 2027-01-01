// SPDX-License-Identifier: GPL-3.0-or-later
#include "GPU_VulkanScanout.h"
#include "VulkanScanoutInput.h"
#include "VulkanShaderPrograms.h"

#include "AffineBitmapFootprint.h"
#include "DisplayCaptureLayout.h"
#include "CapturePresentation.h"
#include "BitmapRowSampling.h"
#include "TextBGScanline.h"
#include "ConnectedOBJSourcePlan.h"
#include "GPU3D_Vulkan.h"
#include "NDS.h"
#include "Platform.h"
#include "VulkanScanoutPass.h"
#include "LCDRouteShadow.h"
#include "VulkanBitmapSources.h"
#include "VulkanFinalUpscale.h"
#include "VulkanMoviePresentation.h"
#include "MovieCoverage.h"
#include "VulkanMaskedEdgeSmoothing.h"
#include "NativeLayerDebug.h"
#include "LayerCompositionRules.h"
#include "AffineScanlinePresentation.h"
#include "VulkanNativeLayerResolve.h"
#include "VulkanNativeLayerUpscale.h"
#include "VulkanNativeReconstruction.h"
#include "VulkanOBJSources.h"
#include "VulkanResolvedOBJ.h"
#include "VulkanScanoutShader.h"
#include "VulkanWideScene.h"
#include "WideMelon.h"
#include "WholeSceneScalePolicy.h"
#include "WindowScanlineLatch.h"
#include "AffineLayerStack.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace melonDS
{
namespace
{
using namespace VulkanScanoutLayout;
constexpr u32 BankBytes = DisplayCaptureLayout::BankBytes;
constexpr u32 CaptureBase = LCDWords; // word offset after two double-buffered LCDs
constexpr u32 FinalInputOffset = FinalInputWords*sizeof(u32);
constexpr u32 FinalControlOffset = FinalControlWords*sizeof(u32);
constexpr u32 EnhancedWords = CaptureBase + 4*BankBytes/2;
constexpr u32 CleanLegacyCandidate = 1u<<28;
constexpr u32 NativeForegroundCandidate = 1u<<30;

BGRow LatchBG(const GPU2D& engine, unsigned layer, u32 y)
{
    const u32 display = engine.DispCnt;
    const u32 mode = display & 7;
    const u32 cnt = engine.BGCnt[layer];
    BGRow row {};
    row.Artwork=VulkanBitmapSources::NoSource;
    if (layer == 0 && !engine.Num && (display & 8)) { row.Type = Raster3D; return row; }
    if ((mode == 6 && layer != 2) || (mode == 7 && layer >= 2)) { row.Type = NoBG; return row; }
    const bool large = mode == 6;
    const bool extended = !large && ((layer == 3 && mode >= 3) || (layer == 2 && mode == 5));
    const bool affine = !large && !extended && ((layer == 3 && mode >= 1) ||
                                                (layer == 2 && (mode == 2 || mode == 4)));
    row.Map = (engine.Num ? 0 : ((display >> 11) & 0x70000)) + ((cnt & 0x1f00) << 3);
    row.Tile = (engine.Num ? 0 : ((display >> 8) & 0x70000)) + ((cnt & 0x3c) << 12);
    u32 width, height;
    if (large || (extended && (cnt & 128))) {
        const auto bitmap = large ? ExtendedBitmapLayout::DecodeLarge(cnt) : ExtendedBitmapLayout::Decode(cnt);
        row.Type = !large && (cnt & 4) ? DirectBitmap : IndexedBitmap;
        row.Map = bitmap.MapOffset;
        width = bitmap.Width;
        height = bitmap.Height;
    } else if (extended || affine) {
        row.Type = extended ? ExtendedTile : Affine;
        width = height = 128u << (cnt >> 14);
    } else {
        row.Type = (cnt & 128) ? Text8 : Text4;
        width = (cnt & 0x4000) ? 512 : 256;
        height = (cnt & 0x8000) ? 512 : 256;
    }
    row.Size = width | (height << 16);
    if ((display & (1u << 30)) && (row.Type == Text8 || row.Type == ExtendedTile)) {
        const unsigned slot = layer + (layer < 2 && (cnt & 0x2000) ? 2 : 0);
        row.PaletteBase = 1 + slot*16;
    }
    if (row.Type <= Text8) {
        row.X = engine.BGXPos[layer] << 8;
        row.Y = (engine.BGYPos[layer] + ((cnt & 64) ? engine.BGMosaicLine : y)) << 8;
        row.DX = 256;
        row.StepYY = 256;
    } else {
        const auto rot = layer - 2;
        row.X = engine.BGXRefInternal[rot];
        row.Y = engine.BGYRefInternal[rot];
        row.DX = engine.BGRotA[rot];
        row.DY = engine.BGRotC[rot];
        row.StepYX = engine.BGRotB[rot];
        row.StepYY = engine.BGRotD[rot];
    }
    return row;
}

// A bitmap has no tile base. Tag that word with the packed row offset
// into the same scanout buffer used for historical text revisions.
constexpr u32 PackedBitmapRow = 1u << 31;
constexpr u32 SavedBitmapRow = 1u << 30;
constexpr u32 SavedBank = 4;
int StreamAddress(const BGRow& bg, u32 control, u32 bytes)
{
    return BitmapRowSourceAddress({bg.Type, bg.Size&65535u, bg.Size>>16, bg.Map,
        bg.X, bg.Y, bg.DX, bg.StepYX, bg.DY, bg.StepYY, bool(control&64u)}, bytes);
}

// LCD mask metadata can vary as sprites enter or leave a row. Only the
// rectangular window latches are a boundary for coordinate interpolation.
bool WindowLatchChanged(const EngineRow& a, const EngineRow& b)
{
    return ((a.WinMask ^ b.WinMask) & ~VulkanScanoutLayout::FilterOBJWindow) != 0;
}

void PrepareAffineScanlinePresentation(Row* upload, const Row* rows, int first, int last,
    const std::bitset<192>& joinedEnds)
{
    for (int line=first;line<last;++line)
    {
        const auto& row=rows[line];
        const auto& next=rows[line+1];
        if (joinedEnds[line] || row.Y!=u32(line) || next.Y!=row.Y+1u || row.MainLCD!=next.MainLCD ||
            row.CaptureWidth || next.CaptureWidth) continue;
        for (u32 engine=0;engine<2;++engine)
        {
            const auto& a=row.Engines[engine];
            const auto& b=next.Engines[engine];
            if (a.Mode!=1u || a.Output!=ComposeLayers ||
                b.Display!=a.Display || b.Mode!=a.Mode || b.Layers!=a.Layers ||
                b.Output!=a.Output || b.Blend!=a.Blend) continue;
            // A moving horizontal boundary only clips the current sample.
            // Do not interpolate through a vertical window or effect change.
            if ((a.Display&0xe000u) && (WindowLatchChanged(a,b) || a.WinRegs!=b.WinRegs ||
                a.Factors!=b.Factors || a.Brightness!=b.Brightness)) continue;
            for (u32 layer=2;layer<4;++layer)
            {
                const auto& x=a.BG[layer];
                const auto& y=b.BG[layer];
                if (!(a.Layers&(1u<<layer)) || (a.Control[layer]&64u) || a.Control[layer]!=b.Control[layer] ||
                    x.Type<Affine || x.Type>((a.Display&0xe000u) ? DirectBitmap : ExtendedTile) || x.Type!=y.Type ||
                    x.Artwork==VulkanBitmapSources::NoSource || y.Artwork==VulkanBitmapSources::NoSource ||
                    x.Size!=y.Size || x.Map!=y.Map || x.Tile!=y.Tile || x.PaletteBase!=y.PaletteBase) continue;

                // The pair contributes coordinates only. The current row
                // keeps its palette/product, coefficients and brightness.
                const auto step=ChooseAffineScanlinePresentation(
                    {x.X,x.Y,x.DX,x.DY,x.StepYX,x.StepYY}, {y.X,y.Y,y.DX,y.DY,y.StepYX,y.StepYY});
                if (!step) continue;
                auto& dst=upload[line].Engines[engine].BG[layer];
                dst.StepYX=step->X;
                dst.StepYY=step->Y;
            }
        }
    }
}

bool PrepareWindowedAffineFilterInput(Row* upload, const Row* rows, int first, int last,
    const std::bitset<192>& joinedEnds)
{
    // This upload feeds native scanout and the final screen scaler. Artwork
    // offsets are only consumed by the separate enhanced upload. For affine
    // BGs on windowed rows, pack the two row deltas there for the filter input.
    for (int line=first;line<=last;++line)
        for (u32 engine=0;engine<2;++engine)
            if (rows[line].Engines[engine].Display&0xe000u)
                for (u32 layer=2;layer<4;++layer)
                    upload[line].Engines[engine].BG[layer].Artwork=VulkanBitmapSources::NoSource;

    bool tagged=false;
    for (int line=first;line<last;++line)
    {
        const auto& row=rows[line];
        const auto& next=rows[line+1];
        if (joinedEnds[line] || row.Y!=u32(line) || next.Y!=row.Y+1u || row.MainLCD!=next.MainLCD ||
            row.CaptureWidth || next.CaptureWidth) continue;
        for (u32 engine=0;engine<2;++engine)
        {
            const auto& a=row.Engines[engine];
            const auto& b=next.Engines[engine];
            if (!(a.Display&0xe000u) || (a.Display&8u) || a.Mode!=1u || a.Output!=ComposeLayers ||
                a.Display!=b.Display || a.Mode!=b.Mode || a.Output!=b.Output || a.Layers!=b.Layers ||
                a.WinRegs!=b.WinRegs || WindowLatchChanged(a,b) || a.Blend!=b.Blend || a.Factors!=b.Factors ||
                a.Brightness!=b.Brightness || !std::equal(std::begin(a.WinPos),std::end(a.WinPos),std::begin(b.WinPos))) continue;
            for (u32 layer=2;layer<4;++layer)
            {
                const auto& x=a.BG[layer];
                const auto& y=b.BG[layer];
                if (!(a.Layers&(1u<<layer)) || (a.Control[layer]&64u) || a.Control[layer]!=b.Control[layer] ||
                    x.Type<Affine || x.Type>DirectBitmap || x.Type!=y.Type || x.Size!=y.Size ||
                    x.Map!=y.Map || x.Tile!=y.Tile || x.PaletteBase!=y.PaletteBase) continue;
                const auto step=ChooseAffineScanlinePresentation(
                    {x.X,x.Y,x.DX,x.DY,x.StepYX,x.StepYY}, {y.X,y.Y,y.DX,y.DY,y.StepYX,y.StepYY});
                if (!step) continue;
                // The continuity check bounds each origin delta to +/-512
                // and each slope delta to +/-8. All ones stays the sentinel.
                const u32 dx=u32(y.X-x.X)&2047u, dy=u32(y.Y-x.Y)&2047u;
                const u32 dax=u32(y.DX-x.DX)&31u, day=u32(y.DY-x.DY)&31u;
                upload[line].Engines[engine].BG[layer].Artwork=dx|(dy<<11u)|(dax<<22u)|(day<<27u);
                tagged=true;
            }
        }
    }
    return tagged;
}

bool CanResolvePostprocessCapture(const Row& row)
{
    const auto& main=row.Engines[0];
    // Complete source-A scene capture at the start of the bank. Display
    // routing is independent: the main LCD need not show the capture input.
    return row.CaptureWidth==256 && DisplayCaptureLayout::IsFullSceneA(row.CaptureControl) &&
        row.RasterEnabled &&
        main.Output==ComposeLayers && (main.Layers&1u) && main.BG[0].Type==Raster3D;
}
static_assert(sizeof(EngineRow) == 396*sizeof(u32));
static_assert(sizeof(Row) == 265*sizeof(u32)+2*sizeof(EngineRow));

bool CaptureBackedArtwork(const GPU2D& engine,const EngineRow& row,const ScanoutOBJPrefetch& sprites)
{
    int pages[32];
    bool bgPagesLoaded=false;
    for (u32 bg=2;bg<4;++bg)
    {
        const auto& source=row.BG[bg];
        if (!(row.Layers&(1u<<bg)) || source.Type!=DirectBitmap) continue;
        if (!bgPagesLoaded) { engine.GetCaptureInfo_BG(pages); bgPagesLoaded=true; }
        if (ScanoutRangeCaptured(pages,engine.Num ? 7 : 31,source.Map,(source.Size&65535u)*(source.Size>>16)*sizeof(u16))) return true;
    }
    return ScanoutOBJCaptureBacked(engine,row.Layers,row.Display,sprites);
}

// The movie mask still comes from progressive native scanout. Prove
// coverage from the very same row before dispensing with LCD artwork.
bool OpaqueBitmapMovie(const EngineRow& e, u32 line, const u8* memory, u32 bytes)
{
    if ((e.MovieLayer != 4 && e.MovieLayer != 8) || e.MovieHeight != 192 ||
        (e.MovieControl & 511) != line + 1 || !(e.Layers & e.MovieLayer) ||
        (e.Display & 0xe000) || ((e.Layers & 16) && e.OBJCount) ||
        ((e.Blend & 0xc0) && (e.Blend & e.MovieLayer))) return false;
    for (unsigned j = 0; j < 4; ++j)
    {
        if (!(e.Layers & (1u << j))) continue;
        const auto& bg = e.BG[j];
        if (e.MovieLayer == (1u << j))
        {
            // LatchLayer already required an identity transform. Ordinary
            // full-height bitmaps need not be packed as a streamed row.
            if (bg.Type != DirectBitmap || (bg.Size & 65535u) != 256 || bg.Y < 0 ||
                !MovieCoverage::OpaqueRow(memory, bytes, bg.Map + (bg.Y >> 8) * 512)) return false;
            continue;
        }
        const TiledBGSourceLayout layout {bg.Size & 65535u, bg.Size >> 16, bg.Type,
                                          bg.PaletteBase, bg.Tile, bg.Map, 0};
        if (!MovieCoverage::EmptyTextRow(memory, bytes, layout, bg.Y >> 8)) return false;
    }
    return true;
}

bool IsOrdinaryCaptureCompanion(const EngineRow& row,u32 bg)
{
    return row.BG[bg].Type<DirectBitmap && !(row.Control[bg]&64u);
}

bool NeutralLayerEffect(const EngineRow& row)
{
    const u32 mode=(row.Blend>>6u)&3u;
    return !mode || (mode>=2u && !(row.Factors&0x001f0000u));
}

// Each reconstructed plane may carry its own brightness, but a real blend
// needs both operands at the same sample. Prove inactivity from row state
// without reading texels. Transparent pixels can expose any lower layer.
bool MayBlendCaptureLayers(const EngineRow& row,const ScanoutOBJPrefetch* sprites=nullptr)
{
    const u32 targets=(row.Blend>>8)&(row.Layers|32u);
    if (!targets) return false;
    const auto blends=[&](u32 tag,u32 second) {
        return CapturePresentation::ClassifyEffect(tag,second,row.Blend,row.Factors&31u,
            (row.Factors>>8)&31u,0u)==CapturePresentation::Effect::Blend;
    };
    const auto below=[&](u32 key) {
        u32 mask=targets&32u;
        for (u32 bg=0;bg<4;++bg)
            if ((targets&(1u<<bg)) && LayerOrderKey(bg,row.Control[bg]&3u)>key)
                mask|=1u<<bg;
        return mask;
    };
    // OBJ is one resolved layer. Two overlapping sprites cannot blend
    // with each other, even if both target masks include OBJ.
    u32 lastOBJ=0;
    if (sprites && (row.Layers&16u))
        for (u32 i=0;i<sprites->Count;++i)
        {
            const auto& obj=sprites->Objects[i];
            if (obj.Left>=256 || (obj.Flags&8u)) continue;
            const u32 key=LayerOrderKey(4u,obj.Flags&3u);
            if (blends(obj.Flags>>24u,below(key))) return true;
            lastOBJ=std::max(lastOBJ,key);
        }
    for (u32 bg=0;bg<4;++bg)
    {
        if (!(row.Layers&(1u<<bg))) continue;
        const u32 key=LayerOrderKey(bg,row.Control[bg]&3u);
        const u32 second=below(key)|(key<lastOBJ ? targets&16u : 0u);
        if (blends(row.BG[bg].Type==Raster3D ? 64u : 1u<<bg,second)) return true;
    }
    return false;
}

// Only a complete composed scene guarantees opaque texels (including the
// backdrop). A full OBJ alpha coefficient alone cannot prove that.
bool IsIdentityBitmapRow(const ScanoutOBJPrefetch& sprites, u32 y, bool opaqueScene=false)
{
    u32 covered=0, priorityCoverage[4]={};
    for (u32 i=0; i<sprites.Count; ++i)
    {
        const auto& obj=sprites.Objects[i];
        if (obj.Left>=256) continue;
        const u32 priority=obj.Flags&3u;
        if (obj.Format!=2 || (obj.Flags&0xff00000cu)!=0xd0000000u)
        {
            // The prefetch list is in OAM order. Only earlier bitmap pieces
            // with equal or higher priority can hide this entire footprint.
            if (!opaqueScene || (obj.Flags&8u)) return false;
            const u32 left=std::max(0,obj.Left)/8;
            const u32 right=(std::min(256,obj.Right)+7)/8;
            const u32 mask=(~0u<<left)&(~0u>>(32-right));
            u32 above=0;
            for (u32 p=0;p<=priority;++p) above|=priorityCoverage[p];
            if ((above&mask)!=mask) return false;
            continue;
        }
        const u32 width=obj.Size&65535u;
        if (obj.Left<0 || obj.Right>256 || obj.Right-obj.Left!=int(width) ||
            obj.X || (obj.Y&255) || u32(obj.Y>>8)>=(obj.Size>>16) ||
            !CapturePresentation::IdentityMatrix(obj.DX,obj.StepYX,obj.DY,obj.StepYY))
            return false;
        const u32 span=CapturePresentation::IdentityOBJSpan(obj.Left,y,width,
            OBJSourceAddress(obj.Format,obj.Base,obj.Stride,0,obj.Y>>8));
        if (!span) return false;
        covered|=span;
        priorityCoverage[priority]|=span;
    }
    return covered==~0u;
}

bool IsPixelAlignedSprite(const ScanoutOBJ& sprite)
{
    // Integer, one-to-one axis permutations (including quarter turns)
    // are ordinary pixel artwork on the centered grid. Fractional or
    // scaled transforms still require the affine presentation path.
    if ((sprite.X|sprite.Y)&255) return false;
    return (std::abs(sprite.DX)==256 && !sprite.DY && !sprite.StepYX && std::abs(sprite.StepYY)==256) ||
           (!sprite.DX && std::abs(sprite.DY)==256 && std::abs(sprite.StepYX)==256 && !sprite.StepYY);
}

bool HasOrdinaryCaptureForeground(const EngineRow& row, u32 background, const ScanoutOBJPrefetch& sprites, u32 line, u32 display)
{
    if (background!=0 && (row.Layers&1u) && row.BG[0].Type==Raster3D) return false;
    for (u32 bg=0;bg<4;++bg)
    {
        if (bg==background || !(row.Layers&(1u<<bg))) continue;
        const u32 priority=row.Control[bg]&3u, backdropPriority=row.Control[background]&3u;
        if (!IsOrdinaryCaptureCompanion(row,bg) ||
            !CapturePresentation::AboveBitmap(bg,priority,background,backdropPriority)) return false;
    }
    if (!(row.Layers&16u)) return true;
    if (sprites.Line!=line || sprites.Control!=display) return false;
    const u32 backdropPriority=row.Control[background]&3u;
    return std::all_of(sprites.Objects.begin(),sprites.Objects.begin()+sprites.Count,[&](const ScanoutOBJ& sprite) {
        if ((sprite.Flags&0xff00000cu)!=0x10000000u ||
            !CapturePresentation::AboveBitmap(4u,sprite.Flags&3u,background,backdropPriority))
            return false;
        if (!(sprite.Flags&32u)) return true;
        return IsPixelAlignedSprite(sprite);
    });
}

// The endpoint pair is built from the real native winners. Unlike the
// separate opaque UI plane it can represent intervening BGs, translucent
// OBJ and all three window types. Only one input may vary at LCD resolution.
bool CanProbeCapture(const EngineRow& row,u32 background,const ScanoutOBJPrefetch& sprites,u32 line,const GPU2D& engine)
{
    for (u32 bg=0;bg<4;++bg)
        if (bg!=background && (row.Layers&(1u<<bg)) && !IsOrdinaryCaptureCompanion(row,bg))
            return false;
    if (!(row.Layers&16u) && !(engine.DispCnt&0x8000u)) return true;
    if (sprites.Line!=line || sprites.Control!=engine.DispCnt) return false;
    // OAM can keep the mosaic flag set even when the cell is one pixel.
    for (u32 i=0;i<sprites.Count;++i)
    {
        const auto& obj=sprites.Objects[i];
        if (obj.Left>=256) continue;
        if (obj.Format==2 || CapturePresentation::MosaicActive(obj.Flags&4u,
            engine.OBJMosaicSize[0],engine.OBJMosaicSize[1])) return false;
        if ((obj.Flags&32u) && !IsPixelAlignedSprite(obj)) return false;
    }
    return true;
}

bool IsAffineArtwork(const ScanoutOBJ& sprite)
{
    return sprite.Format<2 && (sprite.Flags&0xff00002cu)==0x10000020u && sprite.Left<256;
}

// The ordered LCD compositor keeps the DS material tag separate from
// geometric coverage. These sources must not enter opaque assemblies.
bool IsAffineMaterial(const ScanoutOBJ& sprite)
{
    return sprite.Left<256 && (sprite.Flags&44u)==32u &&
        (sprite.Format==2 || (sprite.Flags>>24)==0x80u);
}

// Intersect a double-size OAM box with the actual source, covering both
// the guest sample and every scaled sample within the native cell.
std::pair<int,int> AffineArtworkSpan(const ScanoutOBJ& sprite,const AffineTileBounds* occupied=nullptr)
{
    int first=0,end=sprite.Right-sprite.Left;
    if (occupied && (occupied->Left>=occupied->Right || occupied->Top>=occupied->Bottom))
        return {sprite.Left,sprite.Left};
    const auto clip=[&](s32 origin,s32 horizontal,s32 vertical,int low,int high,int size) {
        const int before=(std::max(0,horizontal)+std::max(0,vertical)+255)/256;
        const int after=(std::max(0,-horizontal)+std::max(0,-vertical)+255)/256;
        AffineTileBounds::Clip(origin,horizontal,occupied ? low-before-1 : -before,
            occupied ? high+after+1 : size+after,first,end);
    };
    clip(sprite.X,sprite.DX,sprite.StepYX,occupied ? occupied->Left : 0,
        occupied ? occupied->Right : 0,sprite.Size&65535u);
    clip(sprite.Y,sprite.DY,sprite.StepYY,occupied ? occupied->Top : 0,
        occupied ? occupied->Bottom : 0,sprite.Size>>16u);
    return {sprite.Left+first,sprite.Left+end};
}

// The live overlay already excludes windows, active blending and captured OBJ.
// Separate disjoint opaque affine sources in front of BG0. Any ordinary OBJ
// crossing them must win by priority or OAM order, so the native sample under
// an affine sprite can only be the raster or the backdrop.
bool CanSeparateLiveArtwork(const EngineRow& row,const ScanoutOBJPrefetch& sprites)
{
    if (row.OBJMosaic || ((row.Blend&128u) && (row.Factors>>16u))) return false;
    for (u32 i=0;i<sprites.Count;++i)
    {
        const auto& affine=sprites.Objects[i];
        if (affine.Left>=256) continue;
        if (affine.Format>=2 || (affine.Flags&0xff00000cu)!=0x10000000u) return false;
        if (!IsAffineArtwork(affine)) continue;
        if ((affine.Flags&3u)>(row.Control[0]&3u)) return false;
        const auto [left,right]=AffineArtworkSpan(affine);
        if (left>=right) continue;
        for (u32 j=0;j<sprites.Count;++j)
        {
            const auto& obj=sprites.Objects[j];
            if (i==j || obj.Right<=left || obj.Left>=right || obj.Left>=256) continue;
            if (IsAffineArtwork(obj))
            {
                if (j<i) continue;
                const auto [x,end]=AffineArtworkSpan(obj);
                if (x<end && end>left && x<right) return false;
            }
            else if ((obj.Flags&3u)>(affine.Flags&3u) ||
                     ((obj.Flags&3u)==(affine.Flags&3u) && j>i)) return false;
        }
    }
    return true;
}

bool ArtworkWindowsAreInert(const EngineRow& row,const ScanoutOBJPrefetch& sprites,u32 line,u32 display)
{
    if (row.Display&0x6000u) return false; // Rectangular windows keep their existing route.
    if (!(row.Display&0x8000u)) return true;
    // Even without an OBJ window sprite, WINOUT applies to the whole row.
    // Require an unrestricted outside for the enabled layers and effects.
    const u32 required=row.Layers | ((row.Blend&0xc0u) ? 32u : 0u);
    if ((row.WinRegs&required)!=required || sprites.Line!=line || sprites.Control!=display) return false;
    // Do not inspect VRAM or infer transparency. A possible mask operand is
    // enough to withhold this row from the complete artwork LCD product.
    return std::none_of(sprites.Objects.begin(),sprites.Objects.begin()+sprites.Count,
        [](const ScanoutOBJ& sprite) { return (sprite.Flags&8u) && sprite.Left<256; });
}

bool CenteringMovesAffineTexels(s32 origin, s32 step, s32 verticalStep)
{
    const s32 offset=(step+verticalStep)>>1;
    return offset && ((step&255) || u32((origin&255)+offset)>=256u);
}

void Require(bool ok, const char* message)
{
    if (!ok) throw std::runtime_error(message);
}
}

struct VulkanScanoutRenderer::Inputs : VulkanScanoutLayout::FrameInput {};

// Compose a retained capture with the separate, reconstructed ordinary UI.
// A submitted scanout keeps these buffers live until the layer fence retires.
// Cache the two LCD endpoints in device memory. Only the LCD slot in
// scanout's presentation buffer is writable here, never its capture banks.
class VulkanCaptureCrossfade
{
public:
    explicit VulkanCaptureCrossfade(const Vulkan::Context& context) : Context(context) {}
    ~VulkanCaptureCrossfade()
    {
        const auto device = Context.GetDevice();
        if (Pipeline) vkDestroyPipeline(device, Pipeline, nullptr);
        if (Layout) vkDestroyPipelineLayout(device, Layout, nullptr);
        if (Pool) vkDestroyDescriptorPool(device, Pool, nullptr);
        if (SetLayout) vkDestroyDescriptorSetLayout(device, SetLayout, nullptr);
        Vulkan::DestroyBuffer(device, Pair);
    }

    bool Init()
    {
        const auto device = Context.GetDevice();
        const VkDescriptorSetLayoutBinding bindings[] {
            {0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
            {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}};
        const VkDescriptorSetLayoutCreateInfo info {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,2,bindings};
        if (vkCreateDescriptorSetLayout(device,&info,nullptr,&SetLayout)!=VK_SUCCESS) return false;
        const VkPushConstantRange constants {VK_SHADER_STAGE_COMPUTE_BIT,0,7*sizeof(u32)};
        const VkPipelineLayoutCreateInfo layout {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
        if (vkCreatePipelineLayout(device,&layout,nullptr,&Layout)!=VK_SUCCESS) return false;
        const VkDescriptorPoolSize size {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,2};
        const VkDescriptorPoolCreateInfo pool {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&size};
        if (vkCreateDescriptorPool(device,&pool,nullptr,&Pool)!=VK_SUCCESS) return false;
        const VkDescriptorSetAllocateInfo alloc {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
        if (vkAllocateDescriptorSets(device,&alloc,&Set)!=VK_SUCCESS) return false;
        const auto shader = VulkanShaders::CaptureCrossfadeBlend();
        Pipeline = Vulkan::CreateComputePipeline(Context,Layout,shader,"CaptureCrossfade");
        return Pipeline != VK_NULL_HANDLE;
    }

    bool PrepareImages(VkDescriptorBufferInfo lcd, u32 scale)
    {
        if (Pair.Handle) return true;
        const auto device = Context.GetDevice();
        Bytes = Area * scale * scale * sizeof(u32);
        if (!Vulkan::CreateDeviceBuffer(Context, Pair, 2*Bytes,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return false;
        lcd.range = 4*Bytes;
        const VkDescriptorBufferInfo pair {Pair.Handle,0,Pair.Size};
        const VkWriteDescriptorSet writes[] {
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,0,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&pair,nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,1,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&lcd,nullptr}};
        vkUpdateDescriptorSets(device,2,writes,0,nullptr);
        return true;
    }

    void Record(VkCommandBuffer cmd, u32 slot, u32 scale, VkBuffer lcd,
                VkDescriptorBufferInfo filtered, const CaptureCrossfade::Blend& plan)
    {
        constexpr auto stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
        const auto barrier = [&](VkAccessFlags from, VkAccessFlags to) {
            const VkMemoryBarrier memory {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,from,to};
            vkCmdPipelineBarrier(cmd,stages,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&memory,0,nullptr,0,nullptr);
        };
        constexpr auto writes = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        if (plan.First)
        {
            barrier(writes | VK_ACCESS_SHADER_READ_BIT,VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
            const VkBufferCopy a {(slot^2u)*Bytes,0,Bytes}, b {filtered.offset,Bytes,Bytes};
            vkCmdCopyBuffer(cmd,lcd,Pair.Handle,1,&a);
            vkCmdCopyBuffer(cmd,filtered.buffer,Pair.Handle,1,&b);
        }
        barrier(writes,VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        const u32 params[] {plan.Cuts[0],plan.Cuts[1],plan.Cuts[2],scale,plan.Initial,plan.Alternate,slot};
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,Pipeline);
        vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
        vkCmdPushConstants(cmd,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(params),params);
        vkCmdDispatch(cmd,32*scale,24*scale,1);
        barrier(VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT);
    }

private:
    const Vulkan::Context& Context;
    Vulkan::Buffer Pair;
    VkDeviceSize Bytes = 0;
    VkDescriptorPool Pool = VK_NULL_HANDLE;
    VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
    VkDescriptorSet Set = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    VkPipeline Pipeline = VK_NULL_HANDLE;
};

class VulkanScanoutCaptureOverlay
{
public:
    VulkanScanoutCaptureOverlay(const Vulkan::Context& context, u32 scale, RendererSettings::GLScaleAlgorithm filter)
        : Context(context), Scale(scale), Artwork(context,256,192,scale,2,filter) {}

    ~VulkanScanoutCaptureOverlay()
    {
        const auto device=Context.GetDevice();
        if (Pipeline) vkDestroyPipeline(device,Pipeline,nullptr);
        if (Layout) vkDestroyPipelineLayout(device,Layout,nullptr);
        if (Pool) vkDestroyDescriptorPool(device,Pool,nullptr);
        if (SetLayout) vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    }

    bool Init(VkDescriptorBufferInfo nativeUI, VkDescriptorBufferInfo base, VkDescriptorBufferInfo rows,
              VkDescriptorBufferInfo exact={}, VkDescriptorBufferInfo probes={})
    {
        const bool endpoints=probes.buffer!=VK_NULL_HANDLE;
        if (!endpoints && !Artwork.InitForeground(nativeUI)) return false;
        const u32 count=endpoints ? 6u : 4u;
        const auto device=Context.GetDevice();
        VkDescriptorSetLayoutBinding bindings[6];
        for (u32 i=0;i<count;++i) bindings[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
        const VkDescriptorSetLayoutCreateInfo setInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,count,bindings};
        if (vkCreateDescriptorSetLayout(device,&setInfo,nullptr,&SetLayout)!=VK_SUCCESS) return false;
        const VkPushConstantRange constants {VK_SHADER_STAGE_COMPUTE_BIT,0,3*sizeof(u32)};
        const VkPipelineLayoutCreateInfo layoutInfo {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
        if (vkCreatePipelineLayout(device,&layoutInfo,nullptr,&Layout)!=VK_SUCCESS) return false;
        // The same command buffer can display one bank and prepare the next.
        const u32 sets=endpoints ? 2u : 1u;
        const VkDescriptorPoolSize descriptors {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,count*sets};
        const VkDescriptorPoolCreateInfo poolInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,sets,1,&descriptors};
        if (vkCreateDescriptorPool(device,&poolInfo,nullptr,&Pool)!=VK_SUCCESS) return false;
        const VkDescriptorSetAllocateInfo alloc {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
        if (vkAllocateDescriptorSets(device,&alloc,&Set)!=VK_SUCCESS) return false;
        if (endpoints && vkAllocateDescriptorSets(device,&alloc,&ReaderSet)!=VK_SUCCESS) return false;
        Retained=base;
        const VkDescriptorBufferInfo inputs[] {base,rows,exact,probes};
        const u32 indices[]{0,2,4,5};
        VkWriteDescriptorSet writes[4];
        for (u32 i=0;i<count-2;++i)
            writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,indices[i],0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,inputs+i,nullptr};
        vkUpdateDescriptorSets(device,count-2,writes,0,nullptr);
        if (endpoints)
        {
            for (auto& write:writes) write.dstSet=ReaderSet;
            vkUpdateDescriptorSets(device,count-2,writes,0,nullptr);
        }
        Pipeline=endpoints ?
            Vulkan::CreateSizedComputePipeline(Context,Layout,ScanoutCaptureEndpointsShader(),"ScanoutCaptureEndpoints",std::array{Scale}) :
            Vulkan::CreateSizedComputePipeline(Context,Layout,ScanoutCaptureOverlayShader(),"ScanoutCaptureOverlay",std::array{Scale});
        return Pipeline!=VK_NULL_HANDLE;
    }

    // The previous bank already contains the filtered, pre-master picture.
    // Apply only the receiving LCD's per-line brightness, without running a scaler.
    void RestoreLCD(VkCommandBuffer command,u32 screen,VkDescriptorBufferInfo source,VkDescriptorBufferInfo output) const
    {
        const VkWriteDescriptorSet writes[] {
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,ReaderSet,1,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&source,nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,ReaderSet,3,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&output,nullptr}};
        vkUpdateDescriptorSets(Context.GetDevice(),2,writes,0,nullptr);
        Begin(command);
        Dispatch(command,screen,0,1,true);
        Finish(command);
    }

    void Record(VkCommandBuffer command, VkDescriptorBufferInfo output, u32 screens,u32 engines,
                VulkanFinalUpscale* scaler=nullptr,VkBuffer input=VK_NULL_HANDLE,u32 producer=0,
                VkDescriptorBufferInfo underlay={}) const
    {
        Begin(command);
        // A clean raster uses the same pair filter as a live 3D frame,
        // but the ordinary overlay shader owns the output and LCD routing.
        const bool endpoints=scaler && !underlay.buffer;
        VkDescriptorBufferInfo filtered {};
        if (underlay.buffer)
        {
            assert(scaler && engines==1u && (screens==1u || screens==2u));
            filtered=scaler->RecordEndpointPair(command,0,
                {input,LiveBlackWords*sizeof(u32),Area*sizeof(u32)},
                {input,LiveWhiteWords*sizeof(u32),Area*sizeof(u32)});
            engines=0;
        }
        else if (!scaler)
        {
            if (engines==3u) Artwork.RecordForeground(command);
            else Artwork.RecordForeground(command,engines>>1u);
            filtered=Artwork.GetForegroundInfo();
        }
        // Reuse the final scaler after Hybrid has consumed its fallback.
        // Each LCD reads the same transient pair before the next overwrites it.
        bool bound=false;
        for (u32 screen=0;screen<2;++screen)
        {
            if (endpoints && !(screens&(1u<<screen))) continue;
            if (endpoints)
                filtered=scaler->RecordEndpointPair(command,screen,
                    {input,HybridBlackWords*sizeof(u32),2*Area*sizeof(u32)},
                    {input,HybridWhiteWords*sizeof(u32),2*Area*sizeof(u32)});
            if (!bound)
            {
                const VkWriteDescriptorSet writes[] {
                    {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,1,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&filtered,nullptr},
                    {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,3,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&output,nullptr},
                    {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,0,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,underlay.buffer ? &underlay : &Retained,nullptr}};
                vkUpdateDescriptorSets(Context.GetDevice(),3,writes,0,nullptr);
                bound=true;
            }
            const VkMemoryBarrier reconstructed {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
                VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT};
            vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&reconstructed,0,nullptr,0,nullptr);
            Dispatch(command,endpoints ? screen : screens,endpoints ? producer : engines,
                     !endpoints && screens==3u ? 2 : 1,false);
            if (!endpoints) break;
        }
        Finish(command);
    }

private:
    static void Begin(VkCommandBuffer command)
    {
        const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
            VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
    }

    void Dispatch(VkCommandBuffer command,u32 screen,u32 control,u32 count,bool restore) const
    {
        const auto set=restore ? ReaderSet : Set;
        vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Pipeline);
        vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&set,0,nullptr);
        const u32 parameters[]{screen,control,u32(restore)};
        vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(parameters),parameters);
        vkCmdDispatch(command,32*Scale,24*Scale,count);
    }

    static void Finish(VkCommandBuffer command)
    {
        const VkMemoryBarrier visible {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT};
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&visible,0,nullptr,0,nullptr);
    }

    const Vulkan::Context& Context;
    const u32 Scale;
    VulkanNativeLayerUpscale Artwork;
    VkDescriptorBufferInfo Retained {};
    VkDescriptorSet ReaderSet = VK_NULL_HANDLE;
    VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
    VkDescriptorPool Pool = VK_NULL_HANDLE;
    VkDescriptorSet Set = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    VkPipeline Pipeline = VK_NULL_HANDLE;
};

// Blend the collar outside a small transformed-sprite region into the
// completed-screen filter. The sprite and its filter footprint stay entirely
// inside the unblended core. Both inputs have already composed the DS layers.
class VulkanScanoutArtworkPatch
{
public:
    explicit VulkanScanoutArtworkPatch(const Vulkan::Context& context) : Context(context) {}
    ~VulkanScanoutArtworkPatch()
    {
        const auto device=Context.GetDevice();
        Vulkan::DestroyBuffer(device,Coverage);
        if (Pipeline) vkDestroyPipeline(device,Pipeline,nullptr);
        if (Layout) vkDestroyPipelineLayout(device,Layout,nullptr);
        if (Pool) vkDestroyDescriptorPool(device,Pool,nullptr);
        if (SetLayout) vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    }

    bool Init()
    {
        const auto device=Context.GetDevice();
        if (!Vulkan::CreateHostBuffer(Context,Coverage,2*LocalizedArtworkCoverage::Area*sizeof(u32),
                                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) return false;
        VkDescriptorSetLayoutBinding bindings[3];
        for (u32 i=0;i<3;++i) bindings[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
        const VkDescriptorSetLayoutCreateInfo setInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,3,bindings};
        if (vkCreateDescriptorSetLayout(device,&setInfo,nullptr,&SetLayout)!=VK_SUCCESS) return false;
        const VkPushConstantRange constants {VK_SHADER_STAGE_COMPUTE_BIT,0,15*sizeof(u32)};
        const VkPipelineLayoutCreateInfo layoutInfo {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
        if (vkCreatePipelineLayout(device,&layoutInfo,nullptr,&Layout)!=VK_SUCCESS) return false;
        const VkDescriptorPoolSize descriptors {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,3};
        const VkDescriptorPoolCreateInfo poolInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&descriptors};
        if (vkCreateDescriptorPool(device,&poolInfo,nullptr,&Pool)!=VK_SUCCESS) return false;
        const VkDescriptorSetAllocateInfo alloc {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
        if (vkAllocateDescriptorSets(device,&alloc,&Set)!=VK_SUCCESS) return false;
        Pipeline=Vulkan::CreateSizedComputePipeline(Context,Layout,VulkanShaders::ScanoutArtworkPatch(),"ScanoutArtworkPatch",std::array<u32,0>{});
        return Pipeline!=VK_NULL_HANDLE;
    }

    void Begin(VkCommandBuffer command,VkDescriptorBufferInfo source,VkDescriptorBufferInfo output) const
    {
        const VkDescriptorBufferInfo buffers[]{source,output,{Coverage.Handle,0,Coverage.Size}};
        VkWriteDescriptorSet writes[3];
        for (u32 i=0;i<3;++i) writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i,0,1,
            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,buffers+i,nullptr};
        vkUpdateDescriptorSets(Context.GetDevice(),3,writes,0,nullptr);
        const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
            VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
        vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Pipeline);
        vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
    }

    void Record(VkCommandBuffer command,u32 x,u32 y,u32 right,u32 bottom,
                std::array<u32,4> marker,u32 scale,u32 screen,u32 slot,
                LocalizedArtworkCoverage::Padding padding,const LocalizedArtworkCoverage* coverage)
    {
        // BeginLayerPresentation retired the previous use of both LCD slots.
        if (coverage)
        {
            // Host-visible video memory can be write-combined. Do all the
            // overlap comparisons in cached RAM, then upload sequentially.
            Cells.resize(LocalizedArtworkCoverage::Area);
            coverage->Rasterize(Cells.data(),padding);
            std::memcpy(static_cast<u32*>(Coverage.Mapped)+screen*Cells.size(),Cells.data(),Cells.size()*sizeof(u32));
        }
        const u32 left=marker[2] ? std::min(x,marker[0]) : x;
        const u32 top=marker[3] ? std::min(y,marker[1]) : y;
        const u32 parameters[]{x*scale,y*scale,right*scale,bottom*scale,
            marker[0]*scale,marker[1]*scale,marker[2]*scale,marker[3]*scale,left*scale,top*scale,scale,screen,slot,u32(padding.Collar),u32(coverage!=nullptr)};
        vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(parameters),parameters);
        vkCmdDispatch(command,((std::max(right,marker[2])-left)*scale+7)/8,
            ((std::max(bottom,marker[3])-top)*scale+7)/8,1);
    }

    void End(VkCommandBuffer command) const
    {
        const VkMemoryBarrier visible {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
            VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT};
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            0,1,&visible,0,nullptr,0,nullptr);
    }

private:
    const Vulkan::Context& Context;
    VkDescriptorSetLayout SetLayout=VK_NULL_HANDLE;
    VkDescriptorPool Pool=VK_NULL_HANDLE;
    VkDescriptorSet Set=VK_NULL_HANDLE;
    Vulkan::Buffer Coverage;
    std::vector<u32> Cells;
    VkPipelineLayout Layout=VK_NULL_HANDLE;
    VkPipeline Pipeline=VK_NULL_HANDLE;
};

class VulkanScanoutFilteredCapture
{
public:
    VulkanScanoutFilteredCapture(const Vulkan::Context& context,u32 scale)
        : Context(context), Scale(scale), Filter(context,scale) {}

    ~VulkanScanoutFilteredCapture()
    {
        const auto device=Context.GetDevice();
        if (Pipeline) vkDestroyPipeline(device,Pipeline,nullptr);
        if (Layout) vkDestroyPipelineLayout(device,Layout,nullptr);
        if (Pool) vkDestroyDescriptorPool(device,Pool,nullptr);
        if (SetLayout) vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    }

    bool Init(RendererSettings::GLScaleAlgorithm algorithm,const std::string& shader,
              VkDescriptorBufferInfo operands,VkDescriptorBufferInfo capture)
    {
        if (!Filter.Init(algorithm)) return false;
        const auto device=Context.GetDevice();
        VkDescriptorSetLayoutBinding bindings[3];
        for (u32 i=0;i<3;++i) bindings[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
        const VkDescriptorSetLayoutCreateInfo setInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,3,bindings};
        if (vkCreateDescriptorSetLayout(device,&setInfo,nullptr,&SetLayout)!=VK_SUCCESS) return false;
        const VkPushConstantRange constants {VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(u32)};
        const VkPipelineLayoutCreateInfo layoutInfo {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
        if (vkCreatePipelineLayout(device,&layoutInfo,nullptr,&Layout)!=VK_SUCCESS) return false;
        const VkDescriptorPoolSize descriptors {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,3};
        const VkDescriptorPoolCreateInfo poolInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&descriptors};
        if (vkCreateDescriptorPool(device,&poolInfo,nullptr,&Pool)!=VK_SUCCESS) return false;
        const VkDescriptorSetAllocateInfo alloc {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
        if (vkAllocateDescriptorSets(device,&alloc,&Set)!=VK_SUCCESS) return false;
        const VkDescriptorBufferInfo inputs[] {operands,capture};
        VkWriteDescriptorSet writes[2];
        for (u32 i=0;i<2;++i) writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i+1,0,1,
            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,inputs+i,nullptr};
        vkUpdateDescriptorSets(device,2,writes,0,nullptr);
        Pipeline=Vulkan::CreateSizedComputePipeline(Context,Layout,shader,"ScanoutFilteredCapture",std::array{Scale});
        return Pipeline!=VK_NULL_HANDLE;
    }

    bool FilterSource(VkDescriptorBufferInfo source)
    {
        if (!Filter.RenderSingleGPU(0,source)) return false;
        const auto pixels=Filter.GetGPUOutput(0);
        const VkWriteDescriptorSet write {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,0,0,1,
            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&pixels,nullptr};
        vkUpdateDescriptorSets(Context.GetDevice(),1,&write,0,nullptr);
        return true;
    }

    void Record(VkCommandBuffer command,u32 control) const
    {
        const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
            VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
        vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Pipeline);
        vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
        vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(control),&control);
        vkCmdDispatch(command,32*Scale,24*Scale,1);
        const VkMemoryBarrier visible {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT};
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&visible,0,nullptr,0,nullptr);
    }

private:
    const Vulkan::Context& Context;
    const u32 Scale;
    VulkanFinalUpscale Filter;
    VkDescriptorSetLayout SetLayout=VK_NULL_HANDLE;
    VkDescriptorPool Pool=VK_NULL_HANDLE;
    VkDescriptorSet Set=VK_NULL_HANDLE;
    VkPipelineLayout Layout=VK_NULL_HANDLE;
    VkPipeline Pipeline=VK_NULL_HANDLE;
};

class VulkanScanoutOrdinaryLayers
{
public:
    VulkanScanoutOrdinaryLayers(const Vulkan::Context& context,u32 scale,u32 planes,RendererSettings::GLScaleAlgorithm algorithm)
        : Context(context), Scale(scale), Planes(planes), Layers(context,256,192,scale,planes,algorithm) {}

    ~VulkanScanoutOrdinaryLayers()
    {
        const auto device=Context.GetDevice();
        for (const auto pipeline : Pipelines) if (pipeline) vkDestroyPipeline(device,pipeline,nullptr);
        if (Layout) vkDestroyPipelineLayout(device,Layout,nullptr);
        if (Pool) vkDestroyDescriptorPool(device,Pool,nullptr);
        if (SetLayout) vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
        if (Sampler) vkDestroySampler(device,Sampler,nullptr);
    }

    u32 PlaneCount() const { return Planes; }
    VkDescriptorBufferInfo GetInfo() const { return Layers.GetInfo(); }

    bool Init(VkDescriptorBufferInfo native,VkDescriptorBufferInfo rows,VkDescriptorBufferInfo outputs)
    {
        const VkDescriptorBufferInfo colors {native.buffer,OrdinaryLayerWords*sizeof(u32),
            Planes*Area*sizeof(VulkanNativeLayerPixel)};
        if (!Layers.Init(colors,true)) return false;
        const auto device=Context.GetDevice();
        VkSamplerCreateInfo sampler {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sampler.addressModeU=sampler.addressModeV=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(device,&sampler,nullptr,&Sampler)!=VK_SUCCESS) return false;
        VkDescriptorSetLayoutBinding bindings[5];
        for (u32 i=0;i<4;++i) bindings[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
        bindings[4]={4,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,&Sampler};
        const VkDescriptorSetLayoutCreateInfo setInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,5,bindings};
        if (vkCreateDescriptorSetLayout(device,&setInfo,nullptr,&SetLayout)!=VK_SUCCESS) return false;
        const VkPushConstantRange constants {VK_SHADER_STAGE_COMPUTE_BIT,0,3*sizeof(u32)};
        const VkPipelineLayoutCreateInfo layoutInfo {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&constants};
        if (vkCreatePipelineLayout(device,&layoutInfo,nullptr,&Layout)!=VK_SUCCESS) return false;
        const VkDescriptorPoolSize sizes[] {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,4},{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1}};
        const VkDescriptorPoolCreateInfo poolInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,2,sizes};
        if (vkCreateDescriptorPool(device,&poolInfo,nullptr,&Pool)!=VK_SUCCESS) return false;
        const VkDescriptorSetAllocateInfo alloc {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
        if (vkAllocateDescriptorSets(device,&alloc,&Set)!=VK_SUCCESS) return false;
        const VkDescriptorBufferInfo buffers[] {Layers.GetInfo(),native,rows,outputs};
        VkWriteDescriptorSet writes[4];
        for (u32 i=0;i<4;++i) writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i,0,1,
            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,buffers+i,nullptr};
        vkUpdateDescriptorSets(device,4,writes,0,nullptr);
        return true;
    }

    bool BindRaster(const std::string& constants,const std::optional<VulkanRenderer3D::RasterImage>& raster)
    {
        HasRaster=raster && raster->View && raster->Extent.width==256*Scale && raster->Extent.height==192*Scale;
        auto& pipeline=Pipelines[HasRaster];
        if (!pipeline)
            pipeline=Vulkan::CreateSizedComputePipeline(Context,Layout,ScanoutOrdinaryShader(constants,HasRaster),
                HasRaster ? "ScanoutOrdinaryLayers" : "ScanoutOrdinaryLayers2D",std::array{Scale});
        if (!pipeline) return false;
        if (HasRaster)
        {
            const VkDescriptorImageInfo view {VK_NULL_HANDLE,raster->View,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            const VkWriteDescriptorSet write {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,4,0,1,
                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&view,nullptr,nullptr};
            vkUpdateDescriptorSets(Context.GetDevice(),1,&write,0,nullptr);
        }
        return true;
    }

    void Record(VkCommandBuffer command,u32 slot,bool capture,u32 mixedScreens) const
    {
        for (u32 plane=0;plane<Planes;++plane)
            if (!mixedScreens || (mixedScreens&(1u<<plane))) Layers.RecordPlane(command,plane,false);
        const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
            VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&ready,0,nullptr,0,nullptr);
        vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,Pipelines[HasRaster]);
        vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
        const u32 params[]{slot,u32(capture),mixedScreens};
        vkCmdPushConstants(command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(params),params);
        vkCmdDispatch(command,32*Scale,24*Scale,capture ? 3 : 2);
        const VkMemoryBarrier visible {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT};
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&visible,0,nullptr,0,nullptr);
    }

private:
    const Vulkan::Context& Context;
    const u32 Scale,Planes;
    VulkanNativeLayerUpscale Layers;
    bool HasRaster=false;
    VkSampler Sampler=VK_NULL_HANDLE;
    VkDescriptorSetLayout SetLayout=VK_NULL_HANDLE;
    VkDescriptorPool Pool=VK_NULL_HANDLE;
    VkDescriptorSet Set=VK_NULL_HANDLE;
    VkPipelineLayout Layout=VK_NULL_HANDLE;
    std::array<VkPipeline,2> Pipelines {};
};

VulkanScanoutRenderer::VulkanScanoutRenderer(NDS& nds) : VulkanScanoutRenderer(nds,{}) {}

VulkanScanoutRenderer::VulkanScanoutRenderer(NDS& nds, PresentationLimits limits)
    : Renderer(nds.GPU), Limits(limits), Batch(std::make_unique<Inputs>())
{
    Rend3D = std::make_unique<VulkanRenderer3D>(GPU.GPU3D, Context);
}

VulkanRenderer3D& VulkanScanoutRenderer::Raster() { return static_cast<VulkanRenderer3D&>(*Rend3D); }

std::optional<VulkanRenderer3D::RasterImage> VulkanScanoutRenderer::LCDRaster()
{
    if (!Native3DForLCD)
        if (const auto enhanced=Raster().GetScaledRasterImage()) return enhanced;
    return Raster().GetNativePresentationRaster(/*forCapture=*/false);
}

VulkanScanoutRenderer::~VulkanScanoutRenderer()
{
    if (Context.GetDevice()) {
        vkDeviceWaitIdle(Context.GetDevice());
        Windows.clear();
        ReleaseLayerPresentation();
        for (auto& saved:SavedCopies) Vulkan::DestroyBuffer(Context.GetDevice(),saved.Buffer);
        Vulkan::DestroyBuffer(Context.GetDevice(), HostLCD);
        Vulkan::DestroyBuffer(Context.GetDevice(), HostCapture);
        Vulkan::DestroyBuffer(Context.GetDevice(), CheckpointCapture);
    }
    if (Movies && GPU.MovieObserver==&Movies->Detector) GPU.MovieObserver = nullptr;
    Movies.reset();
    Wide.reset();
    FinalUpscale.reset();
    FinalResolve.reset();
    Presentation.reset();
    Pass.reset();
    Rend3D.reset(); // the device is owned by this derived class
}

bool VulkanScanoutRenderer::Init()
{
    if (!Context.Init() || !Raster().Init()) return false;
    Raster().SetNativePresentationEnabled(true);
    Raster().SetNativeRasterSampled(true);
    Raster().DisableEagerReadback();
    ScanoutPipelines = std::make_unique<VulkanScanoutPipelines>(Context);
    if (!ScanoutPipelines->Init()) return false;
    Pass = std::make_unique<VulkanScanoutPass>(*ScanoutPipelines);
    if (!Pass->Init({VulkanScanoutProgram::Native}, sizeof(Inputs), NativeOutputBytes)) return false;
    Platform::Log(Platform::LogLevel::Info, "Vulkan GPU scanout active (native resolution)\n");
    return true;
}

void VulkanScanoutRenderer::Reset()
{
    ResetScanout(false);
}

void VulkanScanoutRenderer::ResetScanout(bool resume)
{
    Crossfade.Reset();
    CrossfadeRowsValid = true;
    vkDeviceWaitIdle(Context.GetDevice());
    Require(Pass->Wait() && (!Presentation || Presentation->Wait()), "Vulkan scanout reset wait failed");
    Raster().Reset();
    if (Movies) Movies->Reset();
    if (Wide) Wide->Reset(resume && FrameRowsSubmitted ?
        VulkanWideScene::ResetMode::Resume : VulkanWideScene::ResetMode::Clear);
    if (ArtworkCache) ArtworkCache->Reset();
    for (auto& key:SpritePlaneKeys) key.clear();
    ConnectedArtwork={};
    if (BackgroundCache) BackgroundCache->Reset();
    BackgroundMemoryRevision.fill(~0ull);
    WidePrepared=false;
    if (FinalResolve) FinalResolve->Invalidate();
    CopiedCaptures.Reset();
    for (auto& saved:SavedCopies)
    {
        saved.Rows.clear();
        saved.Pending={};
    }
    EnhancedChunks = {};
    PrecisionCaptureRows = {};
    ResolvedCaptureRows = {};
    FilteredCaptureRows=0;
    FilteredCaptureBankMask=0;
    ResetOrdinaryFrame();
    OrdinaryProductsSlot=-1;
    Fragmentation.Clear();
    FragmentedRows={};
    CheckpointChunks = {};
    BackBuffer = 0;
    First = Last = LastRasterY = -1;
    HistoryBGBytes = 0;
    DirtyChunks = {};
    BatchWrites = {};
    RemapReadbacks = {};
    StagedCapture = {};
    FirstValidCaptureLine = {};
    BankInputs.clear();
    VisualFeedback.clear();
    TrackCaptureWrites = {};
    PendingCaptureBlocks = 0;
    Ready = {};
    FrameRowsSubmitted = false;
    RetainedLCDRows = {};
    ArtworkRows = {};
    ArtworkFootprints = {};
    SpriteFootprints = {};
    ForegroundPanes = {};
    ReconstructedArtworkScreens=0;
    ArtworkNeedsGeometryScreens=RequiredArtworkScreens=0;
    MaskedEdgeRows = {};
    MaskedEdgeCandidates=0;
    MaskedBackgroundCandidates=0;
    CaptureOverlayModes = {};
    CaptureOverlayRows = {};
    CaptureEndpointRows = {};
    ActiveCaptureBank.reset();
    FinalReady = {};
    LayerReady = {};
    HybridLiveRows = {};
    LiveCaptureOverlayRows.reset();
    LiveArtworkBlocked=false;
    HybridLiveRasterRevision = 0;
    HybridLiveRasterChanged = false;
    CapturePresentationBanks = {};
    HybridLCDCaptures = {};
    IdentityOBJRows.reset();
    CaptureDisplayBanks = {};
    for (auto& image:DisplayImages)
    {
        image.Reset();
        image.Reads.clear();
    }
    CaptureDisplayRows.reset();
    WholeSceneCaptureRows = {};
    NativeWhiteCaptureBanks.reset();
    WhiteReleaseCarry = {};
    LiveCaptureOverlayScreens = PreviousCaptureOverlayScreens = 0;
    LiveCaptureOverlayFrames = 0;
    HybridFallbackScreens = HybridEndpointScreens = FinalFilterScreens = 0;
    PresentationPrepared = false;
    Regions = {};
    JoinedBGEnds.reset();
    Prefetch = {};
    PrefetchedMainOBJMap = {};
    CaptureOBJMaps = {};
    MovieOBJMaps = {};
    OpaqueMovieRows = {};
    ObjectCount = 0;
    CaptureDownloads = LCDDownloads = 0;
    CaptureStages = CaptureStageHits = 0;
    CleanLegacyRows = {};
    CleanLegacyFrames = 0;
    NativeStackForegroundRows = false;
    NativeStackForegroundFrames = 0;
    NativeStackProductsSlot = -1;
}

void VulkanScanoutRenderer::Stop() { VBlank(); }

void VulkanScanoutRenderer::SetRenderSettings(RendererSettings& settings)
{
    Context.GPUProfiling = settings.VulkanGPUProfiling;
    Crossfade.Reset();
    VkPhysicalDeviceProperties properties {};
    vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(), &properties);
    const int maximum = VulkanRenderer3D::MaxRasterScale(properties.limits, WideMelon::Width(), WideMelon::Height());
    const VkDeviceSize storageRange=std::min<VkDeviceSize>(Limits.StorageRange,properties.limits.maxStorageBufferRange);
    const u32 layerBindings=std::min({Limits.LayerStorageBindings,properties.limits.maxPerStageDescriptorStorageBuffers,
                                     properties.limits.maxDescriptorSetStorageBuffers});
    const auto fits=[storageRange](u32 scale, bool capture, bool foreground, bool maskedEdges) {
        const VkDeviceSize samples=scale*scale;
        const VkDeviceSize output=(CaptureBase+(capture ? EnhancedWords-CaptureBase : 0)+
            (foreground ? CaptureBase : 0)+(maskedEdges ? 2*Area : 0))*samples*sizeof(u32);
        const VkDeviceSize input=sizeof(Inputs)+(capture ? 2*Area*samples*sizeof(u32) : 0);
        return std::max(output,input)<=storageRange;
    };
    u32 scale = std::clamp(settings.ScaleFactor, 1, maximum);
    while (scale>1 && !fits(scale,false,false,false)) --scale;
    const bool nativeFiltered = scale==1 && settings.TextureFilter.Filtered();
    const bool retain = ((settings.VulkanHighResolutionCapture && scale>1) || nativeFiltered) && fits(scale,true,false,false);
    const bool diagnostic=settings.WholeScene2D.DebugTint && settings.VulkanFinalNativeUpscale &&
        settings.VulkanFinal3DResolve && !settings.VulkanOrdinaryLayerReconstruction;
    const float ssaoStrength = settings.EffectiveSSAOStrength();
    const bool ssao = ssaoStrength > 0.0f;
    const bool enhanced = scale>1 || retain || ((diagnostic || ssao) && fits(scale,false,false,false));
    const bool highRes = settings.VulkanFinal3DResolve && settings.VulkanFinalNativeUpscale &&
        !settings.VulkanOrdinaryLayerReconstruction &&
        settings.VulkanSceneMode == RendererSettings::WholeScene2DScaleMode::HighResCompositor &&
        RendererSettings::SupportsVulkanHybrid(scale);
    const bool conservative = settings.VulkanSceneMode==RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    const bool overlay = settings.VulkanSceneMode==RendererSettings::WholeScene2DScaleMode::OverlayOperatorUpscale;
    SourceDiagnostic=diagnostic ? conservative ? 2u : overlay ? 3u : 1u : 0u;
    const bool wantsHybrid = (conservative || overlay) && settings.VulkanFinalNativeUpscale && settings.VulkanFinal3DResolve &&
        !settings.VulkanOrdinaryLayerReconstruction && RendererSettings::SupportsVulkanHybrid(scale);
    const bool nativeStack = settings.VulkanSceneMode==RendererSettings::WholeScene2DScaleMode::LegacyNativeUpscale &&
        settings.VulkanFinalNativeUpscale && settings.VulkanFinal3DResolve && !settings.VulkanOrdinaryLayerReconstruction && scale>1;
    const bool nativeForeground=nativeStack && settings.WholeScene2D.ForegroundOverlay;
    const size_t samples=scale*scale;
    const size_t displayWords=retain ? EnhancedWords : CaptureBase;
    const bool foreground = wantsHybrid && conservative && layerBindings>=10 && fits(scale,retain,true,false);
    const bool useHybrid = wantsHybrid && layerBindings>=10 && (!conservative || foreground);
    const bool cleanLegacy = useHybrid && conservative && !diagnostic && !settings.WholeScene2D.FinalUpscaleRender3DNative &&
        settings.WholeScene2D.HybridCleanLegacyCandidate;
    const bool useFinal = !settings.VulkanOrdinaryLayerReconstruction && settings.VulkanFinalNativeUpscale &&
        (!settings.VulkanFinal3DResolve || (!settings.VulkanOrdinaryLayerReconstruction &&
            scale > 1 && (settings.VulkanSceneMode == RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale || wantsHybrid || nativeStack)));
    const bool native3D=useFinal && !nativeStack && settings.WholeScene2D.FinalUpscaleRender3DNative;
    const bool separateLCD=(native3D || ssao) && retain;
    // A running batch can still hold a descriptor for a raster replaced by settings.
    Flush();
    PublishPendingCaptures();
    vkDeviceWaitIdle(Context.GetDevice());
    if (WideMelon::Enabled())
    {
        if (!Wide) Wide=std::make_unique<VulkanWideScene>(GPU,Context);
        else Wide->Reset(VulkanWideScene::ResetMode::Reconfigure);
    }
    else Wide.reset();
    WidePrepared=false;
    PresentationPrepared = false;
    HybridLiveRows = {};
    LiveCaptureOverlayRows.reset();
    LiveArtworkBlocked=false;
    HybridLiveRasterRevision = 0;
    HybridLiveRasterChanged = false;
    CapturePresentationBanks = {};
    HybridLCDCaptures = {};
    IdentityOBJRows.reset();
    CaptureDisplayBanks = {};
    for (auto& image:DisplayImages)
    {
        image.Reset();
        image.Reads.clear();
    }
    CaptureDisplayRows.reset();
    WholeSceneCaptureRows = {};
    NativeWhiteCaptureBanks.reset();
    WhiteReleaseCarry = {};
    CleanLegacyRows = {};
    NativeStackForegroundRows = false;
    RetainedLCDRows = {};
    ArtworkRows = {};
    ArtworkFootprints = {};
    SpriteFootprints = {};
    ForegroundPanes = {};
    ReconstructedArtworkScreens=0;
    ArtworkNeedsGeometryScreens=RequiredArtworkScreens=0;
    MaskedEdgeRows = {};
    MaskedEdgeCandidates=0;
    MaskedBackgroundCandidates=0;
    CaptureOverlayModes = {};
    CaptureOverlayRows = {};
    CaptureEndpointRows = {};
    FilterOBJ = highRes && settings.VulkanFinalUpscaleAlgorithm == RendererSettings::GLScaleAlgorithm::Spline36;
    BGFilter = FilterOBJ ? (settings.WholeScene2D.NoWrapFilterTaps ? 3u : 1u) : 0u;
    const bool artworkPipeline=useHybrid && conservative && settings.WholeScene2D.HybridStrictAffineHighRes;
    const bool supersample=artworkPipeline &&
        settings.WholeScene2D.HybridAffineSampling==RendererSettings::AffineSampling::Supersample2x;
    // Keep the capture allocation stable when the presentation option changes.
    const u32 maskedEdgeOffset=foreground && (scale==2 || scale==4) && fits(scale,retain,true,true) ?
        (displayWords+CaptureBase)*samples : 0;
    // Fractional text requires an eligible cached text layer. Preserve the
    // full program whenever the producer is enabled, including identity poses.
    const auto artworkProgram = settings.WholeScene2D.HybridStrictAffineTopTextBG
        ? VulkanScanoutProgram::CachedArtwork : VulkanScanoutProgram::CachedArtworkNoText;
    const auto program=artworkPipeline ? artworkProgram :
        FilterOBJ ? VulkanScanoutProgram::Spline36 : VulkanScanoutProgram::Enhanced;
    const bool rebuild = scale != Scale || retain != RetainEnhancedCapture || enhanced != bool(Presentation) ||
        foreground != ForegroundProducts || maskedEdgeOffset != MaskedEdgeOffset;
    if (rebuild || useHybrid != HybridRequested || nativeStack != NativeStackRequested || conservative != HybridSettings.Conservative ||
        cleanLegacy != HybridSettings.CleanLegacy || nativeForeground != NativeStackForegroundRequested ||
        FinalAlgorithm != settings.VulkanFinalUpscaleAlgorithm)
        ReleaseLayerPresentation();
    if (rebuild)
    {
        SpritePlanes.reset();
        SpritePlanesUnavailable=false;
        Presentation.reset();
        Vulkan::DestroyBuffer(Context.GetDevice(), CheckpointCapture);
        CheckpointChunks = {};
        for (auto& saved:SavedCopies)
        {
            Vulkan::DestroyBuffer(Context.GetDevice(),saved.Buffer);
            saved={};
        }
        CopiedCaptures.Reset();
        EnhancedChunks = {};
        Ready = {};
        FrameRowsSubmitted = false;
        FinalReady = {};
        Scale = 1;
        PresentationProgram=VulkanScanoutProgram::Native;
        PresentationSeparateLCD=false;
        PresentationSupersample=false;
        MaskedEdgeOffset=0;
        RetainEnhancedCapture = false;
        ForegroundProducts = false;
        const auto initPresentation=[&](VulkanScanoutProgram selected, bool capture, bool products, u32 maskOffset) {
            const size_t bytes=((capture ? EnhancedWords : CaptureBase)+(products ? CaptureBase : 0)+
                (maskOffset ? 2*Area : 0))*samples*sizeof(u32);
            const size_t inputBytes=sizeof(Inputs)+(capture ? 2*Area*samples*sizeof(u32) : 0);
            const bool separate=(native3D || ssao) && capture;
            const bool supersampled=IsCachedScanout(selected) && supersample;
            auto presentation = std::make_unique<VulkanScanoutPass>(*ScanoutPipelines);
            if (!presentation->Init({selected,separate,supersampled}, inputBytes, bytes))
                return false;
            Presentation=std::move(presentation);
            // The new device input has none of the cached BG, OBJ or palette
            // data, even if the guest has not written VRAM since the last frame.
            for (auto& region : Regions) region.Upload=region.Bytes!=0;
            Scale=scale;
            RetainEnhancedCapture=capture;
            ForegroundProducts=products;
            PresentationProgram=selected;
            PresentationSeparateLCD=separate;
            PresentationSupersample=supersampled;
            MaskedEdgeOffset=maskOffset;
            return true;
        };
        if (enhanced && !initPresentation(program,retain,foreground,maskedEdgeOffset))
        {
            // Each retry sheds optional work. The native pass remains the
            // authority for both LCD readback and guest VRAM.
            bool started=(program!=VulkanScanoutProgram::Enhanced || maskedEdgeOffset) &&
                initPresentation(VulkanScanoutProgram::Enhanced,retain,foreground,0);
            if (!started && foreground) started=initPresentation(VulkanScanoutProgram::Enhanced,retain,false,0);
            if (!started && retain && scale>1) initPresentation(VulkanScanoutProgram::Enhanced,false,false,0);
            Platform::Log(Platform::LogLevel::Warn,"Vulkan scanout: reduced presentation after enhanced setup failed\n");
        }
    }
    else if (Presentation && (program!=PresentationProgram || separateLCD!=PresentationSeparateLCD ||
             supersample!=PresentationSupersample) &&
             Presentation->SetScanoutPipeline({program,separateLCD,supersample}))
    {
        PresentationProgram=program;
        PresentationSeparateLCD=separateLCD;
        PresentationSupersample=supersample;
    }
    HybridRequested = useHybrid && Scale>1 && (!conservative || ForegroundProducts);
    RetainBitmapLCD = HybridRequested && conservative && !diagnostic && RetainEnhancedCapture && settings.WholeScene2D.CaptureBacked;
    ReconstructAffineArtwork = HybridRequested && artworkPipeline && PresentationProgram==artworkProgram;
    MaskedEdgesRequested=MaskedEdgeOffset && ReconstructAffineArtwork &&
        settings.WholeScene2D.HybridStrictAffineMaskedOBJMLAA && !settings.WholeScene2D.HybridNNEDI3PremultipliedRGB;
    ReconstructTextArtwork = ReconstructAffineArtwork && settings.WholeScene2D.HybridStrictAffineTopTextBG;
    ReconstructConnectedArtwork = ReconstructAffineArtwork && settings.WholeScene2D.HybridStrictAffineConnectedSources;
    ReconstructAffineCoverage = ReconstructAffineArtwork &&
        settings.WholeScene2D.HybridAffineAlpha != RendererSettings::AffineAlphaReconstruction::NativeMask;
    ReconstructOpaqueArtwork = ReconstructAffineCoverage && settings.WholeScene2D.HybridStrictAffineOpaqueAssemblies;
    if (Context.GPUProfiling && HybridRequested)
        Platform::Log(Platform::LogLevel::Info,
            "Vulkan Hybrid settings: filter=%u program=%u affine=%d tiles=%d join=%d opaque=%d coverage=%d\n",
            unsigned(settings.VulkanFinalUpscaleAlgorithm),unsigned(PresentationProgram),ReconstructAffineArtwork,
            ReconstructTextArtwork,ReconstructConnectedArtwork,ReconstructOpaqueArtwork,ReconstructAffineCoverage);
    if (!ReconstructConnectedArtwork && !ReconstructOpaqueArtwork) ConnectedArtwork={};
    ArtworkSettings artwork;
    const auto algorithm=settings.VulkanFinalUpscaleAlgorithm;
    const auto decision=ChooseStrictAffineSourceEnhancement(settings.WholeScene2D.HybridStrictAffineSourceEnhancement,
        ReconstructAffineArtwork,algorithm);
    if (IsStrictAffineCachedSource(decision))
    {
        artwork.Scale=StrictAffineCachedSourceScale(decision,Scale);
        artwork.Algorithm=VulkanNativeReconstruction::SupportsArtwork(algorithm) ? algorithm :
            RendererSettings::GLScaleAlgorithm::CuNNy4x32;
        artwork.Alpha=RendererSettings::ResolveAffineAlphaReconstruction(settings.WholeScene2D.HybridAffineAlpha,artwork.Algorithm);
        artwork.Mask=ReconstructAffineCoverage;
        artwork.NativeRGB=decision==StrictAffineSourceEnhancementDecision::NativeCachedAffineSources;
        artwork.Premultiplied=!artwork.NativeRGB && UsePremultipliedArtworkRGB(
            settings.WholeScene2D.HybridNNEDI3PremultipliedRGB,artwork.Algorithm,artwork.Alpha);
    }
    if (!(ArtworkConfig==artwork))
    {
        SpritePlanes.reset();
        SpritePlanesUnavailable=false;
        ArtworkCache.reset();
        BackgroundCache.reset();
        BackgroundMemoryRevision.fill(~0ull);
        ArtworkConfig=artwork;
        const auto atlasBytes=VkDeviceSize(VulkanOBJSources::Capacity)*VulkanOBJSources::SlotPixels*artwork.Scale*artwork.Scale*sizeof(u32);
        if (artwork.Scale && atlasBytes<=properties.limits.maxStorageBufferRange)
            ArtworkCache=std::make_unique<VulkanOBJSources>(Context,[this]{return Presentation->Wait();},
                artwork.Scale,artwork.Algorithm,artwork.Mask,artwork.Alpha,artwork.NativeRGB,artwork.Premultiplied,true);
        constexpr auto bgBytes=VkDeviceSize(VulkanBitmapSources::Capacity)*VulkanBitmapSources::SlotPixels*sizeof(u32);
        if (artwork.Scale && std::max(bgBytes,VulkanBGReconstruction::BudgetBytes)<=properties.limits.maxStorageBufferRange)
            BackgroundCache=std::make_unique<VulkanBitmapSources>(Context,[this]{return Presentation->Wait();},
                artwork.Scale,artwork.Mask,artwork.Algorithm,true,artwork.Alpha,artwork.NativeRGB);
    }
    if (Context.GPUProfiling)
        Platform::Log(Platform::LogLevel::Info,
            "Vulkan scanout scale=%u program=%u filter=%u hybrid=%d affine=%d text=%d coverage=%d sprites=%d backgrounds=%d\n",
            unsigned(Scale), unsigned(PresentationProgram), unsigned(algorithm), HybridRequested,
            ReconstructAffineArtwork, ReconstructTextArtwork, ReconstructAffineCoverage,
            bool(ArtworkCache), bool(BackgroundCache));
    NativeStackRequested = nativeStack && layerBindings>=6 && Scale>1;
    NativeStackForegroundRequested = nativeForeground && NativeStackRequested;
    NativeStackGuard = settings.WholeScene2D.SourceBoundaryGuard;
    NativeStackExact = settings.WholeScene2D.ExactFinalFallback;
    const bool nativeCapturePrecision=useFinal && Scale>1;
    if (nativeCapturePrecision!=NativeCapturePrecision) PrecisionCaptureRows={};
    NativeCapturePrecision=nativeCapturePrecision;
    const bool filteredCapture=RetainEnhancedCapture && useFinal &&
        settings.VulkanSceneMode==RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale &&
        settings.VulkanFinal3DResolve && settings.WholeScene2D.CaptureBacked && settings.WholeScene2D.LegacyFilteredCapture;
    if (filteredCapture!=FilteredCaptureRequested)
    {
        FilteredCapture.reset();
        FilteredCaptureUnavailable=false;
    }
    FilteredCaptureRequested=filteredCapture;
    FilteredCaptureRows=0;
    FilteredCaptureBankMask=0;
    const bool ordinaryLayers=settings.VulkanOrdinaryLayerReconstruction && Presentation && Scale>1 && layerBindings>=4;
    const bool bitmapStack=ReconstructAffineArtwork && ForegroundProducts && !SourceDiagnostic && !ArtworkConfig.Premultiplied;
    const auto ordinaryAlgorithm=RendererSettings::GetScaleAlgorithm(int(bitmapStack ?
        settings.VulkanFinalUpscaleAlgorithm : settings.VulkanOrdinaryLayerAlgorithm));
    if (ordinaryLayers!=OrdinaryLayersRequested || bitmapStack!=BitmapStackRequested || ordinaryAlgorithm!=OrdinaryAlgorithm)
    {
        OrdinaryLayers.reset();
        OrdinaryLayersUnavailable=false;
        OrdinaryProductsSlot=-1;
    }
    OrdinaryLayersRequested=ordinaryLayers;
    BitmapStackRequested=bitmapStack;
    OrdinaryAlgorithm=ordinaryAlgorithm;
    ResetOrdinaryFrame();
    Fragmentation.SetPolicy(useFinal && Scale>1 ? settings.WholeScene2D.FragmentationFallback :
        VulkanLayerFragmentation::FragmentPolicy::Off,settings.VulkanSceneMode);
    FragmentedRows={};
    HybridSettings.Conservative = conservative;
    HybridSettings.CleanLegacy = cleanLegacy;
    HybridSettings.SourceBoundaryGuard = settings.WholeScene2D.SourceBoundaryGuard;
    HybridSettings.WindowEdgeAssist = settings.WholeScene2D.HybridWindowEdgeAssist;
    HybridSettings.Target2AlphaBlendAssist = settings.WholeScene2D.HybridTarget2AlphaBlendAssist;
    HybridSettings.NativeEffectGuard = settings.WholeScene2D.HybridNativeEffectGuard;
    HybridSettings.Foreground2DBase = settings.WholeScene2D.HybridForeground2DBase;
    HybridSettings.LegacyUnderlay = settings.WholeScene2D.OverlayLegacyUnderlay;
    HybridSettings.DebugTint = diagnostic;
    const u32 finalScale = std::max(Scale, 2u);
    if (FinalRequested != useFinal || FinalScale != finalScale || FinalAlgorithm != settings.VulkanFinalUpscaleAlgorithm)
    {
        FinalUpscale.reset();
        FinalReady = {};
        FinalRequested = useFinal;
        FinalScale = finalScale;
        FinalAlgorithm = settings.VulkanFinalUpscaleAlgorithm;
        DisplayEditGuard = TextBGFilterMargin(FinalAlgorithm,
            RendererSettings::AffineAlphaReconstruction::NativeMask,FinalScale<=2 ? 2 : 4);
        FinalFailed = false;
    }
    // Avoid compiling in the first visible fade. Allocate the two LCDs
    // only after an observed blend has proved it needs them.
    if (RetainBitmapLCD && FinalRequested && !CrossfadePass)
    {
        auto pass = std::make_unique<VulkanCaptureCrossfade>(Context);
        if (pass->Init()) CrossfadePass = std::move(pass);
    }
    // Avoid linking the patch shader when the first affine icon appears.
    if (ReconstructAffineCoverage && !MaskedEdgesRequested && !PresentationSupersample)
        EnsureArtworkPatch();
    auto& raster = Raster();
    const int cutscene = settings.VulkanFinalNativeUpscale && Scale > 1 &&
        settings.VulkanSceneMode == RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale
        ? RendererSettings::ResolveCutsceneScaler(settings.CutsceneScaler, FinalAlgorithm) : 0;
    if (Movies && (!cutscene || Movies->Mode != cutscene || Movies->Scale != Scale))
    {
        GPU.MovieObserver = nullptr;
        Movies.reset();
    }
    if (cutscene && !Movies)
    {
        Movies = std::make_unique<VulkanMoviePresentation>(Context, cutscene, Scale, true);
        GPU.MovieObserver = &Movies->Detector;
    }
    if (Movies && Movies->Detector.Configure(settings.CutsceneTextures)) Movies->Reset();
    raster.MovieScaler = settings.CutsceneTextures ? cutscene : 0;
    raster.WarmupCutsceneMode = cutscene;
    raster.WarmupCuNNyScreen = Context.SupportsCNNHalf() && FinalRequested && RendererSettings::IsGLCuNNyAlgorithm(FinalAlgorithm);
    raster.WarmupCuNNyLayers = (raster.WarmupCuNNyScreen && (HybridRequested || NativeStackRequested)) ||
        (Context.SupportsCNNHalf() && (OrdinaryLayersRequested || BitmapStackRequested) &&
         RendererSettings::IsGLCuNNyAlgorithm(OrdinaryAlgorithm));
    raster.WarmupFinalArtCNN = FinalRequested && RendererSettings::IsGLArtCNNAlgorithm(FinalAlgorithm)
        ? (FinalAlgorithm == RendererSettings::GLScaleAlgorithm::ArtCNNDN ? 1 : 0) : -1;
    raster.WarmupArtworkArtCNN = ArtworkConfig.Scale > 1 && RendererSettings::IsGLArtCNNAlgorithm(ArtworkConfig.Algorithm)
        ? (ArtworkConfig.Algorithm == RendererSettings::GLScaleAlgorithm::ArtCNNDN ? 1 : 0) : -1;
    raster.WarmupArtworkScale = ArtworkConfig.Scale;
    auto& helpers = raster.WarmupArtwork;
    helpers.clear();
    if (artwork.Scale && !SourceDiagnostic)
    {
        using Key = Vulkan::ArtworkPipelineKey;
        const auto addSource = [&](bool background) {
            // Text maps request model RGB even when affine RGB stays native.
            const u32 radius = !background && artwork.NativeRGB ? 1 : CachedArtworkPaddingRadius(artwork.Algorithm, background);
            helpers.push_back(Key::Padding(background, false, radius));
            if (!artwork.Mask || artwork.Premultiplied) return;
            const auto mask = Key::Mask(background, artwork.Scale, artwork.Alpha);
            if (mask.UsesReconstructedMask()) helpers.push_back(Key::Padding(background, true));
            helpers.push_back(mask);
        };
        // Ordinary planes can be used independently of the sprite atlas.
        const bool planes = artwork.Mask && !artwork.NativeRGB;
        if (ArtworkCache || planes) addSource(false);
        if (planes) helpers.push_back(Key::OrdinaryOBJ(artwork.Scale));
        if (BackgroundCache && (!artwork.NativeRGB || ReconstructTextArtwork))
        {
            addSource(true);
            // CuNNy uses patch copies. Other models reconstruct the full map.
            if (artwork.NativeRGB || artwork.Algorithm != RendererSettings::GLScaleAlgorithm::CuNNy4x32)
                helpers.push_back(Key::MapCopy(artwork.Scale, false));
        }
    }
    raster.SetForceDSAntiAliasing(settings.MSAA);
    raster.SetDeferredTextureScaling(settings.TextureScaling.Deferred);
    Native3DForLCD=native3D;
    ResolveRequested = useFinal && settings.VulkanFinal3DResolve && (!native3D || HybridRequested || ssao) &&
        Scale > 1 && (!nativeStack || NativeStackExact);
    ResolvePostprocessCapture = ResolveRequested && !native3D &&
        settings.VulkanSceneMode==RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale;
    ResolvedCaptureRows = {};
    SharpenCoverage = settings.WholeScene2D.FinalUpscale3DSharpenSplitCoverage;
    ResolveSettings = native3D ? VulkanNative3DResolve::Settings{RendererSettings::FinalUpscale3DDownsampleFilter::Area,0,0,0} :
        VulkanNative3DResolve::Settings{settings.WholeScene2D.FinalUpscale3DFilter,
        u32(settings.WholeScene2D.FinalUpscale3DCoverageAware),
        u32(settings.WholeScene2D.FinalUpscale3DRepresentativeSemantics),
        u32(settings.WholeScene2D.FinalUpscale3DSplitSemantics)};
    if (nativeStack) ResolveSettings={RendererSettings::FinalUpscale3DDownsampleFilter::Area,0,0,0,1};
    if (!ResolveRequested) FinalResolve.reset();
    raster.SetRenderSettings(native3D && !RetainEnhancedCapture ? 1 : Scale, RetainEnhancedCapture,
        settings.TextureScaling.Enabled, settings.TextureScaling.Algorithm, settings.TextureScaling.Alpha,
        settings.TextureFilter.Smart2DFiltering, settings.TextureFilter.SpriteUVInset, settings.TextureFilter,
        settings.TextureScaling, settings.HiresCoordinates, settings.HighPrecisionTextureCoordinates, ssaoStrength, native3D);
}

void VulkanScanoutRenderer::SnapshotRegion(unsigned id, void* destination, const void* source, size_t bytes, u64 revision)
{
    auto& region=Regions[id];
    if (region.Bytes && region.Revision==revision) return;
    // The first visible sprite can start well below line zero. Its OBJ
    // memory and extended palette are not referenced by earlier empty rows.
    // Keep those rows in the same batch for full-frame mask reconstruction.
    if (id<4 || First<0 || std::any_of(Batch->Rows+First,Batch->Rows+Last+1,
        [id](const Row& row) { return row.Engines[id&1u].OBJCount!=0; }))
        Flush();
    std::memcpy(destination,source,bytes);
    region={size_t(static_cast<u8*>(destination)-reinterpret_cast<u8*>(Batch.get())),bytes,revision,true};
}

// A second bitmap may remain enabled while the game fills it behind the
// displayed page. Prove coverage for this row only, including the 2x2
// native footprints used to constrain enhanced coverage at every subpixel.
static u32 OpaqueBitmapLayer(const GPU2D& engine, const u8* memory, u32 bytes)
{
    if (engine.LayerEnable!=12 || (engine.DispCnt&0x3e007u)!=0x10005u || (engine.BlendCnt&0xc0u))
        return 4;

    const u32 front=(engine.BGCnt[2]&3u)<=(engine.BGCnt[3]&3u) ? 2 : 3;
    const auto upper=LatchBG(engine,front,0);
    const auto lower=LatchBG(engine,front^1u,0);
    constexpr u32 size=256u|(256u<<16), page=256*256*2;
    if (upper.Type!=DirectBitmap || lower.Type!=DirectBitmap || upper.Size!=size || lower.Size!=size ||
        upper.Map+page>bytes || lower.Map+page>bytes ||
        (upper.Map<lower.Map+page && lower.Map<upper.Map+page) ||
        !IsIdentityAffineScanline(upper.DX,upper.StepYX,upper.DY,upper.StepYY,
                                  upper.X,upper.Y,(engine.BGCnt[front]&64u)!=0) ||
        upper.X!=0 || upper.Y<256 || upper.Y>=255*256)
        return 4;

    int pages[32];
    engine.GetCaptureInfo_BG(pages);
    if (ScanoutRangeCaptured(pages,31,upper.Map,page) || ScanoutRangeCaptured(pages,31,lower.Map,page))
        return 4;
    const auto* rows=memory+upper.Map+((upper.Y>>8)-1)*512;
    for (u32 i=1;i<3*512;i+=2)
        if (!(rows[i]&0x80u)) return 4;
    return front;
}

static bool BackgroundLayersUnchanged(const GPU2D& engine, u32 line,
                                const u8* previous, const u8* current, u32 bytes, int margin,
                                bool streamed=false, u32 opaque=4)
{
    static_assert(TextBGFilterMargin(RendererSettings::GLScaleAlgorithm::CuNNy4x32,
        RendererSettings::AffineAlphaReconstruction::Automatic, 4) >= VulkanBGReconstruction::Halo);
    bool hasStream=false;
    for (u32 i=0;i<4;++i)
    {
        if (!(engine.LayerEnable&(1u<<i)) || (opaque<4 && i!=opaque)) continue;
        const auto bg=LatchBG(engine,i,line);
        if (bg.Type==Raster3D) continue;
        if (streamed && StreamAddress(bg,engine.BGCnt[i],bytes)>=0) { hasStream=true; continue; }
        if (!streamed && (bg.Type==DirectBitmap || bg.Type==IndexedBitmap))
        {
            // A decoder can write the next page throughout active display.
            // Compare the entire enabled image, including off-screen filter
            // taps. Recheck the base and contents on every deferred row.
            const u32 size=(bg.Size&65535u)*(bg.Size>>16)*(bg.Type==DirectBitmap ? 2u : 1u);
            if (bg.Map>=bytes || size>bytes-bg.Map || std::memcmp(previous+bg.Map,current+bg.Map,size))
                return false;
            continue;
        }
        const TiledBGSourceLayout layout {bg.Size&65535u,bg.Size>>16,bg.Type,bg.PaletteBase,bg.Tile,bg.Map,0};
        if (!TextBGScanlineUnchanged(layout,bg.Y>>8,previous,current,bytes,margin)) return false;
    }
    return !streamed || hasStream;
}

// A game can fill a hidden bitmap page while displaying sprites and text.
// Outside the scanline filter proof (including expanded view), require the
// entire addressable map and tile set to match, including wrapped addresses.
static bool TextSourcesUnchanged(const GPU2D& engine, const u8* previous, const u8* current, u32 bytes)
{
    const auto unchanged=[&](u32 start,u32 size) {
        start&=bytes-1;
        const u32 first=std::min(size,bytes-start);
        return !std::memcmp(previous+start,current+start,first) &&
               !std::memcmp(previous,current,size-first);
    };
    for (int i=3;i>=0;--i)
    {
        if (!(engine.LayerEnable&(1u<<i))) continue;
        const auto bg=LatchBG(engine,i,0);
        if (bg.Type>Text8) return false;
        const u32 mapBytes=(bg.Size&65535u)*(bg.Size>>16)/32;
        if (!unchanged(bg.Map,mapBytes) || !unchanged(bg.Tile,bg.Type==Text8 ? 65536 : 32768))
            return false;
    }
    return true;
}

u32 VulkanScanoutRenderer::SnapshotBackgrounds(bool main, bool sub)
{
    const bool canDefer=BackgroundCache && ReconstructTextArtwork && !Wide && !GPU.CaptureEnable &&
        !SourceDiagnostic && !MaskedEdgesRequested && !ArtworkConfig.NativeRGB;
    u32 opaqueMain=4;
    const auto snapshot=[&](const GPU2D& engine,u8* destination,const u8* source,u32 bytes,u64 revision,auto& dirty) {
        const u32 id=engine.Num;
        auto& region=Regions[id];
        const bool deferred=region.DeferredRevision!=~0ull;
        // Repeated HBlank writes to one bitmap address do not require a
        // new dispatch. Each line carries its own raw texels. The other
        // layers must still see the correct VRAM, including filter taps.
        if (First>=0 && region.Bytes && region.Revision!=revision &&
            (id || !GPU.CaptureEnable) && ((engine.DispCnt>>16)&(id ? 1u : 3u))==1u)
        {
            const int margin=TextBGFilterMargin(ArtworkConfig.Algorithm,ArtworkConfig.Alpha,ArtworkConfig.Scale);
            const bool stream=(engine.LayerEnable&12u) &&
                BackgroundLayersUnchanged(engine,GPU.VCount,destination,source,bytes,std::max(4,margin),true);
            // Recheck each row even without a new write. Enabling the page
            // or changing a tile base must publish the deferred bytes now.
            if (stream || (!canDefer && !GPU.CaptureEnable && TextSourcesUnchanged(engine,destination,source,bytes)))
            {
                if (region.DeferredRevision!=revision) JoinedBGEnds.set(Last);
                region.DeferredRevision=revision;
                return;
            }
        }
        if (First>=0 && region.Bytes && region.Revision!=revision && canDefer && BackgroundCache->HasMemory(id))
        {
            const int margin=TextBGFilterMargin(ArtworkConfig.Algorithm,ArtworkConfig.Alpha,ArtworkConfig.Scale);
            // A transient write can be undone before any scanline needs it.
            // Preserve logical boundaries even when no submission is needed.
            const bool restored=deferred && region.DeferredRevision!=revision &&
                !std::memcmp(destination,source,bytes);
            if (restored || BackgroundLayersUnchanged(engine,GPU.VCount,destination,source,bytes,margin,false,id ? 4 : opaqueMain))
            {
                if (region.DeferredRevision!=revision) JoinedBGEnds.set(Last);
                if (restored)
                {
                    region.DeferredRevision=~0ull;
                    region.Revision=BackgroundMemoryRevision[id]=revision;
                }
                else region.DeferredRevision=revision;
                return;
            }

            // A write within the filter footprint must reach this row. During
            // a burst of single-row versions, keep the preceding VRAM image
            // addressable by the native and enhanced dispatches.
            // Preserve the logical join for interpolation and sprite policy.
            const u32 liveBase = id ? sizeof(Batch->MainBG) / sizeof(u32) : 0;
            auto& previous = Batch->Rows[Last].Engines[id];
            const bool consecutive = First == Last ||
                Batch->Rows[Last - 1].Engines[id].BGBase != liveBase;
            if (consecutive && TextBGHistory::Fits(margin) &&
                previous.BGBase == liveBase && previous.Mode == 1 &&
                previous.Output == ComposeLayers && !Batch->Rows[Last].CaptureWidth &&
                HistoryBGBytes + bytes <= sizeof(Batch->HistoryBG) &&
                std::any_of(std::begin(previous.BG), std::end(previous.BG), [](const BGRow& bg) {
                    return bg.Type <= Text8 && bg.Size == (TextBGHistory::Size | (TextBGHistory::Size << 16)) &&
                        TextBGHistory::Contains((bg.Y >> 8) & (TextBGHistory::Size - 1)) &&
                        bg.Artwork != VulkanBitmapSources::NoSource;
                }))
            {
                std::memcpy(Batch->HistoryBG + HistoryBGBytes, destination, bytes);
                previous.BGBase = (sizeof(Batch->MainBG) + sizeof(Batch->SubBG) + HistoryBGBytes) / sizeof(u32);
                HistoryBGBytes += bytes;
                JoinedBGEnds.set(Last);
                std::memcpy(destination, source, bytes);
                region.Revision = revision;
                region.Upload = true;
                region.DeferredRevision = ~0ull;
            }
        }
        SnapshotRegion(id,destination,source,bytes,revision);
        if (!BackgroundCache || BackgroundMemoryRevision[id]==revision) return;
        // Earlier dirty flags have already been consumed by flattening.
        // On catch-up compare every block against the artwork snapshot.
        NonStupidBitField<1024> changed {};
        if (deferred) changed.SetRange(0,bytes/VRAMUploadSnapshot::BlockSize);
        else for (auto it=dirty.Begin();it!=dirty.End();++it) changed[*it]=true;
        BackgroundCache->ObserveMemory(id,source,bytes,changed);
        BackgroundMemoryRevision[id]=revision;
    };
    if (main) {
        auto dirty = GPU.VRAMDirty_ABG.DeriveState(GPU.VRAMMap_ABG, GPU);
        // Engine A advances its revision on every write, unlike engine B.
        // Without artwork deferral, identical HBlank writes would each submit
        // a batch. The dirty set covers the entire delta only if our snapshot
        // was current immediately before flattening these blocks.
        const u64 previous=GPU.FlatABGRevision;
        const bool written=GPU.MakeVRAMFlat_ABGCoherent(dirty);
        auto& region=Regions[0];
        if (written && !canDefer && First>=0 && region.Bytes && region.Revision==previous &&
            region.DeferredRevision==~0ull)
        {
            bool identical=true;
            for (auto it=dirty.Begin();it!=dirty.End();++it)
            {
                const u32 offset=*it*VRAMDirtyGranularity;
                if (std::memcmp(Batch->MainBG+offset,GPU.VRAMFlat_ABG+offset,VRAMDirtyGranularity))
                {
                    identical=false;
                    break;
                }
            }
            if (identical)
            {
                // Preserve the scanline boundary for affine filtering. Keep
                // pending uploads and never promote a stale artwork cache.
                JoinedBGEnds.set(Last);
                region.Revision=GPU.FlatABGRevision;
                if (BackgroundMemoryRevision[0]==previous) BackgroundMemoryRevision[0]=region.Revision;
            }
        }
        // Only engine A can map two full pages. Recheck even without a
        // new write so a priority flip, window or hole publishes immediately.
        if (canDefer)
            opaqueMain=OpaqueBitmapLayer(GPU.GPU2D_A,GPU.VRAMFlat_ABG,sizeof(Batch->MainBG));
        snapshot(GPU.GPU2D_A,Batch->MainBG,GPU.VRAMFlat_ABG,sizeof(Batch->MainBG),GPU.FlatABGRevision,dirty);
    }
    if (sub) {
        auto dirty = GPU.VRAMDirty_BBG.DeriveState(GPU.VRAMMap_BBG, GPU);
        GPU.MakeVRAMFlat_BBGCoherent(dirty);
        snapshot(GPU.GPU2D_B,Batch->SubBG,GPU.VRAMFlat_BBG,sizeof(Batch->SubBG),GPU.FlatBBGRevision,dirty);
    }
    return opaqueMain;
}

VulkanScanoutRenderer::BackgroundArtwork VulkanScanoutRenderer::LatchBackgroundArtwork(
    u32 engine, u32 line, bool ordinaryObjects)
{
    if (!BackgroundCache || !BackgroundCache->HasMemory(engine)) return {};
    auto& row=Batch->Rows[line].Engines[engine];
    const u32 rowIndex=engine*192+line;
    constexpr u32 none=VulkanBitmapSources::NoSource;
    std::array<u32,4> sources {none,none,none,none};
    u32 top=4,enabled=0,textMask=0,priorities=0,nonTextKey=16;
    bool transformed=false,hasAffineSource=false;
    u32 affineTiles=0;
    for (u32 bg=0;bg<4;++bg)
    {
        if (!(row.Layers&(1u<<bg)) || row.BG[bg].Type==NoBG) continue;
        if (top==4 || (row.Control[bg]&3u)<(row.Control[top]&3u)) top=bg;
        enabled|=1u<<bg;
        if (row.BG[bg].Type<=Text8 && !(row.Control[bg]&64u)) textMask|=1u<<bg;
        else nonTextKey=std::min(nonTextKey,((row.Control[bg]&3u)<<2u)|bg);
        const auto& source=row.BG[bg];
        if (source.Type>Text8 && source.Type<Raster3D)
        {
            const bool mosaic=(row.Control[bg]&64u)!=0;
            if (!mosaic) hasAffineSource=true;
            if (!mosaic && (source.Type==Affine || source.Type==ExtendedTile)) affineTiles|=1u<<bg;
            if (!IsIdentityAffineScanline(source.DX,source.StepYX,source.DY,source.StepYY,
                                          source.X,source.Y,mosaic)) transformed=true;
        }
        priorities|=(row.Control[bg]&3u)<<(2*bg);
    }
    u32 underlay=4;
    bool affineOverText=false;
    u32 foregroundText=0,blendedText=4,resolvedTextCoverage=0;
    if (ReconstructTextArtwork && transformed)
    {
        // A screen whose affine background needs output-grid sampling can
        // have several stationary text planes in front of it. Filter their
        // RGB without changing palette-zero coverage, order or layer effects.
        const u32 effects=(row.Blend|(row.Blend>>8u))&15u;
        for (u32 bg=0;bg<4;++bg)
        {
            const u32 key=((row.Control[bg]&3u)<<2u)|bg;
            if ((textMask&(1u<<bg)) && key<nonTextKey && (!(row.Blend&0xc0u) || !(effects&(1u<<bg))))
                foregroundText|=1u<<bg;
        }
    }
    const auto& sprites=Prefetch[engine];
    // A transformed OBJ selects layer reconstruction for the entire LCD,
    // including rows outside its bounds. Keep the other tile planes filtered
    // there too. Reconstruct RGB separately so priority, transparency and
    // brightness still belong to the scanline compositor.
    const bool spriteOverTiles=ReconstructTextArtwork && ReconstructAffineCoverage && enabled==textMask &&
        (row.Layers&16u) && sprites.Line==line && sprites.Control==row.Display &&
        sprites.AffineArtwork.Transformed && (row.Blend&0xc0u)!=0x40u;
    // The bitmap sprite stack also replaces the whole LCD. Reconstruct
    // the tile colours under its material, retaining native target masks.
    if (spriteOverTiles || (row.StackOptions&HybridBitmapStack)) foregroundText=textMask;
    if (PatchFilterEligible() &&
        ReconstructTextArtwork && ReconstructAffineCoverage && !PresentationSupersample &&
        !SourceDiagnostic && !MaskedEdgesRequested &&
        !ArtworkConfig.NativeRGB &&
        (row.Palette[0]&0xffffu)==(Batch->Rows[0].Engines[engine].Palette[0]&0xffffu))
    {
        const bool simpleTileObjects=!(row.Layers&16u) || (!row.OBJMosaic &&
            sprites.Line==line && sprites.Control==row.Display &&
            std::all_of(sprites.Objects.begin(),sprites.Objects.begin()+sprites.Count,
                [](const ScanoutOBJ& sprite) { return sprite.Format<2 && (sprite.Flags&0xff00000cu)==0x10000000u; }));
        if (simpleTileObjects && enabled==textMask && !(row.Blend&63u) &&
            !((row.Brightness&0xc000u) && (row.Brightness&31u)) && (row.Layers&16u) &&
            sprites.AffineArtwork.Transformed)
            underlay=FindLocalizedTextUnderlay(textMask,priorities);
        else if (simpleTileObjects && !ArtworkConfig.Premultiplied && !(row.Blend&0xc0u) &&
            top<4 && row.BG[top].Type==Affine && !(row.Control[top]&0x2040u))
        {
            u32 objPriorities=0;
            if (row.Layers&16u)
                for (u32 i=0;i<sprites.Count;++i)
                    objPriorities|=1u<<(sprites.Objects[i].Flags&3u);
            const auto stack=PlanAffineTextStack(enabled,textMask,priorities,top,objPriorities);
            underlay=stack.Opaque;
            foregroundText|=stack.Layers;
            affineOverText=stack.Layers!=0;
        }
    }

    if (TraceRotation() && line==96)
        Platform::Log(Platform::LogLevel::Info,
            "Vulkan Hybrid BG frame=%u engine=%u y=%u layers=%x priorities=%x text=%x affine=%x transformed=%d "
            "top=%u underlay=%u foreground=%x blend=%x tiles=%d filterOK=%d nativeRGB=%d premul=%d\n",
            RotationTraceFrame,engine,line,unsigned(row.Layers),priorities,textMask,affineTiles,transformed,
            top,underlay,foregroundText,unsigned(row.Blend),ReconstructTextArtwork,PatchFilterEligible(),
            ArtworkConfig.NativeRGB,ArtworkConfig.Premultiplied);
    // Filter a backmost affine tilemap against its actual backdrop. This
    // also covers alpha mode with no first target. The native layer still
    // owns coverage and effects, even when the filtered RGB is opaque.
    const u32 first=row.Blend&63u, second=(row.Blend>>8u)&63u;
    const u32 effect=(row.Blend>>6u)&3u;
    if (underlay==4 && affineTiles && ReconstructAffineCoverage && !ArtworkConfig.NativeRGB &&
        !SourceDiagnostic && !MaskedEdgesRequested &&
        (row.Palette[0]&65535u)==(Batch->Rows[0].Engines[engine].Palette[0]&65535u))
    {
        // With no first target, only mode-1 OBJ can initiate a blend.
        // They see the same operand on both sides of the edge if the BG
        // and backdrop agree on target membership. Sprite RGB filtering
        // and extra affine samples do not change that proof.
        const bool simple = ordinaryObjects && !ArtworkConfig.Premultiplied && !PresentationSupersample;
        bool forcedOnly = effect==1u && !first && (!(row.Layers&16u) ||
            (!row.OBJMosaic && sprites.Line==line && sprites.Control==row.Display));
        u32 objPriorities=0,ordinaryPriorities=0;
        if (row.Layers&16u)
            for (u32 i=0;i<sprites.Count;++i)
            {
                const u32 flags=sprites.Objects[i].Flags;
                if (flags&8u) continue; // Window masks never supply a blend operand.
                const u32 material=flags&0xff00000cu;
                forcedOnly &= sprites.Objects[i].Format<2 && (material==0x10000000u || material==0x80000000u);
                objPriorities|=1u<<(flags&3u);
                if (!(flags&32u)) ordinaryPriorities|=1u<<(flags&3u);
            }
        // Fold the edge into the backdrop before a text blend only when
        // both sides participate identically in the same EVA/EVB equation.
        const bool resolved=HasResolvedTextBGAlphaBlend(enabled,textMask,affineTiles,first,second,effect,
            !OBJColorPrioritiesAboveBGs(ordinaryPriorities,first&textMask,priorities));
        if ((simple || forcedOnly) &&
            AllowsConstantBackdropComposition(first,second,effect,row.Factors>>16u,resolved,row.Layers))
        {
            for (u32 bg=2;bg<4;++bg)
                if ((affineTiles&(1u<<bg)) &&
                    !HasLowerBackground(enabled,priorities,bg) &&
                    OBJColorPrioritiesAboveBGs(objPriorities,1u<<bg,priorities) &&
                    HasEqualBackdropTargetMembership(first,bg) && HasEqualBackdropTargetMembership(second,bg))
                    underlay=bg;
        }
        // With just one text plane over an opaque affine/backdrop product,
        // removing the text exposes the same completed second operand. Mix
        // the finished EVA/EVB result with it at the text edge. Any sprite
        // between the operands would invalidate that proof.
        if (underlay<4 && enabled==((1u<<top)|(1u<<underlay)) &&
            OBJColorPrioritiesAboveBGs(objPriorities,first,priorities))
            resolvedTextCoverage=ChooseStrictAffineResolvedTextBGBilinearCoverageMask(
                textMask,first,ArtworkConfig.Mask,resolved);
    }

    // A backmost text plane may blend only with the backdrop. Its colour
    // and mask can be reconstructed separately from the row's changing
    // backdrop and EVA/EVB. Priority 3 also puts every OBJ above it.
    // Keep the mask stable across identity rows. The screen-wide geometry
    // check still decides whether to use the reconstructed scene.
    if (ReconstructTextArtwork && hasAffineSource && ReconstructAffineCoverage && ordinaryObjects &&
        !ArtworkConfig.Premultiplied && !PresentationSupersample && !MaskedEdgesRequested &&
        !SourceDiagnostic && ((row.Blend>>6u)&3u)==1u && ((row.Blend>>8u)&63u)==32u)
    {
        const u32 bg=FindLocalizedTextUnderlay(textMask,priorities);
        if (bg<4 && (row.Blend&63u)==(1u<<bg) && !HasLowerBackground(enabled,priorities,bg))
            blendedText=bg;
    }

    // The underlay is optional. A full cache must not make it displace the
    // affine product that is already required for correct geometry.
    std::array<u32,4> order {0,1,2,3};
    if (affineOverText)
    {
        // Cache the required transform first. Failure to cache any optional
        // text plane leaves its native colour and ordering intact.
        order={top,4,4,4};
        u32 next=1;
        for (u32 bg=0;bg<4;++bg)
            if (foregroundText&(1u<<bg)) order[next++]=bg;
    }
    if (!affineOverText && (foregroundText&~(1u<<top)))
    {
        // Additional UI products cannot take the cache space that the
        // transformed layer and existing top-text consumer already need.
        u32 next=0;
        for (u32 bg=0;bg<4;++bg)
            if (bg==top || !(foregroundText&(1u<<bg))) order[next++]=bg;
        for (u32 bg=0;bg<4;++bg)
            if (bg!=top && (foregroundText&(1u<<bg))) order[next++]=bg;
    }
    if (blendedText<4)
    {
        // Existing foreground and affine sources get first claim on space.
        const auto at=std::find(order.begin(),order.end(),blendedText);
        if (at!=order.end()) std::rotate(at,at+1,order.end());
    }
    // Skip only the black prefix of B's LCD artwork. Expanded view uses
    // the finished LCD and applies brightness independently to its margins.
    // After a visible line, even a black line can supply affine lookahead.
    // Never skip a diagnostic or a source used for a neighborhood filter.
    bool defer=false;
    if (engine && DarkSubPrefix && !SourceDiagnostic &&
        !MaskedEdgesRequested && !PresentationSupersample && blendedText==4)
    {
        // Warm the final version on a quiet frame. Stability only schedules
        // the work. A visible request always checks the actual dependencies.
        const auto& first=Batch->Rows[0].Engines[1];
        defer=line!=191 || InitialSubBGRevision!=GPU.FlatBBGRevision ||
            InitialSubPaletteRevision!=GPU.FlatBGExtPalRevision[1] ||
            first.Display!=row.Display || first.Layers!=row.Layers ||
            std::memcmp(first.Control,row.Control,sizeof(row.Control)) ||
            std::memcmp(first.Palette,row.Palette,sizeof(row.Palette));
    }
    u32 hiddenLayers=0;
    BackgroundCache->BeginLine(engine);
    // Palette zero changes with the scanline backdrop. It is transparent
    // in indexed artwork, where the reconstruction pass replaces hidden
    // RGB with edge padding or the separately keyed opaque underlay.
    // Normalize only this cache's input. Composition still uses row.Palette.
    std::array<u16,256> artworkPalette;
    std::memcpy(artworkPalette.data(),row.Palette,sizeof(artworkPalette));
    artworkPalette[0]=0;
    BackgroundCache->ObservePalette(engine,artworkPalette.data());
    for (const u32 bg:order)
    {
        if (bg>=4 || (affineOverText && bg!=top && sources[top]==none && !(hiddenLayers&(1u<<top)))) break;
        const auto& source=row.BG[bg];
        const bool text=source.Type<=Text8;
        if (!(row.Layers&(1u<<bg)) || (row.Control[bg]&64u) || source.Type>=Raster3D ||
            (text ? !ReconstructTextArtwork || (bg!=top && bg!=underlay && bg!=blendedText && !(foregroundText&(1u<<bg))) : ArtworkConfig.NativeRGB)) continue;
        const u32 width=source.Size&65535u, height=source.Size>>16;
        if (source.Type>=IndexedBitmap)
        {
            if (source.Tile&PackedBitmapRow) continue;
            const auto layout=(row.Display&7u)==6 ? ExtendedBitmapLayout::DecodeLarge(row.Control[bg]) :
                ExtendedBitmapLayout::Decode(row.Control[bg]);
            if (defer)
            {
                if (BitmapArtworkSnapshot::Supports(layout,source.Type==DirectBitmap)) hiddenLayers|=1u<<bg;
            }
            else sources[bg]=BackgroundCache->Find(engine,layout,source.Type==DirectBitmap);
            continue;
        }
        const bool clamp=!text && !(row.Control[bg]&8192u);
        const TiledBGSourceLayout layout{width,height,source.Type,source.PaletteBase,source.Tile,source.Map,clamp};
        if (defer)
        {
            // Preserve whole-screen geometry selection without decoding,
            // allocating, pinning or publishing an invisible revision.
            if (layout.Supported()) hiddenLayers|=1u<<bg;
            continue;
        }
        if (source.PaletteBase)
        {
            const u32 slot=(source.PaletteBase-1)/16;
            const u64 revision=GPU.FlatBGExtPalRevision[engine];
            if (!BackgroundCache->HasExtendedPalette(engine,slot) || BackgroundPaletteRevision[engine][slot]!=revision)
            {
                BackgroundCache->ObserveExtendedPalette(engine,slot,reinterpret_cast<const u16*>(Batch->ExtPalette[engine])+slot*4096);
                BackgroundPaletteRevision[engine][slot]=revision;
            }
        }
        sources[bg]=BackgroundCache->FindTiled(engine,layout);
    }
    if (defer) return {hiddenLayers,false};

    BackgroundCache->RecordRow(rowIndex,{sources[0],sources[1],sources[2],sources[3]});
    u32 reconstructed=0;
    for (const u32 bg:order)
    {
        if (bg>=4 || (affineOverText && bg!=top && row.BG[top].Artwork==none)) break;
        if (sources[bg]==none) continue;
        auto& source=row.BG[bg];
        const bool text=source.Type<=Text8;
        const bool clamp=!text && !(row.Control[bg]&8192u);
        const u32 backdrop=bg==underlay ?
            PackBGOBJColor(u16(row.Palette[0]),0) : none;
        source.Artwork=BackgroundCache->RequestReconstruction(sources[bg],clamp,backdrop,text);
        if (source.Artwork==none) continue;
        BackgroundCache->RetainReconstruction(rowIndex,sources[bg],clamp,backdrop,text);
        if (bg==underlay) source.Artwork|=OpaqueBackgroundUnderlay;
        // A single tiled plane has only the backdrop beneath it. Resolve
        // its filtered coverage too, even without any affine participants.
        const bool loneText=text && enabled==(1u<<bg) && ordinaryObjects &&
            ArtworkConfig.Mask && !ArtworkConfig.Premultiplied && !PresentationSupersample;
        if (loneText || bg==blendedText || (spriteOverTiles && bg!=underlay && ordinaryObjects &&
            ArtworkConfig.Mask && !ArtworkConfig.Premultiplied && !PresentationSupersample))
            row.StackOptions|=1u<<(FractionalBackgroundShift+bg);
        reconstructed|=1u<<bg;
    }
    if (resolvedTextCoverage && (reconstructed&enabled)==enabled)
        row.StackOptions|=resolvedTextCoverage<<FractionalBackgroundShift;
    if (TraceRotation() && line==96)
        Platform::Log(Platform::LogLevel::Info,
            "Vulkan Hybrid products frame=%u engine=%u y=%u cached=%x orderedText=%d opaque=%u\n",
            RotationTraceFrame,engine,line,reconstructed,affineOverText,underlay);
    if (reconstructed) RecordArtworkFootprint(engine,line,sources);
    return {reconstructed,blendedText<4 && row.BG[blendedText].Artwork!=none};
}

void VulkanScanoutRenderer::LCDRect::Include(int first,int end,int y)
{
    first=std::max(first,0);
    end=std::min(end,256);
    if (first>=end) return;
    Left=std::min(Left,first);
    Right=std::max(Right,end);
    Top=std::min(Top,y);
    Bottom=std::max(Bottom,y+1);
}

VulkanScanoutRenderer::LCDRect VulkanScanoutRenderer::LCDRect::Expand(int radius) const
{
    if (Empty()) return {};
    return {std::max(0,Left-radius),std::max(0,Top-radius),
            std::min(256,Right+radius),std::min(192,Bottom+radius)};
}

bool VulkanScanoutRenderer::PatchFilterEligible() const
{
    // Use the same filter set as source reconstruction. The row and region
    // checks still decide whether a local replacement is safe.
    return VulkanNativeReconstruction::SupportsArtwork(FinalAlgorithm);
}

void VulkanScanoutRenderer::RecordArtworkFootprint(u32 engine,u32 line,const std::array<u32,4>& sources)
{
    if (!FinalRequested || MaskedEdgesRequested || SourceDiagnostic || PresentationSupersample) return;
    if (!PatchFilterEligible()) return;
    const auto& lcd=Batch->Rows[line];
    const auto& row=lcd.Engines[engine];
    // Start with one clamped tiled affine layer and ordinary opaque
    // companions. A window, color effect or transformed/special OBJ can
    // make a source's original bounding box insufficient.
    if ((row.Blend&0xc0u) || ((row.Brightness&0xc000u) && (row.Brightness&31u)) ||
        ((row.Layers&16u) && row.OBJMosaic)) return;
    if (!((row.Layers&4u) && row.BG[2].Type==Affine) &&
        !((row.Layers&8u) && row.BG[3].Type==Affine)) return;
    auto& footprint=ArtworkFootprints[engine^lcd.MainLCD];
    const u32 backdrop=row.Palette[0]&0x7fffu;
    if (footprint.ProvenRows.any() && footprint.Backdrop!=backdrop) return;
    bool affine=false;
    for (u32 bg=0;bg<4;++bg)
    {
        if (!(row.Layers&(1u<<bg))) continue;
        const auto& source=row.BG[bg];
        if (source.Type==NoBG) continue;
        if ((row.Control[bg]&64u) || source.Type>Affine) return;
        const auto* bounds=BackgroundCache->OccupiedTiledBounds(sources[bg]);
        if (!bounds) return;
        if (source.Type==Affine)
        {
            if (affine || (row.Control[bg]&8192u) || source.Artwork==VulkanBitmapSources::NoSource) return;
            affine=true;
            if (bounds->Left>=bounds->Right || bounds->Top>=bounds->Bottom) continue;
            // Enclose the native sample and all presentation subpixels,
            // including the adjacent native texels used by contour support.
            const auto pad=[](int dx,int dy) { return 1+(std::abs(dx)+std::abs(dy)+255)/256; };
            const int dx=pad(source.DX,source.StepYX), dy=pad(source.DY,source.StepYY);
            int first=0,end=256;
            AffineTileBounds::Clip(source.X,source.DX,bounds->Left-dx,bounds->Right+dx,first,end);
            AffineTileBounds::Clip(source.Y,source.DY,bounds->Top-dy,bounds->Bottom+dy,first,end);
            footprint.Transformed.Include(bg,first,end,line);
        }
        else
        {
            const int width=source.Size&65535u,height=source.Size>>16u;
            const int y=(source.Y>>8)&(height-1);
            if (y<bounds->Top || y>=bounds->Bottom || bounds->Left>=bounds->Right) continue;
            const int x=(source.X>>8)&(width-1);
            footprint.Ordinary.Include(bounds->Left-x,bounds->Right-x,line);
            footprint.Ordinary.Include(bounds->Left-x+width,bounds->Right-x+width,line);
            if (source.Artwork==VulkanBitmapSources::NoSource || !ArtworkConfig.Mask || ArtworkConfig.Premultiplied)
                footprint.NeedsCompletedBase=true;
        }
    }
    if (!affine) return;
    if (row.Layers&16u)
    {
        const auto& sprites=Prefetch[engine];
        const auto& gpu2d=engine ? GPU.GPU2D_B : GPU.GPU2D_A;
        if (sprites.Line!=line || sprites.Control!=gpu2d.DispCnt) return;
        for (u32 i=0;i<sprites.Count;++i)
        {
            const auto& sprite=sprites.Objects[i];
            if (sprite.Left>=256) continue;
            if (sprite.Format>=2 || (sprite.Flags&0xff00002cu)!=0x10000000u) return;
            footprint.Ordinary.Include(sprite.Left,sprite.Right,line);
            footprint.NeedsCompletedBase=true;
        }
    }
    footprint.Backdrop=backdrop;
    footprint.ProvenRows.set(line);
}

void VulkanScanoutRenderer::RecordSpriteFootprint(u32 engine,u32 line)
{
    const auto& lcd=Batch->Rows[line];
    const auto& row=lcd.Engines[engine];
    auto& footprint=SpriteFootprints[engine^lcd.MainLCD];
    const bool unusedWindow=(row.Display&0x8000u)!=0u;
    if (!unusedWindow && (SourceDiagnostic || MaskedEdgesRequested || PresentationSupersample)) return;
    const auto& sprites=Prefetch[engine];
    const auto& gpu2d=engine ? GPU.GPU2D_B : GPU.GPU2D_A;
    if ((row.Layers&16u) && (sprites.Line!=line || sprites.Control!=gpu2d.DispCnt)) return;
    const u32 effect=(row.Blend>>6u)&3u;
    if ((effect>=2u && (row.Factors&0x001f0000u)) ||
        ((row.Brightness&0xc000u) && (row.Brightness&31u))) return;
    u32 text=0;
    for (u32 bg=0;bg<4;++bg)
    {
        if (!(row.Layers&(1u<<bg)) || row.BG[bg].Type==NoBG) continue;
        if (row.BG[bg].Type>Text8 || (!unusedWindow && (row.Control[bg]&64u))) return;
        text|=1u<<bg;
        footprint.OrdinaryArtwork=true;
        const u32 artwork=row.BG[bg].Artwork;
        footprint.NeedsCompletedBase|=artwork==VulkanBitmapSources::NoSource || (artwork&OpaqueBackgroundUnderlay);
    }
    // Both inputs to the patch are fully composed. A blend between tile
    // backgrounds is independent of ordinary opaque OBJ outside its bounds.
    // Keep the completed filter there, including the blended panel edges.
    // Inside the patch scanout still resolves priority and both operands.
    const u32 target1=row.Blend&63u, target2=(row.Blend>>8u)&63u;
    if (effect==1u && target1)
    {
        const bool tileBlend=(target2&text) && !(target2&16u);
        const bool spriteBlend=(target2&16u) && !(target2&~48u);
        if ((target1&~text) || (!tileBlend && !spriteBlend) || !ReconstructAffineCoverage) return;
        footprint.TileBlend|=tileBlend;
    }
    if (row.Layers&16u)
    {
        if (row.OBJMosaic) return;
        for (u32 n=0;n<row.OBJCount;++n)
        {
            const auto& sprite=Batch->Objects[row.OBJBase+n];
            if (sprite.Left>=256) continue;
            if (sprite.Format>=2 || (sprite.Flags&0xff00000cu)!=0x10000000u) return;
            if (!(sprite.Flags&32u))
            {
                footprint.OrdinaryArtwork=true;
                footprint.NeedsCompletedBase=true;
            }
        }
    }
    footprint.ProvenRows.set(line);
}

VulkanScanoutRenderer::LCDRect VulkanScanoutRenderer::ForegroundPane::GetPatch() const
{
    if (Capture || IncompleteArtwork || Sprites.Empty()) return {};
    // The compositor reads ownership bits throughout the enclosing rectangle.
    // Even rows between disjoint groups must have produced those bits.
    for (int y=Sprites.Top;y<Sprites.Bottom;++y)
        if (!ProvenRows[y]) return {};
    if (Rejected.none()) return Sprites;

    // A native underlay that removed a winning OBJ cannot serve as fallback
    // for that OBJ. Only narrow a resolve when the base retains every winner.
    if (ExcludesNativeOBJ) return {};

    // Treat overlapping boxes as one group, including indirect overlaps.
    // One OAM slot may be rewritten during scanout. Its union deliberately
    // keeps all poses together. Only pay for grouping on a failed proof.
    const auto overlaps=[](const LCDRect& a,const LCDRect& b) {
        return a.Left<b.Right && b.Left<a.Right && a.Top<b.Bottom && b.Top<a.Bottom;
    };
    auto unsafe=Rejected;
    std::array<u8,128> pending;
    unsigned count=0;
    for (unsigned i=0;i<Bounds.size();++i)
        if (unsafe[i]) pending[count++]=u8(i);
    for (unsigned next=0;next<count;++next)
    {
        const auto& rejected=Bounds[pending[next]];
        for (unsigned i=0;i<Bounds.size();++i)
            if (!unsafe[i] && overlaps(Bounds[i],rejected))
            {
                unsafe.set(i);
                pending[count++]=u8(i);
            }
    }

    LCDRect patch;
    for (unsigned i=0;i<Bounds.size();++i)
    {
        const auto& box=Bounds[i];
        if (unsafe[i] || box.Empty()) continue;
        patch.Include(box.Left,box.Right,box.Top);
        patch.Include(box.Left,box.Right,box.Bottom-1);
    }
    // A single resolve cannot exclude a rejected island between safe groups.
    for (unsigned i=0;i<count;++i)
        if (overlaps(patch,Bounds[pending[i]])) return {};
    return patch;
}

void VulkanScanoutRenderer::RecordForegroundPane(u32 line)
{
    auto& lcd=Batch->Rows[line];
    auto& row=lcd.Engines[0];
    const auto& sprites=Prefetch[0];
    const auto& extents=sprites.AffineArtwork;
    auto& footprint=ForegroundPanes[lcd.MainLCD];
    if (extents.Left>=extents.Right || footprint.Capture || footprint.IncompleteArtwork) return;
    if (row.BG[0].Type!=Raster3D || (row.Layers&17u)!=17u || (row.Display&0xe000u) ||
        row.OBJMosaic || ((row.Blend&0xc0u) && (row.Blend&63u)) ||
        sprites.Line!=line || sprites.Control!=GPU.GPU2D_A.DispCnt) return;

    // The topmost 2D BG can hide the live 3D layer in a bounded region.
    // A priority tie is insufficient because 3D is BG0.
    u32 pane=4,priority=row.Control[0]&3u;
    for (u32 bg=1;bg<4;++bg)
        if ((row.Layers&(1u<<bg)) && row.BG[bg].Type!=NoBG && (row.Control[bg]&3u)<priority)
        {
            pane=bg;
            priority=row.Control[bg]&3u;
        }
    if (pane==4 || row.BG[pane].Type>Text8 || (row.Control[pane]&64u)) return;

    const auto end=sprites.Objects.begin()+sprites.Count;
    if (std::any_of(sprites.Objects.begin(),end,[](const ScanoutOBJ& sprite) {
        return sprite.Left<256 && (sprite.Format>=2 || (sprite.Flags&0xff00000cu)!=0x10000000u);
    })) return;
    row.StackOptions|=ForegroundPaneMask;

    footprint.ProvenRows.set(line);
    footprint.ExcludesNativeOBJ |= (row.StackOptions&LiveAffineOBJ)!=0;
    if (std::none_of(sprites.Objects.begin(),end,[priority](const ScanoutOBJ& sprite) {
        return IsAffineArtwork(sprite) && (sprite.Flags&3u)<=priority;
    })) return;
    row.StackOptions|=AffineArtworkCoverage;
    LatchSpriteArtwork(0,line);
    // Group by the actual sampling footprints on this scanline. A gap
    // between sprites needs no opaque underlay, even if it contains 3D.
    struct Span { int Left, Right; unsigned Slot; };
    std::array<Span,128> spans;
    unsigned count=0;
    for (u32 n=0;n<row.OBJCount;++n)
    {
        const auto& sprite=Batch->Objects[row.OBJBase+n];
        if (!IsAffineArtwork(sprite) || (sprite.Flags&3u)>priority) continue;
        const auto* occupied=(!sprite.ArtworkRegion && ArtworkCache) ?
            ArtworkCache->OccupiedBounds(sprite.Artwork) : nullptr;
        if (!occupied)
        {
            footprint.IncompleteArtwork=true;
            return;
        }
        const auto [first,last]=AffineArtworkSpan(sprite,occupied);
        const int left=std::max(first,0), right=std::min(last,256);
        if (left>=right) continue;
        const unsigned slot=(sprite.Flags>>8)&127u;
        footprint.Bounds[slot].Include(left,right,line);
        spans[count++]={left,right,slot};
    }
    if (!count) return;
    std::sort(spans.begin(),spans.begin()+count,[](Span a,Span b) { return a.Left<b.Left; });
    const auto& b=row.BG[pane];
    const TiledBGSourceLayout layout {b.Size&65535u,b.Size>>16,b.Type,b.PaletteBase,b.Tile,b.Map,false};
    const u32 y=u32(b.Y>>8)&(layout.Height-1);
    const auto* bytes=GPU.VRAMFlat_ABG;
    int right=0;
    for (unsigned i=0;i<count;++i)
    {
        // Overlaps inherit a failed proof at resolve time, so even if the
        // first span stops at a hole its whole interval can be skipped.
        for (int x=std::max(right,spans[i].Left);x<spans[i].Right;++x)
        {
            const u32 sx=(u32(b.X>>8)+x)&(layout.Width-1);
            const u32 map=layout.MapAddress(sx,y)&0x7ffffu;
            const u32 address=layout.PixelAddress(u32(bytes[map])|(u32(bytes[map+1])<<8),sx,y);
            const bool opaque=layout.Type==Text4 ?
                ((bytes[(address>>1)&0x7ffffu]>>((address&1u)*4u))&15u)!=0 :
                bytes[address&0x7ffffu]!=0;
            if (!opaque)
            {
                footprint.Rejected.set(spans[i].Slot);
                break;
            }
        }
        right=std::max(right,spans[i].Right);
    }
    footprint.Sprites.Include(spans[0].Left,right,line);
}

void VulkanScanoutRenderer::SnapshotBGPalette(unsigned engine)
{
    if (engine) {
        auto dirty = GPU.VRAMDirty_BBGExtPal.DeriveState(GPU.VRAMMap_BBGExtPal, GPU);
        GPU.MakeVRAMFlat_BBGExtPalCoherent(dirty);
    } else {
        auto dirty = GPU.VRAMDirty_ABGExtPal.DeriveState(GPU.VRAMMap_ABGExtPal, GPU);
        GPU.MakeVRAMFlat_ABGExtPalCoherent(dirty);
    }
    SnapshotRegion(2+engine,Batch->ExtPalette[engine],engine ? GPU.VRAMFlat_BBGExtPal : GPU.VRAMFlat_ABGExtPal,
                   sizeof(Batch->ExtPalette[engine]),GPU.FlatBGExtPalRevision[engine]);
}

void VulkanScanoutRenderer::DrawSprites(u32 line)
{
    for (unsigned e=0;e<2;++e) {
        auto& engine=e ? GPU.GPU2D_B : GPU.GPU2D_A;
        const auto* oam=reinterpret_cast<const u16*>(GPU.OAM+e*1024);
        Prefetch[e].Latch(engine,oam,line);
        if (ReconstructAffineCoverage && engine.Enabled && engine.OBJEnable)
            Prefetch[e].LatchLocalizedMarker(oam);
        if (BitmapStackRequested && engine.Enabled && engine.OBJEnable)
            Prefetch[e].LatchBitmapStack(oam,engine.DispCnt);
        // Live capture validates this mapping even with the clean legacy
        // candidate disabled. A stale prefetch must not veto the handoff.
        if (!e && engine.Enabled && engine.OBJEnable &&
            (HybridSettings.CleanLegacy || NativeStackForegroundRequested || RetainBitmapLCD))
            std::copy_n(GPU.VRAMMap_AOBJ,16,PrefetchedMainOBJMap.begin());
        if (!engine.Enabled || !Prefetch[e].Count) continue;
        if ((ReconstructConnectedArtwork || ReconstructOpaqueArtwork) && ArtworkCache)
        {
            auto& plan=ConnectedArtwork[e];
            if (!plan) plan=std::make_unique<ConnectedOBJSourcePlan>();
            plan->Update(oam,engine.DispCnt,true,ReconstructOpaqueArtwork,192);
        }
        if (RetainBitmapLCD)
            std::copy_n(e ? GPU.VRAMMap_BOBJ : GPU.VRAMMap_AOBJ,e ? 8 : 16,CaptureOBJMaps[e].begin());
        if (Movies && !(engine.DispCnt&0x40) && !engine.OBJMosaicSize[0] && !engine.OBJMosaicSize[1])
            std::copy_n(e ? GPU.VRAMMap_BOBJ : GPU.VRAMMap_AOBJ,e ? 8 : 16,MovieOBJMaps[e].begin());
        else MovieOBJMaps[e].fill(0);
        NonStupidBitField<1024> artworkDirty {};
        if (e) {
            auto dirty=GPU.VRAMDirty_BOBJ.DeriveState(GPU.VRAMMap_BOBJ,GPU);
            GPU.MakeVRAMFlat_BOBJCoherent(dirty);
            SnapshotRegion(5,Batch->SubOBJ,GPU.VRAMFlat_BOBJ,sizeof(Batch->SubOBJ),GPU.FlatBOBJRevision);
            if (ArtworkCache)
                for (auto it=dirty.Begin();it!=dirty.End();++it) artworkDirty[*it]=true;
        } else {
            auto dirty=GPU.VRAMDirty_AOBJ.DeriveState(GPU.VRAMMap_AOBJ,GPU);
            GPU.MakeVRAMFlat_AOBJCoherent(dirty);
            SnapshotRegion(4,Batch->MainOBJ,GPU.VRAMFlat_AOBJ,sizeof(Batch->MainOBJ),GPU.FlatAOBJRevision);
            if (ArtworkCache)
                for (auto it=dirty.Begin();it!=dirty.End();++it) artworkDirty[*it]=true;
        }
        if (ArtworkCache)
            ArtworkCache->ObserveMemory(e,e ? GPU.VRAMFlat_BOBJ : GPU.VRAMFlat_AOBJ,e ? sizeof(Batch->SubOBJ) : sizeof(Batch->MainOBJ),
                artworkDirty,reinterpret_cast<const u16*>(GPU.Palette+(e ? 0x600 : 0x200)),nullptr);
    }
}

void VulkanScanoutRenderer::LatchSpriteArtwork(u32 engine, u32 line, int marker, bool includeOrdinary, bool affineMaterials)
{
    if (!ArtworkCache || !ArtworkCache->HasMemory(engine)) return;
    const auto& prefetched=Prefetch[engine];
    const auto* connected=ConnectedArtwork[engine].get();
    auto& row=Batch->Rows[line].Engines[engine];
    ArtworkCache->BeginBatch(engine);
    ArtworkCache->ObservePalettes(engine,reinterpret_cast<const u16*>(GPU.Palette+(engine ? 0x600 : 0x200)),
        reinterpret_cast<const u16*>(Batch->OBJPalette[engine]));
    const u32 rowIndex=engine*192+line;
    const bool blendOBJ=(row.Blend&0xc0u)==0x40u && (row.Blend&16u);
    if (ReconstructOpaqueArtwork && connected && prefetched.Line==line &&
        (row.StackOptions&AffineArtworkCoverage) && !blendOBJ && !connected->GetNested().empty())
    {
        std::array<ScanoutOBJ*,128> observed {};
        for (u32 i=0;i<row.OBJCount;++i) observed[prefetched.Indices[i]]=&Batch->Objects[row.OBJBase+i];
        for (const auto& group : connected->GetNested())
        {
            auto* root=observed[group.Root];
            if (!root || !IsAffineArtwork(*root)) continue;
            const u32 source=ArtworkCache->FindAssembly(engine,group.Layout);
            if (!ArtworkCache->RequestReconstruction(source)) continue;
            root->Artwork=source;
            root->Flags|=NestedArtworkRoot;
            ArtworkCache->PinRowSource(rowIndex,source);
            for (int member : group.Members)
                if (member!=group.Root && observed[member]) observed[member]->Flags|=NestedArtworkMember;
        }
    }
    for (u32 i=0;i<row.OBJCount;++i)
    {
        auto& sprite=Batch->Objects[row.OBJBase+i];
        const bool material=(affineMaterials || ((row.StackOptions&HybridBitmapStack) && sprite.Format==2)) &&
            IsAffineMaterial(sprite);
        const bool ordinary=(includeOrdinary || (marker>=0 && prefetched.Indices[i]==marker && !(sprite.Flags&3u))) &&
            (sprite.Flags&0xff00002cu)==0x10000000u && sprite.Format<2;
        if ((!IsAffineArtwork(sprite) && !material && !ordinary) || sprite.Artwork!=VulkanOBJSources::NoSource ||
            (sprite.Flags&NestedArtworkMember)) continue;
        if (!material && ReconstructConnectedArtwork && connected && prefetched.Line==line)
        {
            const auto& joined=connected->Get(prefetched.Indices[i]);
            if (joined.Region)
            {
                const u32 source=ArtworkCache->Find(engine,joined.Layout);
                if (ArtworkCache->RequestReconstruction(source))
                {
                    sprite.Artwork=source;
                    sprite.ArtworkRegion=joined.Region;
                }
            }
        }
        if (sprite.Artwork==VulkanOBJSources::NoSource)
        {
            const OBJSourceLayout layout {sprite.Format,sprite.Size&65535u,sprite.Size>>16u,
                sprite.Base,sprite.Stride,sprite.PaletteBase,bool(sprite.Flags&16u),true};
            const u32 source=ArtworkCache->Find(engine,layout);
            if (ArtworkCache->RequestReconstruction(source)) sprite.Artwork=source;
        }
        if (sprite.Artwork!=VulkanOBJSources::NoSource)
            ArtworkCache->PinRowSource(rowIndex,sprite.Artwork);
    }
}

void VulkanScanoutRenderer::SnapshotOBJPalette(unsigned e)
{
    if (e) {
        auto dirty=GPU.VRAMDirty_BOBJExtPal.DeriveState(&GPU.VRAMMap_BOBJExtPal,GPU);
        GPU.MakeVRAMFlat_BOBJExtPalCoherent(dirty);
    } else {
        auto dirty=GPU.VRAMDirty_AOBJExtPal.DeriveState(&GPU.VRAMMap_AOBJExtPal,GPU);
        GPU.MakeVRAMFlat_AOBJExtPalCoherent(dirty);
    }
    SnapshotRegion(6+e,Batch->OBJPalette[e],e ? GPU.VRAMFlat_BOBJExtPal : GPU.VRAMFlat_AOBJExtPal,
                   sizeof(Batch->OBJPalette[e]),e ? GPU.FlatBOBJExtPalRevision : GPU.FlatAOBJExtPalRevision);
}

void VulkanScanoutRenderer::DrawScanline(u32 line)
{
    if (line >= 192) return;
    if (!line)
    {
        OrdinarySpritePlanes=0;
        FilteredCaptureRows=0;
        FilteredCaptureBankMask=0;
    }
    if (Wide) Wide->BeginLine(line);
    const u32 y = GPU.VCount;
    auto& a = GPU.GPU2D_A;
    auto& b = GPU.GPU2D_B;
    const auto setFragmentRoute=[](FragmentedLCD& lcd,u32 y,VulkanLayerFragmentation::Route route) {
        lcd.Final.set(y,route==VulkanLayerFragmentation::Route::Final);
        lcd.Current.set(y,route==VulkanLayerFragmentation::Route::Current);
    };
    const bool observeFragmentation=Fragmentation.Active() && GPU.ScreensEnabled && y<192;
    if (observeFragmentation)
    {
        for (const auto* engine:{&a,&b})
            if (const auto changed=Fragmentation.Observe(GPU,line,*engine))
                for (auto& lcd:FragmentedRows)
                    for (u32 previous=changed->Start;previous<line;++previous)
                        if (lcd.Graphics.test(previous) && lcd.EngineB.test(previous)==bool(engine->Num))
                            setFragmentRoute(lcd,previous,changed->To);
        Fragmentation.ClearWrites();
    }
    if (OrdinaryLayersRequested || BitmapStackRequested)
    {
        OrdinaryRows.set(line,y==line);
        OrdinaryWindows|=OrdinaryLayersRequested && ((a.DispCnt|b.DispCnt)&(1u<<15))!=0;
    }
    if (First >= 0 && (int(line) != Last+1 || int(y) <= LastRasterY)) Flush();
    const bool textA = a.LayerEnable & ((a.DispCnt&8) ? 14 : 15);
    const u32 opaqueMain=SnapshotBackgrounds(textA, b.LayerEnable&15);

    if (textA && (a.DispCnt & (1u<<30))) SnapshotBGPalette(0);
    if ((b.LayerEnable & 15) && (b.DispCnt & (1u<<30))) SnapshotBGPalette(1);
    if (!line)
    {
        InitialSubBGRevision=GPU.FlatBBGRevision;
        InitialSubPaletteRevision=GPU.FlatBGExtPalRevision[1];
    }
    DarkSubPrefix=(!line || DarkSubPrefix) && MasterBrightnessForcesBlack(GPU.MasterBrightnessB);
    if (Wide)
    {
        Wide->ObserveCopiedTextMemory(0,line,GPU.FlatABGRevision,(a.DispCnt&(1u<<30)) ? GPU.FlatBGExtPalRevision[0] : 0);
        Wide->ObserveCopiedTextMemory(1,line,GPU.FlatBBGRevision,(b.DispCnt&(1u<<30)) ? GPU.FlatBGExtPalRevision[1] : 0);
    }
    for (unsigned e=0;e<2;++e)
        if (std::any_of(Prefetch[e].Objects.begin(),Prefetch[e].Objects.begin()+Prefetch[e].Count,
                        [](const ScanoutOBJ& o){return (o.Flags&16)!=0;})) SnapshotOBJPalette(e);
    const u32 bank = (a.DispCnt>>18)&3u;
    const bool vramDisplay = ((a.DispCnt>>16)&3u)==2 && (GPU.VRAMMap_LCDC&(1u<<bank)) && y<192;
    const u32 control=GPU.CaptureCnt;
    const auto layout=DisplayCaptureLayout::Decode(control);
    const bool capture=GPU.CaptureEnable && y<layout.Height() && (GPU.VRAMMap_LCDC&(1u<<layout.Bank));
    if (capture && OrdinaryLayersRequested) OrdinaryCaptureBanks|=1u<<layout.Bank;
    u32 directMovie=0;
    const bool movieLine=Movies && GPU.ScreensEnabled && y==line && !GPU.CaptureEnable;
    if (Movies)
    {
        if (line==0)
        {
            OpaqueMovieRows = {};
            Movies->BeginFrame(GPU);
        }
        if (GPU.CaptureEnable) Movies->Detector.CaptureWrite(layout.Bank);
        if (vramDisplay && movieLine)
            directMovie=Movies->LatchDirectDisplay(GPU, bank, GPU.ScreenSwap ? 0 : 1, line, GPU.MasterBrightnessA);
    }
    const auto sources=DisplayCaptureLayout::DecodeSources(control);
    const bool needsB=capture && sources.ReadsB();
    const bool fifoB=needsB && sources.FIFO;
    const bool bankB=needsB && !fifoB && (GPU.VRAMMap_LCDC&(1u<<bank));
    const unsigned bChunk=DisplayCaptureLayout::SourceBRowAddress(control,a.DispCnt,y)/256;
    if (Wide && capture)
        Wide->ObserveCaptureLine(control,y,bankB ? bank*BankBytes+bChunk*256 : ~0u);
    const unsigned halves=layout.Width()/128;
    auto pending=[&](unsigned first,unsigned count) {
        return BatchWrites[bank][first] || (count==2 && BatchWrites[bank][first+1]);
    };
    if ((vramDisplay && pending(2*y,2)) || (bankB && pending(bChunk,halves))) Flush();

    // At most two 512-byte bitmap rows per engine. Text history shares the arena.
    if (HistoryBGBytes+4*CaptureCopyTracker::RowBytes>sizeof(Batch->HistoryBG)) Flush();
    if (First < 0) First = line;
    Last = line;
    LastRasterY = y;
    auto& row = Batch->Rows[line];
    row = {};
    row.Y = y;
    row.MainLCD = GPU.ScreenSwap ? 0 : 1;
    row.RasterEnabled = y < 192 && !GPU.GPU3D.AbortFrame;
    const u32 scroll = GPU.GPU3D.GetRenderXPos();
    row.Scroll = scroll & 256 ? int(scroll)-512 : int(scroll);
    auto latchBank=[&](u32* destination,unsigned first,unsigned count) {
        for (unsigned half=0; half<count; ++half) {
            const unsigned chunk=first+half;
            if (DirtyChunks[bank][chunk]) {
                // Read the old device-owned row before any invocation can overwrite it.
                const VkDeviceSize source=CaptureBase*4+bank*BankBytes+chunk*256;
                const auto target=reinterpret_cast<u8*>(destination+half*64)-reinterpret_cast<u8*>(Batch.get());
                BankInputs.push_back({source,VkDeviceSize(target),256});
            } else std::memcpy(destination+half*64,GPU.VRAM[bank]+chunk*256,256);
        }
    };
    auto latchEnhanced=[&](unsigned stream,unsigned first,unsigned count) {
        u32 valid=0;
        if (!RetainEnhancedCapture) return valid;
        const u32 samples=Scale*Scale;
        for (unsigned half=0; half<count; ++half)
        {
            const unsigned chunk=first+half;
            if (!EnhancedChunks[bank][chunk]) continue;
            const VkDeviceSize from=CaptureBase+bank*BankBytes/2+chunk*128;
            const VkDeviceSize to=stream*Area+line*256+half*128;
            VisualFeedback.push_back({from*samples*4, sizeof(Inputs)+to*samples*4, 128*samples*4});
            valid|=1u<<half;
        }
        return valid;
    };
    if (line == 0) CrossfadeRowsValid = true;
    if (Crossfade.Watching() && (!vramDisplay || y != line || !GPU.ScreensEnabled || capture ||
        directMovie || DirtyChunks[bank][2*y] || DirtyChunks[bank][2*y+1])) CrossfadeRowsValid = false;
    if (vramDisplay)
    {
        latchBank(row.Aux,2*y,2);
        // Latch the old LCD image before this row can be recaptured. It
        // is in display order, unlike the sample-major hardware feedback.
        auto& image=DisplayImages[bank];
        // Only edited histories need the final filter's neighbourhood.
        const u32 valid=image.Latch(y,DisplayEditGuard);
        if (valid && !directMovie && RetainBitmapLCD && y==line &&
            (image.Valid[2*y] || !EnhancedChunks[bank][2*y]) && (image.Valid[2*y+1] || !EnhancedChunks[bank][2*y+1]))
        {
            const VkDeviceSize stride=256*Scale*Scale*sizeof(u32);
            if (!image.Reads.empty() && image.Reads.back().srcOffset+image.Reads.back().size==y*stride)
                image.Reads.back().size+=stride;
            else image.Reads.push_back({y*stride,sizeof(Inputs)+line*stride,stride});
            row.EnhancedAux=valid|4u;
            if (GPU.ScreensEnabled && (valid>>3))
                RetainedLCDRows[row.MainLCD].Partial.set(line);
        }
        else row.EnhancedAux=latchEnhanced(0,2*y,2);
        if (GPU.ScreensEnabled) RetainedLCDRows[row.MainLCD].Set(line,row.EnhancedAux&3u);
    }
    else if (((a.DispCnt>>16)&3u)==3) std::memcpy(row.Aux,GPU.DispFIFOBuffer,sizeof(row.Aux));
    bool savedRowAvailable=!bankB;
    if (bankB)
    {
        latchBank(row.SourceB,bChunk,halves);
        row.EnhancedB=latchEnhanced(1,bChunk,halves);
    }
    else if (fifoB) std::memcpy(row.SourceB,GPU.DispFIFOBuffer,layout.Width()*2);

    for (u32 i=0; i<2; ++i) {
        auto& engine = i ? b : a;
        auto& e = row.Engines[i];
        e.BGBase = i ? sizeof(Batch->MainBG) / sizeof(u32) : 0;
        e.Mode = (engine.DispCnt>>16) & (i ? 1u : 3u);
        e.Display = i ? engine.DispCnt & ~0x3f000000u : engine.DispCnt;
        e.Layers = engine.LayerEnable;
        e.Brightness = i ? GPU.MasterBrightnessB : GPU.MasterBrightnessA;
        // Observe the physical LCD route from the same immutable fields the
        // shader consumes, independent of the CPU register demand snapshot.
        if (auto* shadow = LCDRouteShadow::Current())
        {
            using S = LCDRouteShadow;
            const auto source = GPU.ScreensEnabled ? S::DisplayMode(e.Mode) : S::Source::Off;
            const u16 brightness = GPU.ScreensEnabled && e.Mode ?
                S::BrightnessValue(e.Brightness >> 14, e.Brightness & 31) : 0;
            const u8 displayBank = source == S::Source::VRAM ? u8((e.Display >> 18) & 3) : S::Unknown;
            shadow->Select(S::Phase::Native, row.MainLCD ^ i, line, line + 1,
                {source, brightness ? S::Brightness::Physical : S::Brightness::None, u8(i), displayBank, brightness});
            shadow->ForwardNative(row.MainLCD ^ i, line, line + 1);
        }
        e.Blend = engine.BlendCnt;
        e.Factors = engine.EVA | (u32(engine.EVB)<<8) | (u32(engine.EVY)<<16);
        e.Mosaic = engine.BGMosaicSize[0];
        e.OBJMosaic = engine.OBJMosaicSize[0];
        e.OBJBase = ObjectCount;
        e.OBJCount = Prefetch[i].Count;
        if (movieLine)
        {
            if (!i && directMovie)
                e.MovieControl=directMovie;
            else if (e.Mode==1)
            {
                const auto source=Movies->LatchLayer(GPU,i);
                e.MovieLayer=source.Layer;
                e.MovieBank=source.Bank;
                e.MovieBase=source.Base;
                e.MovieHeight=source.Height;
                e.MovieControl=source.Control;
                if (source.Layer==16)
                    std::copy_n(MovieOBJMaps[i].begin(),MovieOBJMaps[i].size(),e.MovieMap);
            }
        }
        if (RetainEnhancedCapture || NativeCapturePrecision)
        {
            if (i)
            {
                std::copy_n(GPU.VRAMMap_BBG, 8, e.BGMap);
                std::copy_n(GPU.VRAMMap_BOBJ, 8, e.OBJMap);
            }
            else
            {
                std::copy_n(GPU.VRAMMap_ABG, 32, e.BGMap);
                std::copy_n(GPU.VRAMMap_AOBJ, 16, e.OBJMap);
            }
        }
        std::copy_n(Prefetch[i].Objects.begin(), e.OBJCount, Batch->Objects+ObjectCount);
        // Enhanced bitmap sprites use the display-time latch. Guest integer
        // coordinates stay exactly as prefetched, even across a latch change.
        if (RetainEnhancedCapture && Prefetch[i].HasBitmapMosaic && engine.OBJMosaicLine<=y)
            for (u32 n=0;n<e.OBJCount;++n)
            {
                auto& sprite=Batch->Objects[ObjectCount+n];
                if (sprite.Format==2 && (sprite.Flags&4))
                    sprite.ArtworkRegion|=(y-engine.OBJMosaicLine)<<16;
            }
        ObjectCount += e.OBJCount;
        std::memcpy(e.Palette,GPU.Palette+(i ? 0x400 : 0),sizeof(e.Palette));
        for (unsigned bg=0;bg<4;++bg) {
            e.Control[bg]=engine.BGCnt[bg];
            e.BG[bg]=LatchBG(engine,bg,y);
        }
        if (e.Mode==1 && (i || !GPU.CaptureEnable))
        for (u32 bg=2;bg<4;++bg)
        {
            if (!(e.Layers&(1u<<bg))) continue;
            auto& source=e.BG[bg];
            const int address=StreamAddress(source,e.Control[bg],i ? 0x20000 : 0x80000);
            if (address<0) continue;
            const u32 bytes=source.Type==DirectBitmap ? 512 : 256;
            const u8* memory=i ? GPU.VRAMFlat_BBG : GPU.VRAMFlat_ABG;
            source.Tile=PackedBitmapRow | ((sizeof(Batch->MainBG)+sizeof(Batch->SubBG)+HistoryBGBytes)/sizeof(u32));
            std::memcpy(Batch->HistoryBG+HistoryBGBytes,memory+address,bytes);
            HistoryBGBytes+=bytes;
            if (source.Type!=DirectBitmap || !RetainEnhancedCapture || y!=line ||
                (e.Layers&12u)==12u || !CopiedCaptures.HasVRAMLinks()) continue;
            const auto copy=CopiedCaptures.MatchMapped((i ? 0x06200000u : 0x06000000u)+address,
                address,e.BGMap[address>>14],GPU.VRAM,GPU.VRAMMask);
            if (!copy || copy->Y!=y) continue;
            const u32 origin=CopiedBanks[copy->Slot];
            if (origin==SavedBank)
            {
                // Source B and saved rows share the second feedback plane.
                // Slot history stays on the GPU and never supplies DS capture.
                if (!savedRowAvailable) continue;
                savedRowAvailable=false;
                const VkDeviceSize stride=256*Scale*Scale*sizeof(u32);
                auto& saved=SavedCopies[copy->Slot];
                // A second LCD is replaying a RAM copy from this same bank.
                // The copy preserves raster samples, not a screen-local UI
                // companion. Keep both views on the same retained product.
                auto& main=row.Engines[0];
                if (i && (main.StackOptions&CaptureTileForeground) && saved.SourceBank==layout.Bank)
                {
                    main.StackOptions&=~(CaptureTileForeground|CaptureEndpoints);
                    CaptureDisplayRows.reset(y);
                }
                auto& ranges=saved.Rows;
                if (!ranges.empty() && ranges.back().srcOffset+ranges.back().size==y*stride)
                    ranges.back().size+=stride;
                else ranges.push_back({y*stride,sizeof(Inputs)+(192+y)*stride,stride});
                source.Tile|=SavedBitmapRow;
            }
            else
            {
                if (!EnhancedChunks[origin][2*y] || !EnhancedChunks[origin][2*y+1]) continue;
                e.BGMap[y>>5]=1u<<origin;
            }
            source.Map=0;
            source.Y=y<<8;
            source.StepYY=256;
        }
        // A row copied via RAM may still use its original GPU samples. Only
        // redirect the enhanced sampling map, for an identity direct bitmap
        // with a single unambiguous row and no other bitmap on that engine.
        if (RetainEnhancedCapture && CopiedCaptures.HasVRAMLinks() && (e.Layers&12u)!=12u)
        {
            const u32 bg=(e.Layers&4u) ? 2u : 3u;
            const auto& source=e.BG[bg];
            if ((e.Layers&(1u<<bg)) && source.Type==DirectBitmap && !(source.Tile&PackedBitmapRow) && !(e.Control[bg]&64u) &&
                (source.Size&65535u)==256 && source.Map==0 && source.X==0 && source.Y>=0 &&
                source.Y<192*256 && !(source.Y&255) &&
                CapturePresentation::IdentityMatrix(source.DX,source.StepYX,source.DY,source.StepYY))
            {
                const u32 ySource=source.Y>>8, offset=ySource*CaptureCopyTracker::RowBytes;
                auto& mapping=e.BGMap[offset>>14];
                const auto copy=CopiedCaptures.MatchMapped((i ? 0x06200000u : 0x06000000u)+offset,
                    offset,mapping,GPU.VRAM,GPU.VRAMMask);
                if (copy && copy->Y==ySource)
                {
                    const u32 origin=CopiedBanks[copy->Slot];
                    if (origin!=SavedBank && EnhancedChunks[origin][ySource*2] && EnhancedChunks[origin][ySource*2+1])
                        mapping=1u<<origin;
                }
            }
        }
        struct WindowRow {u32 WinPos[4],WinRegs,WinMask,OBJWindowEnabled;} window {};
        const auto active = LatchWindowScanline(window,engine,0);
        engine.Win0Active=active[0]; engine.Win1Active=active[1];
        std::copy_n(window.WinPos,4,e.WinPos);
        e.WinMask=window.WinMask; e.WinRegs=window.WinRegs;
        e.Output = !engine.Enabled ? (i ? White : Black) : engine.ForcedBlank ? White : ComposeLayers;
        if (!GPU.ScreensEnabled) e.Mode=4;
        else if (y>=192) e.Mode=0;
        auto fragment=VulkanLayerFragmentation::Route::Reconstruct;
        if (observeFragmentation && e.Mode==1 && e.Output==ComposeLayers)
        {
            fragment=Fragmentation.GetRoute(i);
            auto& lcd=FragmentedRows[i^row.MainLCD];
            lcd.Graphics.set(y);
            lcd.EngineB.set(y,i!=0);
            setFragmentRoute(lcd,y,fragment);
        }
        if (e.Mode==1 && e.Output==ComposeLayers && SourceDiagnostic)
            e.StackOptions|=(fragment==VulkanLayerFragmentation::Route::Final ? 1u : SourceDiagnostic)<<DiagnosticModeShift;
        if (!i && FilteredCaptureRequested && !FilteredCaptureUnavailable && FilteredCaptureRows==line &&
            y==line && e.Mode==2 && vramDisplay && e.Output==ComposeLayers && bankB &&
            layout.Height()==192 && !(control&(1u<<24)) && DisplayCaptureLayout::BlendsBothSources(control) &&
            (!line || DisplayCaptureLayout::ProductControl(control)==DisplayCaptureLayout::ProductControl(FilteredCaptureControl)))
        {
            FilteredCaptureControl=control;
            FilteredCaptureBankMask|=(1u<<bank)|(1u<<layout.Bank);
            ++FilteredCaptureRows;
            e.StackOptions|=FilteredCaptureSource;
        }
        if (e.Mode==1 && e.Output==ComposeLayers)
        {
            for (u32 bg=2;bg<4;++bg)
            {
                const auto& layer=e.BG[bg];
                if ((e.Layers&(1u<<bg)) && layer.Type>=Affine && layer.Type<Raster3D &&
                    (!(e.Control[bg]&64u) || !e.Mosaic) &&
                    (CenteringMovesAffineTexels(layer.X,layer.DX,layer.StepYX) ||
                     CenteringMovesAffineTexels(layer.Y,layer.DY,layer.StepYY)))
                    e.StackOptions|=CenteredBackgrounds;
            }
            const auto& sprites=Prefetch[i];
            if ((e.Layers&16u) && std::any_of(sprites.Objects.begin(),sprites.Objects.begin()+sprites.Count,
                [](const ScanoutOBJ& sprite) {
                    return (sprite.Flags&36u)==32u &&
                        (CenteringMovesAffineTexels(sprite.X,sprite.DX,sprite.StepYX) ||
                         CenteringMovesAffineTexels(sprite.Y,sprite.DY,sprite.StepYY));
                }))
                e.StackOptions|=CenteredSprites;
            if (i && NativeCapturePrecision && (e.Layers&16u) &&
                std::any_of(sprites.Objects.begin(),sprites.Objects.begin()+sprites.Count,
                    [](const ScanoutOBJ& sprite) { return sprite.Format==2; }))
                e.StackOptions|=PrecisionCompanionOBJ;
        }
        const auto& artworkSprites=Prefetch[i];
        // BG0 can remain configured for 3D throughout a 2D animation.
        // An alpha-zero clear contributes no layer to the LCD stack.
        const bool empty3D=!i && (e.Display&8u) && ReconstructAffineArtwork && !GPU.CaptureEnable &&
            !SourceDiagnostic && e.Mode==1 && e.Output==ComposeLayers && Raster().HasTransparentRaster();
        if (empty3D) e.Layers&=~1u;
        // An isolated affine OBJ stack can use the normal ordered scanout
        // over BG0. Keep ordinary HUDs on the completed-layer filter.
        const bool affineStack=ReconstructAffineCoverage && ArtworkCache && !SourceDiagnostic &&
            (i || !GPU.CaptureEnable) && (e.Layers&16u) && !(e.Display&0xe000u) &&
            artworkSprites.Line==line && artworkSprites.Control==engine.DispCnt &&
            std::all_of(artworkSprites.Objects.begin(),artworkSprites.Objects.begin()+artworkSprites.Count,
                [](const ScanoutOBJ& obj) { return IsAffineArtwork(obj) || IsAffineMaterial(obj); });
        const bool liveAffine=affineStack && !i && e.Layers==17u && e.BG[0].Type==Raster3D &&
            !row.Scroll && row.RasterEnabled && !Native3DForLCD;
        // Only BG2 and BG3 can supply a transformed tile map. Check the
        // latched sources before inspecting companions on a live 3D row.
        const bool live=!i && (e.Display&8u) && !empty3D;
        const auto tiledBG=[&](u32 bg) {
            return (e.Layers&(1u<<bg)) && (e.BG[bg].Type==Affine || e.BG[bg].Type==ExtendedTile);
        };
        const bool liveTile=live && (e.Layers&1u) && (tiledBG(2) || tiledBG(3)) &&
            e.BG[0].Type==Raster3D && !row.Scroll && row.RasterEnabled && !Native3DForLCD &&
            !(e.Display&0x8000u) && (!(e.Display&0x6000u) || WindowPreservesLayers(e.WinRegs,e.Layers));
        bool orderedStack=false, orderedTile=false, affineWindow=false, windowHUD=false;
        if (ReconstructAffineArtwork && !SourceDiagnostic && (i || !GPU.CaptureEnable) &&
            (live ? liveTile : (e.Display&0xe000u)!=0) && e.Mode==1 && e.Output==ComposeLayers)
        {
            u32 tiled=0,text=0;
            bool discontinuous=false;
            for (u32 bg=0;bg<4;++bg)
            {
                if (!(e.Layers&(1u<<bg)) || (e.Control[bg]&64u)) continue;
                if (e.BG[bg].Type<=Text8) text|=1u<<bg;
                const auto& source=e.BG[bg];
                if (source.Type>=Affine && source.Type<=(live ? ExtendedTile : DirectBitmap))
                {
                    tiled|=1u<<bg;
                    if (!live && int(line)>First && bg>=2)
                    {
                        const auto& prev=Batch->Rows[line-1].Engines[i];
                        const auto& old=prev.BG[bg];
                        discontinuous|=prev.Display==e.Display && prev.Control[bg]==e.Control[bg] &&
                            old.Type==source.Type && DiscontinuousWindowStep(old.X,old.Y,source.X,source.Y,
                                old.StepYX,old.StepYY);
                    }
                }
            }
            bool supported=true, color=false;
            if (e.Layers&16u)
            {
                supported=artworkSprites.Line==line && artworkSprites.Control==engine.DispCnt;
                for (u32 n=0;supported && n<artworkSprites.Count;++n)
                {
                    const auto& obj=artworkSprites.Objects[n];
                    if (live)
                    {
                        color=true;
                        supported=(obj.Flags&0xff00002cu)==0x10000000u && obj.Format<2;
                    }
                    else if (obj.Flags&8u)
                    {
                        supported=(e.Display&0x8000u)!=0 && !(obj.Flags&4u);
                        affineWindow|=(obj.Flags&32u)!=0;
                    }
                    else if (!(e.Display&0x6000u) && ReconstructAffineCoverage &&
                             !ArtworkConfig.NativeRGB && (obj.Flags&0xff00002cu)==0x10000000u &&
                             obj.Format<2 && CanFilterOBJWindow(e.Display,e.Layers&15u,e.WinRegs,e.Blend))
                    {
                        windowHUD=true;
                        supported=std::all_of(artworkSprites.Objects.begin(),
                            artworkSprites.Objects.begin()+artworkSprites.Count,[&](const auto& mask) {
                                return !(mask.Flags&8u) || SeparateWindowSpans(obj.Left,obj.Right,mask.Left,mask.Right);
                            });
                    }
                    else
                    {
                        color=true;
                        supported=IsAffineArtwork(obj);
                    }
                }
            }
            // A window alone never promotes an ordinary text-only LCD.
            orderedStack=supported && !discontinuous && (tiled || (e.Layers&16u)) &&
                (live ? SupportsLiveAffineStack(e.Layers&15u,tiled,text,color,e.Blend) :
                        SupportsWindowedAffineStack(e.Layers&15u,tiled,text,
                            e.Display&0x6000u,e.Display&0x8000u,color));
            orderedTile=orderedStack && tiled;
        }
        const bool opaqueMovie = movieLine && e.MovieControl && !Wide && !SourceDiagnostic &&
            e.Output == ComposeLayers && ((!i && e.Mode == 2 && directMovie) ||
            (e.Mode == 1 && OpaqueBitmapMovie(e, line, i ? GPU.VRAMFlat_BBG : GPU.VRAMFlat_ABG,
                 i ? sizeof(Batch->SubBG) : sizeof(Batch->MainBG)) &&
             !CaptureBackedArtwork(engine, e, artworkSprites)));
        if (Movies) OpaqueMovieRows[i ^ row.MainLCD].set(line, opaqueMovie);
        const bool graphicsArtwork=ReconstructAffineArtwork && y==line && e.Mode==1 && e.Output==ComposeLayers &&
            (orderedStack || ((i || !(e.Display&8u) || empty3D || liveAffine) &&
                (!(e.Display&0x8000u) || (!SourceDiagnostic && !MaskedEdgesRequested)) &&
                ArtworkWindowsAreInert(e,artworkSprites,line,engine.DispCnt)));
        if (graphicsArtwork && fragment==VulkanLayerFragmentation::Route::Reconstruct && BitmapStackRequested &&
            artworkSprites.HasBitmapStack && artworkSprites.Line==line && artworkSprites.Control==engine.DispCnt &&
            (e.Layers&16u) && (e.Blend&0xc0u)==0x40u && (e.Blend&0x3f00u)!=0u &&
            !CaptureBackedArtwork(engine,e,artworkSprites))
        {
            bool textOnly=true;
            for (u32 bg=0;bg<4;++bg)
                if ((e.Layers&(1u<<bg)) && (e.BG[bg].Type>Text8 || (e.Control[bg]&64u))) textOnly=false;
            if (textOnly)
            {
                e.StackOptions|=HybridBitmapStack;
                if (PresentationSupersample) e.StackOptions|=AffineArtworkSupersample;
                if (!ArtworkConfig.NativeRGB) LatchSpriteArtwork(i,line);
                BitmapStackRows[i^row.MainLCD].set(line);
                ArtworkRows[i^row.MainLCD].set(line);
            }
        }
        if (graphicsArtwork && (i || !capture))
        {
            const u32 screen=i^row.MainLCD;
            const auto& sprites=Prefetch[i];
            const bool ordinary=opaqueMovie || !CaptureBackedArtwork(engine,e,sprites);
            if (!orderedStack && (e.Display&0x8000u)) SpriteFootprints[screen].InertWindow=true;
            // A covered row is still eligible. A subtitle or late layer
            // change on another row must keep its own reconstruction.
            if (ordinary) ArtworkRows[screen].set(line);
            if (ordinary && !opaqueMovie && fragment==VulkanLayerFragmentation::Route::Reconstruct)
            {
                const auto end=sprites.Objects.begin()+sprites.Count;
                const bool ordinaryObjects=orderedTile || !(e.Layers&16u) ||
                    (sprites.Line==line && sprites.Control==engine.DispCnt &&
                        std::all_of(sprites.Objects.begin(),end,
                            [](const ScanoutOBJ& sprite) { return (sprite.Flags&0xff00000cu)==0x10000000u; }));
                const auto backgrounds=LatchBackgroundArtwork(i,line,ordinaryObjects);
                const bool hasBackgroundArtwork=backgrounds.EligibleLayers!=0;
                RecordSpriteFootprint(i,line);
                if (hasBackgroundArtwork) ReconstructedArtworkScreens|=1u<<screen;
                const bool hasAffineSprite=(e.Layers&16u) &&
                    (std::any_of(sprites.Objects.begin(),end,IsAffineArtwork) ||
                     (affineStack && sprites.Count && !(e.StackOptions&HybridBitmapStack)));
                auto& spriteFootprint=SpriteFootprints[screen];
                const bool markerFilter=PatchFilterEligible();
                int marker=-1;
                if (markerFilter && ReconstructAffineCoverage && !PresentationSupersample && !MaskedEdgesRequested &&
                    !SourceDiagnostic && !(e.Blend&63u) && (e.Layers&16u) &&
                    spriteFootprint.ProvenRows.test(line) && sprites.Marker.Index>=0 && !ArtworkConfig.NativeRGB)
                {
                    if (!line) spriteFootprint.Marker=sprites.Marker;
                    if (spriteFootprint.Marker==sprites.Marker)
                    {
                        spriteFootprint.MarkerRows.set(line);
                        if (int(line)>=sprites.Marker.Y && int(line)<sprites.Marker.Y+sprites.Marker.Height)
                            marker=sprites.Marker.Index;
                    }
                }
                // A tiled BG can use the affine hardware just to scroll at 1:1.
                // Like GL, test the latched transform and origin, not the BG type
                // alone. An identity row can still accompany transformed artwork
                // elsewhere on the same LCD. Keep bitmap reconstruction separate.
                // A cached foreground tilemap is not proof that source
                // reconstruction improves the *whole* LCD. Without geometry
                // to preserve, let Hybrid filter the completed scene instead
                // of presenting uncached layers at nearest-neighbor quality.
                if (orderedStack || ((e.Layers&16u) &&
                    (sprites.Count || sprites.Line!=line || sprites.Control!=engine.DispCnt)))
                    ArtworkNeedsGeometryScreens|=1u<<screen;
                u32 missingTextPriority=4;
                for (u32 bg=0;bg<4;++bg)
                {
                    if (!(e.Layers&(1u<<bg))) continue;
                    const auto& source=e.BG[bg];
                    const bool eligible=(backgrounds.EligibleLayers&(1u<<bg))!=0;
                    if (source.Type<=Text8 && !eligible)
                        missingTextPriority=std::min(missingTextPriority,e.Control[bg]&3u);
                    if (source.Type<Raster3D && !eligible)
                        ArtworkNeedsGeometryScreens|=1u<<screen;
                    if (source.Type==Affine || source.Type==ExtendedTile)
                    {
                        ArtworkNeedsGeometryScreens|=1u<<screen;
                        if (eligible &&
                            !IsIdentityAffineScanline(source.DX,source.StepYX,source.DY,source.StepYY,
                                                     source.X,source.Y,(e.Control[bg]&64u)!=0))
                            RequiredArtworkScreens|=1u<<screen;
                    }
                    else if (source.Type>=IndexedBitmap && source.Type<Raster3D && eligible)
                    {
                        // A 1:1 bitmap behind partially reconstructed text must
                        // not force native glyph edges when the same picture
                        // can also be displayed by ordinary bitmap sprites.
                        // Text layers precede bitmap layers in BG index order.
                        if (source.Type==DirectBitmap && missingTextPriority<=(e.Control[bg]&3u) &&
                            IsIdentityAffineScanline(source.DX,source.StepYX,source.DY,source.StepYY,
                                                     source.X,source.Y,(e.Control[bg]&64u)!=0))
                            continue;
                        RequiredArtworkScreens|=1u<<screen;
                    }
                }
                // Membership is local to the sample. Never change treatment
                // halfway down a mask because a second mask entered the row.
                if (orderedStack && ReconstructAffineCoverage && e.OBJCount &&
                    CanFilterOBJWindow(e.Display,e.Layers&15u,e.WinRegs,e.Blend))
                    e.WinMask|=VulkanScanoutLayout::FilterOBJWindow;
                if (orderedStack && affineWindow)
                {
                    RequiredArtworkScreens|=1u<<screen;
                    ReconstructedArtworkScreens|=1u<<screen;
                }
                if (hasAffineSprite) RequiredArtworkScreens|=1u<<screen;
                const bool useBackgroundMask=hasBackgroundArtwork && ArtworkConfig.Mask && !ArtworkConfig.Premultiplied;
                const u32 mode=(e.Blend>>6u)&3u;
                const bool neutral=NeutralLayerEffect(e);
                const bool plainScene=(useBackgroundMask || MaskedEdgesRequested) && neutral && ordinaryObjects;
                // Soften a non-blending text overlay over an independently
                // blended scene, without altering the DS effect's operands.
                // A cached affine sprite can lie under the sign on one part
                // of the row and not another. Only reject cases where its
                // material or mosaic cannot use the ordered coverage path.
                const bool textWithSprites=!hasAffineSprite ||
                    (ReconstructAffineCoverage && !(e.Blend&0x1010u));
                // Brightness on the map/backdrop doesn't have to freeze the
                // coverage of separately drawn, effect-neutral menu text.
                const bool independentBrightness=mode>=2u && !neutral && !sprites.AffineArtwork.Transformed &&
                    !(e.StackOptions&HybridBitmapStack) && !PresentationSupersample;
                if (useBackgroundMask && (mode==1u || independentBrightness) && ordinaryObjects && textWithSprites)
                {
                    u32 front=16, next=16;
                    for (u32 bg=0;bg<4;++bg)
                    {
                        if (!(backgrounds.EligibleLayers&(1u<<bg)) || (e.Blend&(0x101u<<bg)) ||
                            e.BG[bg].Type>Text8 || (e.BG[bg].Artwork&OpaqueBackgroundUnderlay)) continue;
                        const u32 key=((e.Control[bg]&3u)<<2)|bg;
                        if (key<front) { next=front; front=key; }
                        else next=std::min(next,key);
                    }
                    if (front<16) e.StackOptions|=FractionalTextBackground;
                    // The sign resolves over a completed scene. Its button
                    // can itself have partial coverage over the darkened map.
                    // Never substitute a fractional operand into alpha blending.
                    if (independentBrightness && next<16)
                        e.StackOptions|=1u<<(FractionalBackgroundShift+(next&3u));
                }
                // A semitransparent OBJ behind the front tile plane can still
                // blend with another BG when brightness is zero. Resolve the
                // complete scene on each side of the edge, so the uncovered
                // side includes that blend instead of the raw second colour.
                // Keep that same edge on rows outside the shadow, including
                // the identity pose before a rotation begins.
                if (useBackgroundMask && neutral && !e.OBJMosaic && (e.Layers&16u) &&
                    sprites.AffineArtwork.Left<sprites.AffineArtwork.Right &&
                    !PresentationSupersample && ReconstructAffineCoverage &&
                    sprites.Line==line && sprites.Control==engine.DispCnt)
                {
                    u32 front=16;
                    for (u32 bg=0;bg<4;++bg)
                        if ((e.Layers&(1u<<bg)) && e.BG[bg].Type!=NoBG)
                            front=std::min(front,((e.Control[bg]&3u)<<2)|bg);
                    const u32 layer=front&3u;
                    if (front<16 && (backgrounds.EligibleLayers&(1u<<layer)) &&
                        !(e.StackOptions&(1u<<(FractionalBackgroundShift+layer))) &&
                        e.BG[layer].Type<=Text8 && !(e.BG[layer].Artwork&OpaqueBackgroundUnderlay) &&
                        std::all_of(sprites.Objects.begin(),end,[&](const ScanoutOBJ& sprite) {
                            const u32 material=sprite.Flags&0xff00000cu;
                            return (sprite.Flags&3u)>(front>>2) &&
                                (material==0x10000000u || material==0x80000000u);
                        }))
                        e.StackOptions|=FractionalTextBackground;
                }
                // With no first target the tile layer never initiates a blend.
                // A mode-1 sprite can still force EVA/EVB. Keep the ordered
                // sprite path and admit the tile mask only when every possible
                // underlying BG/backdrop has the same second-target membership.
                // The tile cache holds straight RGB and independent coverage
                // even when sprite artwork uses premultiplied NNEDI3.
                const u32 backgroundTargets = (e.Layers & 15u) | 32u;
                const u32 selectedTargets = (e.Blend >> 8u) & backgroundTargets;
                const bool independentTiles = hasBackgroundArtwork && ArtworkConfig.Mask &&
                    mode == 1u && !(e.Blend & 63u) &&
                    (ordinaryObjects || (sprites.Line == line && sprites.Control == engine.DispCnt &&
                        (!selectedTargets || selectedTargets == backgroundTargets) &&
                        std::all_of(sprites.Objects.begin(), end, [](const ScanoutOBJ& sprite) {
                            const u32 material = sprite.Flags & 0xff00000cu;
                            return material == 0x10000000u || material == 0x80000000u;
                        })));
                if ((useBackgroundMask && (plainScene || orderedTile)) || independentTiles)
                {
                    // A transparent upper BG may expose a lower affine layer.
                    // Record both candidates and choose the visible owner per sample.
                    // Keep full coverage on a proven opaque page, including
                    // the non-repeating boundaries at the screen edges.
                    for (u32 bg=2;bg<4;++bg)
                    {
                        const auto& source = e.BG[bg];
                        if (independentTiles && source.Type != Affine && source.Type != ExtendedTile) continue;
                        if ((i || bg!=opaqueMain) && source.Type>Text8 && source.Artwork!=VulkanBitmapSources::NoSource)
                            e.StackOptions|=1u<<(FractionalBackgroundShift+bg);
                    }
                    // Plain foreground text BGs over an affine/underlay plane
                    // need fractional coverage in CachedArtwork too so letters
                    // stay enhanced when affine geometry crosses behind them.
                    if (useBackgroundMask && plainScene && !PresentationSupersample &&
                        !(e.StackOptions & FractionalTextBackground))
                    {
                        u32 front=16, next=16;
                        for (u32 bg=0;bg<4;++bg)
                        {
                            if (!(backgrounds.EligibleLayers&(1u<<bg)) ||
                                e.BG[bg].Type>Text8 || e.BG[bg].Artwork==VulkanBitmapSources::NoSource ||
                                (e.BG[bg].Artwork&OpaqueBackgroundUnderlay)) continue;
                            const u32 key=((e.Control[bg]&3u)<<2)|bg;
                            if (key<front) { next=front; front=key; }
                            else next=std::min(next,key);
                        }
                        if (front<16 && !(e.StackOptions&(1u<<(FractionalBackgroundShift+(front&3u)))))
                        {
                            e.StackOptions|=FractionalTextBackground;
                            if (next<16)
                                e.StackOptions|=1u<<(FractionalBackgroundShift+(next&3u));
                        }
                    }
                }
                // Only the backmost tile layer targets the backdrop. Every
                // ordinary OBJ sits above it and is outside the blend. Use
                // the ordered sprite compositor so higher BGs still occlude
                // it and partial edges expose the completed lower scene.
                const bool includeOrdinary=(backgrounds.BlendedBackdrop || (orderedStack && windowHUD)) &&
                    (e.Layers&16u) && sprites.Count && !ArtworkConfig.NativeRGB;
                if (hasAffineSprite || marker>=0 || includeOrdinary)
                {
                    ReconstructedArtworkScreens|=1u<<screen;
                    if (ReconstructAffineCoverage && std::none_of(sprites.Objects.begin(),sprites.Objects.begin()+sprites.Count,
                        [](const ScanoutOBJ& sprite) { return (sprite.Flags&4u)!=0; }))
                        e.StackOptions|=AffineArtworkCoverage;
                    if (PresentationSupersample && !(e.Blend&0xc0u) &&
                        std::all_of(sprites.Objects.begin(),sprites.Objects.begin()+sprites.Count,
                            [](const ScanoutOBJ& sprite) { return (sprite.Flags&0xff00000cu)==0x10000000u; }))
                        e.StackOptions|=AffineArtworkSupersample;
                    LatchSpriteArtwork(i,line,marker,includeOrdinary,affineStack);
                    if (hasAffineSprite && spriteFootprint.ProvenRows.test(line))
                    {
                        // A padded icon can overlap a panel even when all its
                        // visible texels are clear of it. After latching, use
                        // the decoded extent for independent tile blends.
                        for (u32 n=0;n<e.OBJCount;++n)
                        {
                            const auto& sprite=Batch->Objects[e.OBJBase+n];
                            if (!(sprite.Flags&32u) || sprite.Left>=256) continue;
                            const auto* occupied=spriteFootprint.TileBlend && ArtworkCache && !sprite.ArtworkRegion ?
                                ArtworkCache->OccupiedBounds(sprite.Artwork) : nullptr;
                            // At unit scale a source texel covers exactly one LCD cell.
                            // The outer collar supplies its immediate contour neighbours.
                            if (occupied && sprite.DX==256 && sprite.StepYY==256 && !sprite.DY &&
                                !sprite.StepYX && !((sprite.X|sprite.Y)&255))
                            {
                                const int y=sprite.Y>>8, x=sprite.Left-(sprite.X>>8);
                                if (y>=occupied->Top && y<occupied->Bottom)
                                    spriteFootprint.Aligned.Include(sprites.Indices[n],x+occupied->Left,x+occupied->Right,line);
                            }
                            else spriteFootprint.Unaligned=true;
                            const auto [first,last]=AffineArtworkSpan(sprite,occupied);
                            spriteFootprint.Bounds.Include(sprites.Indices[n],first,last,line);
                        }
                    }
                }
                // Sample each reconstructed tile independently. The shader
                // decides order after window clipping, including OBJ and effects.
                if (useBackgroundMask && ReconstructTextArtwork && !PresentationSupersample &&
                    !MaskedEdgesRequested && !SourceDiagnostic && !e.OBJMosaic &&
                    !(e.StackOptions&HybridBitmapStack) && (i || !GPU.CaptureEnable))
                {
                    u32 tiles=0,affine=0;
                    for (u32 bg=0;bg<4;++bg)
                    {
                        const auto& source=e.BG[bg];
                        if (!(e.Layers&(1u<<bg)) || source.Type==NoBG) continue;
                        if (source.Type==Affine || source.Type==ExtendedTile) ++affine;
                        if ((backgrounds.EligibleLayers&(1u<<bg)) &&
                            (source.Type<=Text8 || source.Type==Affine || source.Type==ExtendedTile) &&
                            !(source.Artwork&OpaqueBackgroundUnderlay) && (i || bg!=opaqueMain))
                            tiles|=1u<<bg;
                    }
                    // Paired affine planes may have correlated edge footprints.
                    // Preserve their shared-edge rule until ownership is known.
                    if (affine<=1 && (tiles&(tiles-1u))!=0u)
                    {
                        e.StackOptions&=~FractionalTextBackground;
                        e.StackOptions|=OrderedCoverage|(tiles<<FractionalBackgroundShift);
                    }
                }
                // The late filter reads neighbours across rows. A clipped
                // row breaks that contract even if its artwork was enhanced.
                if (MaskedEdgesRequested && (!orderedStack ||
                    ArtworkWindowsAreInert(e,sprites,line,engine.DispCnt)))
                {
                    // Publish the unsmoothed scene even on rows without a mask.
                    // They can still provide the other side of a directional edge.
                    e.StackOptions|=MaskedEdgeArtwork;
                    MaskedEdgeRows[screen].set(line);
                    if (plainScene && !(e.StackOptions&AffineArtworkSupersample) &&
                        (e.Layers&16u) && std::any_of(sprites.Objects.begin(),end,
                        [](const ScanoutOBJ& sprite) { return sprite.Left<256 && !(sprite.Flags&32u); }))
                    {
                        e.StackOptions|=MaskedEdgeSprite;
                        MaskedEdgeCandidates|=1u<<screen;
                    }
                    if ((e.Blend&0xc0u)==0x40u && !(e.StackOptions&(AffineArtworkSupersample|FractionalTextBackground)) &&
                        (!(e.Layers&16u) || !sprites.Count ||
                            (ReconstructAffineCoverage && sprites.Line==line && sprites.Control==engine.DispCnt && !e.OBJMosaic)))
                    {
                        for (const auto& bg:e.BG)
                            if (bg.Type<=Text8 && bg.Artwork!=VulkanBitmapSources::NoSource)
                            {
                                e.StackOptions|=MaskedEdgeBackground;
                                MaskedBackgroundCandidates|=1u<<screen;
                                break;
                            }
                    }
                }
            }
        }
        const bool bitmap2=(e.Layers&4u) && e.BG[2].Type==DirectBitmap;
        const bool bitmap3=(e.Layers&8u) && e.BG[3].Type==DirectBitmap;
        const bool stableCapture=!ArtworkConfig.Premultiplied && (!GPU.CaptureEnable ||
            (ActiveCaptureBank==layout.Bank && (GPU.VRAMMap_LCDC&(1u<<layout.Bank))));
        if (RetainBitmapLCD && fragment==VulkanLayerFragmentation::Route::Reconstruct &&
            e.Mode==1 && e.Output==ComposeLayers && bitmap2!=bitmap3)
        {
            const u32 bg=bitmap2 ? 2 : 3;
            const auto& source=e.BG[bg];
            // The scaled compositor owns these pixels only when every texel of
            // the corresponding LCD half comes from the retained capture row.
            using namespace CapturePresentation;
            const bool plain=!(e.Display&0xe000u);
            const bool mosaic=MosaicActive(e.Control[bg]&64u,engine.BGMosaicSize[0],engine.BGMosaicSize[1]);
            const bool eligible=!mosaic && plain;
            const bool aligned=IdentityMatrix(source.DX,source.StepYX,source.DY,source.StepYY) &&
                !((source.X|source.Y)&255);
            const bool ui=e.Layers!=(1u<<bg);
            const bool stable=stableCapture && y==line && !mosaic;
            const bool mixed=stable && plain && MayBlendCaptureLayers(e,&Prefetch[i]);
            const auto product=Select(ui,mixed ? Effect::Blend : Effect::None,Effect::None,
                !plain,stable && aligned && !LayerPresentationFailed);
            const bool probe=product==Product::Endpoints && CanProbeCapture(e,bg,Prefetch[i],line,engine);
            const bool overlay=stable && product==Product::BackgroundWithUI &&
                HasOrdinaryCaptureForeground(e,bg,Prefetch[i],line,engine.DispCnt);
            if ((eligible || probe) && aligned)
            {
                const s32 width=source.Size&65535u;
                const u32 addressMask=i ? 0x1ffff : 0x7ffff;
                const u32 sourceRow=source.Map+((source.Y>>8)*width)*sizeof(u16);
                const bool saved=(source.Tile&SavedBitmapRow)!=0;
                u32 mask=saved ? 3u : 0u;
                for (u32 half=0;!saved && half<2 && source.Y>=0 && (source.Y>>8)<s32(source.Size>>16);++half)
                {
                    const s32 x=(source.X>>8)+s32(128*half);
                    if (x<0 || x+128>width) continue;
                    const u32 start=sourceRow+u32(x)*sizeof(u16);
                    bool retained=true;
                    for (u32 block=start/256;block<=(start+255)/256;++block)
                    {
                        const u32 offset=(block*256)&addressMask;
                        const u32 mapping=e.BGMap[offset>>14];
                        if (!mapping || mapping>8u || (mapping&(mapping-1)) ||
                            !EnhancedChunks[__builtin_ctz(mapping)][(offset%BankBytes)/256])
                        { retained=false; break; }
                    }
                    if (retained) mask|=1u<<half;
                }
                const u32 screen=i^row.MainLCD;
                if (probe && mask)
                {
                    e.StackOptions|=CaptureEndpoints|(bg<<CapturedBitmapLayerShift)|(mask<<CapturedBitmapHalvesShift);
                    CaptureEndpointRows[screen].Set(y,mask);
                }
                else if (e.Layers==(1u<<bg)) RetainedLCDRows[screen].Set(line,mask);
                else if (overlay)
                {
                    // The retained BG remains behind every ordinary operand.
                    // Reconstruct a coherent UI plane, then publish only its retained halves.
                    e.StackOptions|=CapturedBitmapOverlay|(bg<<CapturedBitmapLayerShift)|(mask<<CapturedBitmapHalvesShift);
                    CaptureOverlayModes[i]|=1u;
                    CaptureOverlayRows[i][screen].Set(y,mask);
                }
            }
            else if (eligible && (!ui || overlay))
            {
                // Neither subpixel phase nor rotation by itself invalidates
                // retained capture. Keep the enhanced scene only if every
                // in-bounds texel in its footprint has the retained product.
                const BitmapRowSampling sampling {DirectBitmap,source.Size&65535u,source.Size>>16u,source.Map,
                    source.X,source.Y,source.DX,source.StepYX,source.DY,source.StepYY,false};
                bool samplesCapture=false;
                const bool missing=AffineBitmapTouchesPage(sampling,Scale,i ? 0x1ffffu : 0x7ffffu,
                    (e.Control[bg]&8192u)!=0,[&](u32 chunk) {
                        samplesCapture=true;
                        const u32 offset=chunk*256u, bank=e.BGMap[offset>>14];
                        return !bank || bank>8u || (bank&(bank-1u)) ||
                            !EnhancedChunks[__builtin_ctz(bank)][(offset%BankBytes)/256u];
                    },256,8);
                const u32 mask=!missing && samplesCapture ? 3u : 0u;
                const u32 screen=i^row.MainLCD;
                if (e.Layers==(1u<<bg)) RetainedLCDRows[screen].Set(line,mask);
                else
                {
                    e.StackOptions|=CapturedBitmapOverlay|(bg<<CapturedBitmapLayerShift)|(mask<<CapturedBitmapHalvesShift);
                    CaptureOverlayModes[i]|=1u;
                    CaptureOverlayRows[i][screen].Set(y,mask);
                }
            }
        }
        if (RetainBitmapLCD && fragment==VulkanLayerFragmentation::Route::Reconstruct &&
            e.Mode==1 && e.Output==ComposeLayers && (e.Layers&16u) &&
            !(e.Display&0xe000u) && Prefetch[i].Line==y &&
            Prefetch[i].Control==engine.DispCnt &&
            (!e.OBJCount || std::equal(e.OBJMap,e.OBJMap+(i ? 8 : 16),CaptureOBJMaps[i].begin())))
        {
            // Ordinary tiled and indexed layers share the independent UI
            // plane. A second direct-color capture source needs its own proof.
            // An enabled direct bitmap with no BG memory reads transparent
            // texels. It cannot obscure the retained OBJ or supply a second
            // capture. Check the latched mapping on every row, including any
            // redirected or saved copy, without changing the guest layer mask.
            const bool emptyBitmap=i && ((e.Layers==20u && bitmap2) || (e.Layers==24u && bitmap3)) &&
                !(e.BG[bitmap2 ? 2 : 3].Tile&SavedBitmapRow) &&
                std::none_of(e.BGMap,e.BGMap+8,[](u32 mapping) { return mapping!=0; });
            bool retained=true;
            for (u32 bg=0;!emptyBitmap && bg<4;++bg)
                if ((e.Layers&(1u<<bg)) && !IsOrdinaryCaptureCompanion(e,bg))
                    retained=false;
            const u32 addressMask=i ? 0x1ffffu : 0x3ffffu;
            bool any=false;
            for (u32 obj=0;obj<e.OBJCount && retained;++obj)
            {
                const auto& sprite=Prefetch[i].Objects[obj];
                if (sprite.Left>=256) continue;
                any=true;
                if (sprite.Format!=2 || (sprite.Flags&0xff00000cu)!=0xd0000000u)
                {
                    retained=false;
                    break;
                }
                const u32 width=sprite.Size&65535u, height=sprite.Size>>16;
                for (u32 sy=0;sy<height && retained;++sy)
                {
                    const u32 start=OBJSourceAddress(sprite.Format,sprite.Base,sprite.Stride,0u,sy);
                    for (u32 chunk=start/256;chunk<=(start+2*width-1)/256;++chunk)
                    {
                        const u32 offset=(chunk*256)&addressMask;
                        const u32 mapping=e.OBJMap[offset>>14];
                        if (!mapping || mapping>8u || (mapping&(mapping-1)) ||
                            !EnhancedChunks[__builtin_ctz(mapping)][(offset%BankBytes)/256])
                        {
                            retained=false;
                            break;
                        }
                    }
                }
            }
            // A non-bitmap object can disqualify an otherwise exact capture
            // reader. Retry only for an isolated, fully resident scene row.
            bool identity=false;
            if (!retained && i && any && y==line && (e.Layers==16u || emptyBitmap))
            {
                const u32 mapping=e.OBJMap[y/32];
                if (mapping && mapping<=8 && !(mapping&(mapping-1)))
                {
                    const u32 bank=__builtin_ctz(mapping);
                    if (WholeSceneCaptureRows[bank][y] && EnhancedChunks[bank][2*y] && EnhancedChunks[bank][2*y+1])
                        identity=IsIdentityBitmapRow(Prefetch[i],y,true);
                }
            }
            if (retained || identity)
            {
                const u32 screen=i^row.MainLCD;
                if (e.Layers==16u || emptyBitmap)
                {
                    if (any) RetainedLCDRows[screen].Set(line,3u);
                    // The object list is transient and can be recycled by Flush.
                    if (i && any && y==line && (HybridLCDCaptures[0] || HybridLCDCaptures[1] || CaptureDisplayBanks[screen]))
                        IdentityOBJRows.set(line,identity || IsIdentityBitmapRow(Prefetch[i],line));
                }
                else if (stableCapture && y==line && !MayBlendCaptureLayers(e,&Prefetch[i]))
                {
                    e.StackOptions|=CapturedBitmapOverlay|CapturedOBJOverlay|((any?3u:0u)<<CapturedBitmapHalvesShift);
                    CaptureOverlayModes[i]|=2u;
                    CaptureOverlayRows[i][screen].Set(y,any ? 3u : 0u);
                }
            }
        }
        // A VRAM LCD may scan out the old bank while source A builds
        // its replacement behind it. Keep the two products independent.
        if (!i && RetainBitmapLCD && !Native3DForLCD && !LayerPresentationFailed &&
            capture && vramDisplay && layout.Bank==bank && line==y && !row.Scroll &&
            row.RasterEnabled && e.Output==ComposeLayers && (e.Layers&1u) && e.BG[0].Type==Raster3D &&
            (DisplayCaptureLayout::IsFullSceneA(control) ||
             (bankB && sources.Mixed() && !sources.Direct3D && !layout.Start && layout.Size==3 &&
              bChunk==2*y && row.EnhancedAux==7u)))
        {
            // A tiled foreground above BG0 can be isolated even when the
            // raster itself is translucent. Only the native centre is stored.
            bool tiles=(e.Layers&14u) && (!(e.Blend&e.Layers&0x1eu) || NeutralLayerEffect(e)) &&
                HasOrdinaryCaptureForeground(e,0,Prefetch[i],line,engine.DispCnt);
            for (u32 bg=1;tiles && bg<4;++bg)
                if ((e.Layers&(1u<<bg)) && e.BG[bg].Type>Text8) tiles=false;
            // Expanded view composites its margins separately. The hidden
            // capture still supplies the same 256x192 centre to both LCD
            // readers, including ordinary OBJ and mixed foregrounds.
            const bool mixed=DisplayCaptureLayout::IsFullSceneA(control) && (((e.Blend&0x1c0u)==0x140u && (e.Blend&e.Layers&0x1eu)) ||
                (e.Layers==17u && engine.OBJEnable && !(e.Display&0xe000u) &&
                 !(e.Blend&e.Layers) && !MayBlendCaptureLayers(e,&Prefetch[i])));
            if (tiles || (mixed && CanProbeCapture(e,0,Prefetch[i],line,engine)))
            {
                // Opaque OBJ above BG0 can use the same independent foreground
                // as tiles. The mixed probes alone require opaque 3D samples,
                // leaving sprites pixelated over clear areas of the raster.
                // CanProbeCapture already ruled out active mosaic and resampling.
                const auto& sprites=Prefetch[i];
                const bool spritePlane=e.Layers==17u && !(e.Blend&e.Layers) &&
                    std::all_of(sprites.Objects.begin(),sprites.Objects.begin()+sprites.Count,[&](const ScanoutOBJ& obj) {
                        return obj.Left>=256 || ((obj.Flags&0xff000008u)==0x10000000u &&
                            CapturePresentation::AboveBitmap(4u,obj.Flags&3u,0u,e.Control[0]&3u));
                    });
                e.StackOptions|=CaptureEndpoints|((tiles || spritePlane) ? CaptureTileForeground : 0u);
                CaptureDisplayRows.set(y);
            }
        }

        const bool cleanLegacy=HybridRequested && HybridSettings.CleanLegacy;
        const bool foreground=NativeStackForegroundRequested && !GPU.CaptureEnable;
        const bool liveCapture=RetainBitmapLCD && capture && e.Layers==17u && engine.OBJEnable;
        if (!i && y==line && e.Output==ComposeLayers && e.Mode==1 && (cleanLegacy || foreground || liveCapture))
        {
            HybridCleanLegacyEligibilityInputs inputs {};
            inputs.ScalePathAvailable=inputs.ConservativeHybridMode=inputs.CandidateEnabled=inputs.MainEngine=true;
            inputs.DispCnt=e.Display;
            inputs.LayerEnable=e.Layers;
            inputs.HasRenderedPolygons=row.RasterEnabled && GPU.GPU3D.RenderNumPolygons!=0;
            inputs.BlendCnt=engine.BlendCnt;
            inputs.EVA=engine.EVA;
            inputs.EVB=engine.EVB;
            const auto& sprites=Prefetch[0];
            const bool spritesMatch=!engine.OBJEnable || !(e.Layers&16) ||
                (sprites.Line==y && sprites.Control==engine.DispCnt &&
                 std::equal(PrefetchedMainOBJMap.begin(),PrefetchedMainOBJMap.end(),GPU.VRAMMap_AOBJ));
            const bool visible3D=inputs.HasRenderedPolygons && (e.Display&8u) && (e.Layers&1u);
            if (TraceRotation() && line==96)
                Platform::Log(Platform::LogLevel::Info,
                    "Vulkan Hybrid menu frame=%u lcd=%u layers=%x spriteMatch=%d visible3D=%d capture=%d "
                    "fragment=%u cleanEligible=%d filterOK=%d cache=%d coverage=%d masked=%d supersample=%d\n",
                    RotationTraceFrame,unsigned(row.MainLCD),unsigned(e.Layers),spritesMatch,visible3D,
                    bool(GPU.CaptureEnable),unsigned(fragment),cleanLegacy && CanUseHybridCleanLegacyCandidate(inputs),
                    PatchFilterEligible(),bool(ArtworkCache),ReconstructAffineCoverage,MaskedEdgesRequested,PresentationSupersample);
            if (!spritesMatch || !visible3D || CaptureBackedArtwork(engine,e,sprites)) continue;
            if (liveCapture && !(e.Display&0xe000u) && fragment==VulkanLayerFragmentation::Route::Reconstruct && !MayBlendCaptureLayers(e,&sprites))
            {
                LiveCaptureOverlayRows.set(line);
                if (ReconstructAffineCoverage && ForegroundProducts && ArtworkCache && !SourceDiagnostic &&
                    !PresentationSupersample && !LiveArtworkBlocked)
                {
                    const auto first=sprites.Objects.begin(), end=first+sprites.Count;
                    const auto affine=std::find_if(first,end,IsAffineArtwork);
                    if (affine!=end)
                    {
                        if (CanSeparateLiveArtwork(e,sprites))
                        {
                            LatchSpriteArtwork(0,line);
                            const auto* objects=&Batch->Objects[e.OBJBase];
                            if (std::all_of(objects,objects+e.OBJCount,[](const ScanoutOBJ& obj) {
                                return !IsAffineArtwork(obj) || obj.Artwork!=VulkanOBJSources::NoSource;
                            })) e.StackOptions|=LiveAffineOBJ;
                        }
                        // A late overlap or cache miss vetoes the whole frame.
                        // Never split one transformed sprite between two filters.
                        LiveArtworkBlocked=!(e.StackOptions&LiveAffineOBJ);
                    }
                }
            }
            if (cleanLegacy && fragment==VulkanLayerFragmentation::Route::Reconstruct && CanUseHybridCleanLegacyCandidate(inputs))
            {
                e.StackOptions|=CleanLegacyCandidate;
                CleanLegacyRows[row.MainLCD].set(line);
                if (ReconstructAffineCoverage && !PresentationSupersample && !MaskedEdgesRequested &&
                    !SourceDiagnostic && !GPU.CaptureEnable && ArtworkCache &&
                    PatchFilterEligible())
                    RecordForegroundPane(line);
            }
            if (foreground)
            {
                const bool specialOBJ=(e.Layers&16u) && std::any_of(sprites.Objects.begin(),sprites.Objects.begin()+sprites.Count,
                    [](const ScanoutOBJ& sprite) { return (sprite.Flags&0x80000008u)==0x80000000u; });
                if (AllowsNativeForegroundOverlayBlend(engine.BlendCnt,specialOBJ))
                {
                    e.StackOptions|=NativeForegroundCandidate;
                    NativeStackForegroundRows=true;
                }
            }
        }
    }

    if (capture) {
        ForegroundPanes[row.MainLCD].Capture=true;
        row.CaptureControl=control;
        row.CaptureWidth=layout.Width();
        const u32 address=layout.RowAddress(y);
        row.CaptureOffset=CaptureBase+(layout.Bank*BankBytes+address)/4;
        for (u32 x=0; x<row.CaptureWidth*2; x+=256) {
            const u32 chunk=(address+x)/256;
            DirtyChunks[layout.Bank].set(chunk);
            BatchWrites[layout.Bank].set(chunk);
        }
        // Each row is 256 or 512 bytes and cannot cross a 32 KiB block.
        // Keep the exact modified ranges in DirtyChunks. Only an overlapping
        // guest access needs to wait for these rows before VBlank.
        if (TrackCaptureWrites[layout.Bank])
            PendingCaptureBlocks |= 1u << (4 * layout.Bank + address / DisplayCaptureLayout::BlockBytes);
    }
}

// Reconstruct a whole engine's ordinary sprites only for a complete artwork
// frame. A split batch may no longer own the VRAM from earlier lines.
// The plane uses the original LCD grid. Affine supersampling compares each
// tap against that same plane, and expanded view adds its margins later.
u32 VulkanScanoutRenderer::PrepareOrdinarySprites(u32& dirty)
{
    if (!ObjectCount || First!=0 || Last!=191 || !ReconstructAffineCoverage || !ArtworkConfig.Scale ||
        ArtworkConfig.NativeRGB || SourceDiagnostic || SpritePlanesUnavailable || !ArtworkScreens()) return 0;

    const auto demand=GetPresentationDemand();
    u32 planes=0;
    for (u32 engine=0;engine<2;++engine)
    {
        const u32 screen=engine^Batch->Rows[0].MainLCD;
        // A local patch keeps the completed filter outside its coverage.
        // Inside, ordinary sprites still need their own ordered samples.
        // Joined BG writes don't invalidate OBJ memory. A real OBJ change
        // after its first use would already have split the batch.
        const auto& patch=demand.ArtworkPatch[screen];
        if (!(ArtworkScreens()&(1u<<screen)) ||
            (patch.Empty() && JoinedBGEnds.any()) || !demand.MarkerPatch[screen].Empty() ||
            (demand.SuppressedArtwork&(1u<<screen)) ||
            FragmentedRows[screen].Final.any() || FragmentedRows[screen].Current.any() ||
            BitmapStackRows[screen].any()) continue;

        bool valid=true, needed=false, affine=false, extended=false;
        auto& key=SpritePlaneWork;
        key.clear();
        const auto append=[&](const void* data,size_t bytes) {
            const size_t offset=key.size();
            key.resize(offset+bytes/sizeof(u32));
            std::memcpy(key.data()+offset,data,bytes);
        };
        for (const auto& row:Batch->Rows)
        {
            const auto& e=row.Engines[engine];
            if ((engine^row.MainLCD)!=screen || (e.StackOptions&HybridBitmapStack) ||
                (!engine && row.CaptureWidth) || e.MovieLayer==16u) { valid=false; break; }
            // Match the native prepass exactly. A sprite position, priority,
            // flip, material or palette change invalidates the plane. Affine
            // motion and changes to the map behind it need no new dispatch.
            const auto count=key.size();
            key.push_back(0);
            bool usesPalette=false;
            for (u32 i=0;i<e.OBJCount;++i)
            {
                const auto& o=Batch->Objects[e.OBJBase+i];
                if (o.Format>=2 || (o.Flags&12u)) { valid=false; break; }
                if (o.Flags&32u) { affine=true; continue; }
                if (o.Left>=256) continue;
                ++key[count];
                append(&o,offsetof(ScanoutOBJ,Artwork));
                extended|=(o.Flags&16u)!=0;
                usesPalette|=(o.Flags&16u)==0;
                if ((e.Layers&16u) && o.Artwork==VulkanOBJSources::NoSource &&
                    (patch.Empty() || (int(row.Y)>=patch.Top && int(row.Y)<patch.Bottom &&
                                       o.Right>patch.Left && o.Left<patch.Right)))
                    needed=true;
            }
            if (!valid) break;
            if (usesPalette) append(e.Palette+128,128*sizeof(u32));
        }
        // A cached source (for example an isolated marker or a sprite over a
        // backdrop blend) already covers the whole plane in some scenes.
        if (!valid || !needed) continue;
        append(&Regions[4+engine].Revision,sizeof(u64));
        if (extended) append(&Regions[6+engine].Revision,sizeof(u64));
        if (!SpritePlanes)
        {
            auto resolve=std::make_unique<VulkanResolvedOBJ>(Context,ArtworkConfig.Scale,
                ArtworkConfig.Algorithm,ArtworkConfig.Alpha,ArtworkConfig.Premultiplied);
            if (!resolve->InitScanout(Presentation->GetDeviceInputs()))
            {
                SpritePlanesUnavailable=true;
                Platform::Log(Platform::LogLevel::Warn,"Vulkan: ordinary sprite reconstruction unavailable\n");
                return 0;
            }
            SpritePlanes=std::move(resolve);
            for (auto& previous:SpritePlaneKeys) previous.clear();
        }
        if (SpritePlaneKeys[engine]!=key)
        {
            SpritePlaneKeys[engine].swap(key);
            dirty|=1u<<engine;
        }
        planes|=1u<<engine;
        if (affine) planes|=4u<<engine;
    }
    if (!planes) return 0;
    if (ArtworkConfig.Algorithm==RendererSettings::GLScaleAlgorithm::XBRZ) planes|=16u;
    if (!UseLinearCachedArtworkAlpha(ArtworkConfig.Alpha)) planes|=32u;
    return planes;
}

static VulkanBitmapSources::TextBatch PackHistoricalTextRows(
    VulkanBitmapSources& cache, Row* rows, int first, int last)
{
    // Count every use, including other layers, the other LCD and opaque
    // underlays. Only redirect products sampled by exactly one text row.
    // Use the smallest product alignment. A 4x block starts on every
    // fourth 2x boundary. Neither scale can alias another product here.
    constexpr u32 block = 128 * 128 * 2 * 2;
    constexpr u32 capacity = VulkanBGReconstruction::BudgetBytes / (block * sizeof(u32));
    std::array<u16, capacity> uses {};
    for (int y = first; y <= last; ++y)
        for (auto& engine : rows[y].Engines)
            for (auto& bg : engine.BG)
            {
                const u32 index = (bg.Artwork & ~OpaqueBackgroundUnderlay) / block;
                if (index < capacity) ++uses[index];
            }

    VulkanBitmapSources::TextRow single[TextBGHistory::Capacity];
    u32 count = 0;
    for (int y = first; y <= last; ++y)
        for (auto& engine : rows[y].Engines)
        {
            if (engine.BGBase < 163840) continue; // live map
            for (auto& bg : engine.BG)
            {
                const u32 index = bg.Artwork / block;
                if (index < capacity && uses[index] == 1 && count < std::size(single) &&
                    bg.Type <= Text8 && bg.Size == (TextBGHistory::Size | (TextBGHistory::Size << 16)))
                    single[count++] = {&bg.Artwork, u32(bg.Y >> 8) & (TextBGHistory::Size - 1)};
            }
        }
    return cache.PackTextRows(single, count);
}

VkBufferCopy VulkanScanoutRenderer::PlanCaptureReadback() const
{
    const auto& row=Batch->Rows[First];
    if (!row.CaptureWidth || row.Y!=0) return {};
    const auto layout=DisplayCaptureLayout::Decode(row.CaptureControl);
    const u32 bank=layout.Bank;

    // Require a readback on remap for each of the previous two allocations.
    // A missed prediction disables staging on the next allocation.
    constexpr u8 previousTwo=0b110;
    if ((RemapReadbacks[bank]&previousTwo)!=previousTwo) return {};

    // Only stage one complete, contiguous capture from this submission.
    // Leave split, wrapped and mixed dirty ranges to normal publication.
    const u32 offset=layout.RowAddress(0);
    const u32 bytes=layout.Blocks()*DisplayCaptureLayout::BlockBytes;
    if (offset+bytes>BankBytes) return {};
    std::bitset<BankBytes/256> chunks;
    chunks.set();
    chunks>>=(BankBytes-bytes)/256;
    chunks<<=offset/256;
    if (BatchWrites[bank]!=chunks || DirtyChunks[bank]!=chunks) return {};
    return {CaptureBase*4+bank*BankBytes+offset,0,bytes};
}

void VulkanScanoutRenderer::Flush()
{
    if (First<0) return;
    // Stack operands are a single GPU workspace, reused by the next frame.
    NativeStackProductsSlot=-1;
    OrdinaryProductsSlot=-1;
    Batch->First=First; Batch->End=Last+1; Batch->Slot=BackBuffer;
    Batch->Scale=Scale;
    Batch->Retain=RetainEnhancedCapture;
    Batch->FilterOBJ=FilterOBJ;
    Batch->FinalInput=FinalRequested && !FinalFailed;
    Batch->Resolve3D=0;
    Batch->BGFilter=BGFilter;
    Batch->Hybrid=LayerPresentationFailed ? 0u : u32(HybridRequested)|(2u*u32(NativeStackRequested))|
        (4u*u32(NativeStackForegroundRequested));
    if (!OrdinaryLayersUnavailable)
    {
        if (OrdinaryLayersRequested) Batch->Hybrid|=OrdinaryLayerRecording;
        if (BitmapStackRequested) Batch->Hybrid|=BitmapStackRecording;
    }
    if (RetainBitmapLCD) Batch->Hybrid|=CaptureOverlayRecording;
    if (ReconstructAffineCoverage && RetainBitmapLCD && ForegroundProducts) Batch->Hybrid|=LiveEndpointRecording;
    Batch->ForegroundOffset=0;
    Batch->MovieMask=Movies!=nullptr;
    Batch->ArtworkScale=ArtworkConfig.Scale;
    Batch->ArtworkMask=ArtworkConfig.Mask;
    Batch->MaskedEdgeOffset=MaskedEdgesRequested && !MaskedEdgesUnavailable ? MaskedEdgeOffset : 0;
    Batch->PrecisionCapture=NativeCapturePrecision ? PrecisionCaptureEnabled : 0;
    if (NativeCapturePrecision)
        for (u32 bank=0;bank<4;++bank)
            if (PrecisionCaptureRows[bank].all() && BatchWrites[bank].none())
            {
                Batch->PrecisionCapture|=1u<<bank;
                if (ResolvePostprocessCapture && ResolvedCaptureRows[bank].all())
                    Batch->PrecisionCapture|=1u<<(ResolvedCaptureBankShift+bank);
            }
    if (RetainEnhancedCapture)
    for (u32 bank=0; bank<4; ++bank)
        for (u32 group=0; group<16; ++group)
        {
            u32 bits=0;
            for (u32 bit=0; bit<32; ++bit)
                if (EnhancedChunks[bank][group*32+bit]) bits |= 1u<<bit;
            Batch->CaptureChunks[bank][group]=bits;
        }
    std::array<VkBufferCopy,12> copies {};
    unsigned count=0;
    auto add=[&](size_t offset,size_t bytes) { copies[count++]={offset,offset,bytes}; };
    add(0,offsetof(Inputs,Rows));
    add(offsetof(Inputs,Rows)+First*sizeof(Row),(Last-First+1)*sizeof(Row));
    for (auto& region : Regions) {
        if (region.Upload) add(region.Offset,region.Bytes);
        region.Upload=false;
    }
    if (HistoryBGBytes) add(offsetof(Inputs,HistoryBG), HistoryBGBytes);
    if (ObjectCount) add(offsetof(Inputs,Objects),ObjectCount*sizeof(ScanoutOBJ));
    VulkanScanoutPass::CaptureTransfers transfers {copies.data(),count,BankInputs.data(),u32(BankInputs.size()),u32(Last-First+1)};
    auto stage=[&](VulkanScanoutPass& pass) {
        Require(pass.Wait(), "Vulkan scanout staging wait failed");
        for (unsigned i=0; i<count; ++i)
            std::memcpy(static_cast<u8*>(pass.CaptureInputs())+copies[i].dstOffset,
                        reinterpret_cast<const u8*>(Batch.get())+copies[i].srcOffset,copies[i].size);
    };
    if (Presentation)
    {
        // Read packed source B and direct VRAM from the prior native batch.
        auto scaled=Raster().GetScaledRasterImage(/*forCapture=*/PresentationSeparateLCD);
        // Without a scaled producer the presentation pass can sample the
        // shaded native output. The guest pass below always uses raw color.
        auto native=Raster().GetNativePresentationRaster(/*forCapture=*/PresentationSeparateLCD || Native3DForLCD);
        if (PresentationSeparateLCD && scaled)
            if (auto lcd = LCDRaster()) transfers.ScanoutLCDRaster = lcd->View;
        Batch->ForegroundOffset=Batch->Hybrid && ForegroundProducts ? (RetainEnhancedCapture ? EnhancedWords : CaptureBase)*Scale*Scale : 0;
        u32 dirtyPlanes=0;
        transfers.OrdinaryPlanes=PrepareOrdinarySprites(dirtyPlanes);
        OrdinarySpritePlanes=transfers.OrdinaryPlanes;
        if (transfers.OrdinaryPlanes) transfers.OrdinarySprites=SpritePlanes->GetInfo();
        stage(*Presentation);
        VulkanBitmapSources::TextBatch textBatch;
        if (ReconstructAffineArtwork)
        {
            auto* rows=reinterpret_cast<Row*>(static_cast<u8*>(Presentation->CaptureInputs())+offsetof(Inputs,Rows));
            PrepareAffineScanlinePresentation(rows,Batch->Rows,First,Last,JoinedBGEnds);
            if (HistoryBGBytes && BackgroundCache)
                textBatch = PackHistoricalTextRows(*BackgroundCache, rows, First, Last);
            for (u32 engine=0;engine<2;++engine)
                if (transfers.OrdinaryPlanes&(1u<<engine))
                    for (int y=First;y<=Last;++y)
                        rows[y].Engines[engine].StackOptions|=AffineArtworkCoverage;
        }
        transfers.ScanoutPhases=Scale*Scale;
        transfers.RetainedSource=Pass->OutputBuffer().Handle;
        transfers.VisualFeedback=VisualFeedback.data();
        transfers.VisualFeedbackCount=u32(VisualFeedback.size());
        transfers.CopySavedRows=[this](VkCommandBuffer cmd,VkBuffer input) {
            for (const auto& image:DisplayImages)
                if (!image.Reads.empty())
                    vkCmdCopyBuffer(cmd,image.Pixels.Handle,input,u32(image.Reads.size()),image.Reads.data());
            // Queue the snapshot before the enhanced dispatch overwrites
            // its bank. No additional submission or CPU wait is needed.
            for (auto& saved:SavedCopies)
            {
                if (saved.Pending.size)
                {
                    vkCmdCopyBuffer(cmd,Presentation->OutputBuffer().Handle,saved.Buffer.Handle,1,&saved.Pending);
                    saved.Pending={};
                    if (!saved.Rows.empty())
                    {
                        const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
                            VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT};
                        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                            0,1,&ready,0,nullptr,0,nullptr);
                    }
                }
                if (!saved.Rows.empty())
                    vkCmdCopyBuffer(cmd,saved.Buffer.Handle,input,u32(saved.Rows.size()),saved.Rows.data());
            }
        };
        if (ArtworkCache) transfers.ScanoutSource=ArtworkCache->GetReconstructedInfo();
        if (BackgroundCache) transfers.ScanoutBackground=BackgroundCache->GetReconstructedInfo();
        if (dirtyPlanes || transfers.ScanoutSource.buffer || transfers.ScanoutBackground.buffer)
        {
            transfers.PrepareScanoutSource=[this,dirtyPlanes,textBatch](VkCommandBuffer command) {
                for (u32 engine=0;engine<2;++engine)
                    if (dirtyPlanes&(1u<<engine))
                    {
                        SpritePlanes->Record(command,engine,1);
                        ++SpritePlaneBuilds;
                    }
                if (ArtworkCache && ArtworkCache->GetReconstructedInfo().buffer)
                {
                    const bool first=ArtworkCache->GetReconstructionCount()==0;
                    ArtworkCache->RecordUploads(command);
                    if (first && ArtworkCache->GetReconstructionCount())
                        Platform::Log(Platform::LogLevel::Info,"Vulkan scanout: cached affine OBJ source reconstruction active\n");
                }
                if (BackgroundCache && BackgroundCache->GetReconstructedInfo().buffer)
                    BackgroundCache->RecordUploads(command, &textBatch);
            };
        }
        Require(Presentation->Submit(scaled ? scaled->View : native ? native->View : VK_NULL_HANDLE,transfers),
                "Vulkan enhanced scanout submit failed");
        if (ArtworkCache)
        {
            ArtworkCache->ClearRows(First,Last-First+1);
            ArtworkCache->ClearRows(192+First,Last-First+1);
        }
        if (BackgroundCache)
        {
            BackgroundCache->ClearRows(First,Last-First+1);
            BackgroundCache->ClearRows(192+First,Last-First+1);
        }
        transfers.ScanoutPhases=1;
        transfers.RetainedSource=VK_NULL_HANDLE;
        transfers.VisualFeedbackCount=0;
        transfers.CopySavedRows={};
        transfers.OrdinarySprites={};
        transfers.OrdinaryPlanes=0;
        transfers.ScanoutSource={};
        transfers.ScanoutBackground={};
        transfers.ScanoutLCDRaster=VK_NULL_HANDLE;
        transfers.PrepareScanoutSource={};
        Batch->ForegroundOffset=0;
    }
    if (Batch->FinalInput && ResolveRequested)
    {
        Require(Pass->Wait(), "Vulkan scanout resolve input wait failed");
        const auto* rows=Batch->Rows;
        const bool resolvedCapture=ResolvePostprocessCapture &&
            std::any_of(rows+First,rows+Last+1,CanResolvePostprocessCapture);
        // A shared resolve can feed a later LCD frame through captured VRAM.
        // Keep this derivative unshaded whenever it can become a source.
        const bool captureSource = resolvedCapture || std::any_of(rows+First,rows+Last+1,[](const Row& row) {
            return (row.Engines[0].StackOptions & FilteredCaptureSource) != 0;
        });
        const auto resolveSource = Native3DForLCD ? Raster().GetNativePresentationRaster(captureSource) :
            Raster().GetScaledRasterImage(captureSource);
        const bool has3D=resolvedCapture || std::any_of(rows+First,rows+Last+1,[](const Row& row) {
            const auto& engine=row.Engines[0];
            return row.RasterEnabled && (engine.Mode==1 || (engine.StackOptions&FilteredCaptureSource)) && engine.Output==ComposeLayers &&
                (engine.Layers&1) && engine.BG[0].Type==Raster3D;
        });
        if (resolveSource && has3D)
        {
            if (!FinalResolve)
            {
                auto resolve=std::make_unique<VulkanNative3DResolve>(Context);
                if (resolve->Init()) FinalResolve=std::move(resolve);
            }
            if (FinalResolve && FinalResolve->SetSource(*resolveSource))
            {
                Batch->Resolve3D=1u|(ResolveSettings.Split ? 2u : 0u)|(SharpenCoverage ? 4u : 0u);
                if (resolvedCapture) Batch->PrecisionCapture|=ResolvedCaptureWrite;
                if (Batch->Hybrid)
                    for (int i=First;i<=Last;++i)
                    {
                        const auto& row=rows[i];
                        const auto& engine=row.Engines[0];
                        if (row.Y==u32(i) && row.RasterEnabled && engine.Mode==1 && engine.Output==ComposeLayers &&
                            (engine.Layers&1) && engine.BG[0].Type==Raster3D)
                        {
                            if (HybridLiveRows[0].none() && HybridLiveRows[1].none())
                                HybridLiveRasterRevision=resolveSource->Revision;
                            else HybridLiveRasterChanged|=HybridLiveRasterRevision!=resolveSource->Revision;
                            HybridLiveRows[row.MainLCD].set(i);
                        }
                    }
                transfers.ScanoutSource=FinalResolve->GetInfo();
                transfers.PrepareScanoutSource=[this](VkCommandBuffer command) {
                    FinalResolve->RecordIfChanged(command,ResolveSettings);
                };
            }
        }
    }
    stage(*Pass);
    if (Batch->FinalInput && ReconstructAffineArtwork && !LayerPresentationFailed && !SourceDiagnostic)
    {
        auto* input=static_cast<Inputs*>(Pass->CaptureInputs());
        if (PrepareWindowedAffineFilterInput(input->Rows,Batch->Rows,First,Last,JoinedBGEnds))
            input->FinalInput|=WindowedAffineFilterInput;
    }
    // stage(*Pass) retired the previous submission. Replace its snapshot
    // even when this batch writes the same range or needs no readback.
    if (HostCapture.Handle)
    {
        StagedCapture=PlanCaptureReadback();
        if (StagedCapture.size)
        {
            // Queue ahead of display enhancement. Only PublishCaptureBank writes guest VRAM.
            transfers.ReadbackTarget=HostCapture.Handle;
            transfers.ReadbackRegion=StagedCapture;
            ++CaptureStages;
        }
    }
    auto raster=Raster().GetNativePresentationRaster();
    Require(Pass->Submit(raster ? raster->View : VK_NULL_HANDLE,transfers),"Vulkan GPU scanout submit failed");
    if (NativeCapturePrecision)
        for (int line=First;line<=Last;++line)
        {
            const auto& row=Batch->Rows[line];
            if (!row.CaptureWidth) continue;
            const auto layout=DisplayCaptureLayout::Decode(row.CaptureControl);
            const u32 address=layout.RowAddress(row.Y);
            if (address<Area*sizeof(u16) && line>=FirstValidCaptureLine[layout.Bank])
            {
                PrecisionCaptureRows[layout.Bank].set(address/512,
                    layout.Start==0 && layout.Size==3 &&
                    (DisplayCaptureLayout::DecodeSources(row.CaptureControl).Mode==0 ||
                     DisplayCaptureLayout::IsFullSceneA(row.CaptureControl)));
                ResolvedCaptureRows[layout.Bank].set(address/512,
                    (Batch->PrecisionCapture&ResolvedCaptureWrite) && CanResolvePostprocessCapture(row));
            }
        }
    if (RetainEnhancedCapture)
        for (int line=First; line<=Last; ++line)
        {
            const auto& row=Batch->Rows[line];
            if (!row.CaptureWidth) continue;
            const auto layout=DisplayCaptureLayout::Decode(row.CaptureControl);
            const u32 chunk=layout.RowAddress(row.Y)/256;
            if (chunk<2*192 && layout.Width()==256 && line>=FirstValidCaptureLine[layout.Bank])
                WholeSceneCaptureRows[layout.Bank].set(chunk/2,CanResolvePostprocessCapture(row));
            const auto sources=DisplayCaptureLayout::DecodeSources(row.CaptureControl);
            for (u32 half=0; half<row.CaptureWidth/128; ++half)
            {
                EnhancedChunks[layout.Bank].set(chunk+half,sources.UsesA() || (sources.UsesB() && (row.EnhancedB&(1u<<half))));
                auto& image=DisplayImages[layout.Bank];
                if (chunk+half<image.Valid.size()) image.Discard(chunk+half);
            }
        }
    ObjectCount=0;
    BankInputs.clear();
    VisualFeedback.clear();
    for (auto& image:DisplayImages) image.Reads.clear();
    for (auto& saved:SavedCopies) saved.Rows.clear();
    BatchWrites={};
    FirstValidCaptureLine={};
    Ready[BackBuffer]=true;
    FrameRowsSubmitted = true;
    First=Last=LastRasterY=-1;
    JoinedBGEnds.reset();
    HistoryBGBytes=0;
}

void VulkanScanoutRenderer::Start3DRendering()
{
    Flush(); // consumers of the old raster must be queued first
    // If VCOUNT skipped VBlank, finish the scanned rows before replacing 3D.
    // Ready survives slot reuse and savestate loads, even before scanout resumes.
    if (Wide && FrameRowsSubmitted && !WidePrepared)
    {
        PreparePresentation();
        PrepareWidePresentation();
    }
    VulkanCaptureTextureSource source;
    if (RetainEnhancedCapture)
    {
        source.Scale = Scale;
        for (u32 page=0; page<source.Pages.size(); ++page)
        {
            const u32 offset=page*VulkanCaptureTextureSource::PageBytes;
            const u32 mapping=GPU.VRAMMap_Texture[offset/BankBytes];
            if (!mapping || mapping>8u || (mapping&(mapping-1))) continue;
            const u32 bank=__builtin_ctz(mapping);
            const u32 begin=offset%BankBytes;
            bool valid=true;
            for (u32 chunk=begin/256; chunk<(begin+VulkanCaptureTextureSource::PageBytes)/256; ++chunk)
                valid &= EnhancedChunks[bank][chunk];
            if (!valid) continue;
            source.Pages[page]=CaptureBase+(bank*BankBytes+begin)/sizeof(u16);
            source.Pixels=Presentation->GetOutput();
        }
    }
    Raster().SetCaptureTextureSource(source);
    Raster().RenderFrame();
}
void VulkanScanoutRenderer::VBlank()
{
    Flush();
    PublishPendingCaptures();
    FinishOrdinaryLayers();
    FinishFilteredCapture();
    PreparePresentation();
    PrepareWidePresentation();
    if (Context.GPUProfiling) ++RotationTraceFrame;
}

void VulkanScanoutRenderer::PrepareWidePresentation()
{
    if (!Wide || WidePrepared || !Ready[BackBuffer]) return;
    WidePrepared=true;
    // Finalize the same 256x192 LCD at every aspect ratio. The wide pass
    // consumes that result and owns margin extension and border repairs.
    Wide->ApplyCopiedFrame();
    Wide->FinishCapture(Raster().GetExpandedRasterImage());
    u32 scale;
    const auto native=DisplayOutput(BackBuffer,scale);
    Wide->Present(BackBuffer,Raster().GetExpandedRasterImage(Native3DForLCD, false),256*scale,native);
}

bool VulkanScanoutRenderer::WaitForLayerPresentation()
{
    if (LayerPending && vkWaitForFences(Context.GetDevice(),1,&LayerFence,VK_TRUE,UINT64_MAX)!=VK_SUCCESS)
        return false;
    LayerPending=false;
    return true;
}

void VulkanScanoutRenderer::ReleaseLayerPresentation()
{
    const auto device=Context.GetDevice();
    WaitForLayerPresentation();
    Crossfade.Reset();
    CrossfadePass.reset();
    Hybrid.reset();
    CapturePresentationBanks={};
    HybridLCDCaptures={};
    CaptureDisplayBanks={};
    for (auto& image:DisplayImages)
    {
        Vulkan::DestroyBuffer(device,image.Pixels);
        image.Reset();
        image.Reads.clear();
    }
    PaneResolve.reset();
    PaneStack.reset();
    NativeStackResolve.reset();
    NativeStack.reset();
    NativeStackProductsSlot=-1;
    CaptureOverlay.reset();
    EndpointOverlay.reset();
    ArtworkPatchPass.reset();
    ArtworkPatchUnavailable=false;
    FilteredCapture.reset();
    FilteredCaptureUnavailable=false;
    OrdinaryLayers.reset();
    OrdinaryLayersUnavailable=false;
    OrdinaryProductsSlot=-1;
    MaskedEdges.reset();
    MaskedEdgesUnavailable=false;
    CaptureOverlayUnavailable=EndpointOverlayUnavailable=false;
    NativeStackForegroundUnavailable=false;
    Vulkan::DestroyBuffer(device,CleanLegacyImage);
    CleanLegacyUnavailable=false;
    for (auto& buffer:CaptureUnderlays) Vulkan::DestroyBuffer(device,buffer);
    UnderlayReady={};
    UnderlayUnavailable={};
    for (auto& buffer:LayerImages) Vulkan::DestroyBuffer(device,buffer);
    if (LayerCommand) vkFreeCommandBuffers(device,Context.GetCommandPool(),1,&LayerCommand);
    if (LayerFence) vkDestroyFence(device,LayerFence,nullptr);
    LayerCommand=VK_NULL_HANDLE;
    LayerFence=VK_NULL_HANDLE;
    LayerReady={};
    LayerPresentationFailed=false;
}

bool VulkanScanoutRenderer::BeginLayerPresentation(bool needsImage)
{
    if (!WaitForLayerPresentation()) return false;
    // A direct LCD hold does not write LayerImages. Keep the last two
    // producers until the corresponding slot or captured bank is replaced.
    if (needsImage) HybridLCDCaptures[BackBuffer].reset();
    const auto device=Context.GetDevice();
    const u32 bytes=2*Area*Scale*Scale*sizeof(u32);
    auto& output=LayerImages[BackBuffer];
    if (needsImage && !output.Handle && !Vulkan::CreateDeviceBuffer(Context,output,bytes,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return false;
    const VkCommandBufferAllocateInfo alloc {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,
        Context.GetCommandPool(),VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
    const VkFenceCreateInfo fence {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if ((!LayerCommand && vkAllocateCommandBuffers(device,&alloc,&LayerCommand)!=VK_SUCCESS) ||
        (!LayerFence && vkCreateFence(device,&fence,nullptr,&LayerFence)!=VK_SUCCESS)) return false;
    const VkCommandBufferBeginInfo begin {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    return vkResetCommandBuffer(LayerCommand,0)==VK_SUCCESS && vkBeginCommandBuffer(LayerCommand,&begin)==VK_SUCCESS;
}

u32 VulkanScanoutRenderer::ArtworkScreens() const
{
    const u32 eligible=~ArtworkNeedsGeometryScreens|RequiredArtworkScreens;
    return ReconstructedArtworkScreens & eligible & (u32(ArtworkRows[0].all()) | (u32(ArtworkRows[1].all())<<1u));
}

u32 VulkanScanoutRenderer::MaskedEdgeScreens() const
{
    if (!MaskedEdgesRequested || MaskedEdgesUnavailable || Scale!=FinalScale) return 0;
    // Use the same reconstructed color as the unsmoothed LCD path.
    return ArtworkScreens() & (MaskedEdgeCandidates|MaskedBackgroundCandidates) &
        (u32(MaskedEdgeRows[0].all()) | (u32(MaskedEdgeRows[1].all())<<1u));
}

void VulkanScanoutRenderer::CopyFragmentedLCDRows(VkDescriptorBufferInfo output)
{
    if (!Presentation || Scale!=FinalScale || (!FragmentedRows[0].Current.any() && !FragmentedRows[1].Current.any())) return;
    const VkDeviceSize rowBytes=256*Scale*Scale*sizeof(u32);
    std::vector<VkBufferCopy> ranges;
    for (u32 screen=0;screen<2;++screen)
        for (u32 y=0;y<192;)
        {
            const u32 start=y++;
            if (!FragmentedRows[screen].Current.test(start)) continue;
            while (y<192 && FragmentedRows[screen].Current.test(y)) ++y;
            const auto dst=(screen*192+start)*rowBytes;
            ranges.push_back({2*BackBuffer*192*rowBytes+dst,output.offset+dst,(y-start)*rowBytes});
        }
    const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
        VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(LayerCommand,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&ready,0,nullptr,0,nullptr);
    vkCmdCopyBuffer(LayerCommand,Presentation->GetOutput().buffer,output.buffer,u32(ranges.size()),ranges.data());
    const VkMemoryBarrier visible {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT};
    vkCmdPipelineBarrier(LayerCommand,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        0,1,&visible,0,nullptr,0,nullptr);
}

void VulkanScanoutRenderer::RecordMaskedEdges(VkDescriptorBufferInfo output)
{
    const u32 screens=MaskedEdgeScreens();
    if (!screens) return;
    const VkDeviceSize lcdBytes=Area*Scale*Scale*sizeof(u32);
    const VkDescriptorBufferInfo source {Presentation->GetOutput().buffer,MaskedEdgeOffset*sizeof(u32),2*lcdBytes};
    if (!MaskedEdges)
    {
        auto smoother=std::make_unique<VulkanMaskedEdgeSmoothing>(Context,Scale);
        if (!smoother->InitScanout({Pass->GetOutput().buffer,FinalControlOffset,FinalControlBytes}) ||
            !smoother->BindSource(source))
        {
            MaskedEdgesUnavailable=true;
            Platform::Log(Platform::LogLevel::Warn,"Vulkan scanout: masked edge workspace unavailable\n");
            return;
        }
        MaskedEdges=std::move(smoother);
    }
    MaskedEdges->Record(LayerCommand,true,(screens&MaskedEdgeCandidates&MaskedBackgroundCandidates)!=0,screens);
    const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(LayerCommand,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,1,&ready,0,nullptr,0,nullptr);
    const VkDeviceSize offset=screens==2 ? lcdBytes : 0;
    const VkBufferCopy copy {source.offset+offset,output.offset+offset,screens==3 ? 2*lcdBytes : lcdBytes};
    vkCmdCopyBuffer(LayerCommand,source.buffer,output.buffer,1,&copy);
    const VkMemoryBarrier visible {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT};
    vkCmdPipelineBarrier(LayerCommand,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        0,1,&visible,0,nullptr,0,nullptr);
    ++MaskedEdgeFrames;
}

void VulkanScanoutRenderer::CopyEnhancedLCDRows(VkDescriptorBufferInfo output,const PresentationDemand& demand,u32 retainedAlreadyCopied) const
{
    if (!Presentation || Scale!=FinalScale) return;
    const u32 artwork=ArtworkScreens()&~demand.SuppressedArtwork;
    const auto& previous=HybridLCDCaptures[BackBuffer^1u];
    VkBufferCopy reuse {};
    std::vector<VkBufferCopy> copies;
    const VkDeviceSize halfBytes=128*Scale*sizeof(u32), rowBytes=2*halfBytes*Scale;
    for (u32 screen=0;screen<2;++screen)
    {
        if (retainedAlreadyCopied&(1u<<screen)) continue;
        if (artwork&(1u<<screen))
        {
            auto skipped=FragmentedRows[screen].Final|FragmentedRows[screen].Current;
            if (!demand.ArtworkPatch[screen].Empty())
            {
                // Rows omitted by the sparse final filter already have
                // their complete ordered colour in the artwork buffer.
                if (demand.Base[screen].all()) continue;
                skipped|=demand.Base[screen];
            }
            for (u32 y=0;y<192;)
            {
                const u32 first=y++;
                if (skipped.test(first)) continue;
                while (y<192 && !skipped.test(y)) ++y;
                copies.push_back({((2*BackBuffer+screen)*192+first)*rowBytes,
                    output.offset+(screen*192+first)*rowBytes,(y-first)*rowBytes});
            }
            continue;
        }
        // Substitute the source of the existing full LCD copy. No additional
        // upscale, capture write or history surface is needed.
        if (previous && previous->Screen==screen && demand.Base[screen].none() &&
            !((demand.EndpointScreens|demand.OverlayScreens)&(1u<<screen)) &&
            output.buffer==LayerImages[BackBuffer].Handle && CanReuseHybridLCD(*previous))
        {
            const VkDeviceSize bytes=192*rowBytes;
            reuse={screen*bytes,output.offset+screen*bytes,bytes};
            continue;
        }
        const auto& rows=RetainedLCDRows[screen];
        for (u32 y=0;y<192;)
        {
            const u32 mask=FragmentedRows[screen].Final.test(y) ? 0 : rows.Row(y);
            const u32 first=y++;
            const bool partial=rows.Partial[first] && !FragmentedRows[screen].Final[first];
            if (!mask && !partial) continue;
            const VkDeviceSize src=(2*BackBuffer*192+screen*192+first)*rowBytes;
            const VkDeviceSize dst=output.offset+(screen*192+first)*rowBytes;
            if (mask==3u)
            {
                while (y<192 && rows.Row(y)==3u && !FragmentedRows[screen].Final.test(y)) ++y;
                copies.push_back({src,dst,(y-first)*rowBytes});
            }
            else if (partial)
            {
                // The final scaler has already drawn the edit. Copy only
                // clean intervals from the row snapshot, merging at x=128.
                const u32 aux=Batch->Rows[first].EnhancedAux;
                const VkDeviceSize pixelBytes=Scale*sizeof(u32);
                auto append=[&](u32 x,u32 length) {
                    if (!length) return;
                    for (u32 phase=0;phase<Scale;++phase)
                    {
                        const VkDeviceSize offset=phase*2*halfBytes+x*pixelBytes;
                        copies.push_back({src+offset,dst+offset,length*pixelBytes});
                    }
                };
                append(0,(aux>>3)&127u);
                const u32 left=(mask&1u) ? 128u : (aux>>10)&127u;
                const u32 right=(mask&2u) ? 128u : (aux>>17)&127u;
                append(128-left,left+right);
                const u32 end=(aux>>24)&127u;
                append(256-end,end);
            }
            else for (u32 phase=0;phase<Scale;++phase)
            {
                const VkDeviceSize offset=(2*phase+(mask==2u))*halfBytes;
                copies.push_back({src+offset,dst+offset,halfBytes});
            }
        }
    }
    if (copies.empty() && !reuse.size) return;
    const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
        VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(LayerCommand,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&ready,0,nullptr,0,nullptr);
    if (reuse.size)
        vkCmdCopyBuffer(LayerCommand,LayerImages[BackBuffer^1u].Handle,output.buffer,1,&reuse);
    if (!copies.empty())
        vkCmdCopyBuffer(LayerCommand,Presentation->GetOutput().buffer,output.buffer,u32(copies.size()),copies.data());
    const VkMemoryBarrier visible {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT};
    vkCmdPipelineBarrier(LayerCommand,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        0,1,&visible,0,nullptr,0,nullptr);
}

bool VulkanScanoutRenderer::EnsureArtworkPatch()
{
    if (!ArtworkPatchPass && !ArtworkPatchUnavailable)
    {
        auto pass=std::make_unique<VulkanScanoutArtworkPatch>(Context);
        if (pass->Init()) ArtworkPatchPass=std::move(pass);
        else ArtworkPatchUnavailable=true;
    }
    return ArtworkPatchPass!=nullptr;
}

VulkanScanoutRenderer::PresentationDemand VulkanScanoutRenderer::GetPresentationDemand()
{
    PresentationDemand demand;
    for (auto& rows:demand.Base) rows.set();
    if (!Presentation || Scale!=FinalScale) return demand;

    // Match the final writer order. The optional edge smoother is not a
    // coverage guarantee, since its workspace might not be available.
    const u32 artwork=ArtworkScreens();
    auto replacements=RetainedLCDRows;
    for (u32 screen=0;screen<2;++screen)
    {
        const auto canPatch=[&] {
            return !replacements[screen].Any() && !CaptureOverlayRows[0][screen].Any() &&
                !CaptureOverlayRows[1][screen].Any() && !CaptureEndpointRows[screen].Any() &&
                FragmentedRows[screen].Final.none() && FragmentedRows[screen].Current.none();
        };
        const auto& footprint=ArtworkFootprints[screen];
        if ((artwork&(1u<<screen)) && footprint.ProvenRows.all() && footprint.NeedsCompletedBase &&
            !footprint.Ordinary.Empty() && canPatch())
        {
            if (footprint.Transformed.Empty())
            {
                demand.SuppressedArtwork|=1u<<screen;
            }
            else
            {
                // Only the transformed scanline spans select the ordered
                // result. Ordinary artwork may overlap them. Its priority
                // and alpha are already resolved in that same result.
                constexpr LocalizedArtworkCoverage::Padding padding{16,4};
                const auto& region=footprint.Transformed;
                const auto patch=region.Expand(padding.Guard);
                // A single rectangle clipped on all four sides has unit
                // weight everywhere. No completed base or blend is needed.
                const bool coversLCD=!region.Coverage.NeedsMap() &&
                    patch.Left==0 && patch.Top==0 && patch.Right==256 && patch.Bottom==192;
                if (!coversLCD && EnsureArtworkPatch())
                    demand.SetPatch(screen,patch,region.Coverage,padding);
            }
        }
        const auto& sprites=SpriteFootprints[screen];
        // Do not take over an ordinary LCD that is already fully handled by
        // the artwork path. This branch preserves a completed-screen base
        // for companions which the strict compositor would draw unfiltered.
        const bool compatibleFilter=PatchFilterEligible();
        const bool stableBase=compatibleFilter && sprites.ProvenRows.all() &&
            sprites.NeedsCompletedBase && !sprites.Bounds.Empty();
        if ((artwork&(1u<<screen)) && (sprites.InertWindow || stableBase) &&
            demand.ArtworkPatch[screen].Empty() &&
            (sprites.OrdinaryArtwork || !sprites.ProvenRows.all()))
        {
            // Keep the regular completed-screen filter wherever rotation does
            // not contribute. The strict result is authoritative inside the
            // patch, including the layer order and alpha blend in that area.
            // One contour cell is sufficient for grid-aligned artwork with
            // known opaque bounds. Preserve the completed filter on adjacent
            // panel edges. Transformed or joined sources need the wider span.
            const bool tight=sprites.TileBlend && !sprites.Unaligned && !sprites.Aligned.Empty();
            const auto& region=tight ? sprites.Aligned : sprites.Bounds;
            const auto padding=LocalizedArtworkCoverage::GetPadding(sprites.TileBlend,tight);
            const auto patch=region.Expand(padding.Guard);
            if (sprites.ProvenRows.all() && !patch.Empty() && canPatch() && EnsureArtworkPatch())
            {
                demand.SetPatch(screen,patch,region.Coverage,padding);
                if (sprites.MarkerRows.all())
                {
                    const auto& m=sprites.Marker;
                    demand.MarkerPatch[screen]=LCDRect{m.X,m.Y,m.X+m.Width,m.Y+m.Height}.Expand(12);
                }
            }
            if (sprites.InertWindow && demand.ArtworkPatch[screen].Empty()) demand.SuppressedArtwork|=1u<<screen;
        }
        for (auto& half:replacements[screen].Halves)
            half=((artwork&(1u<<screen)) && !(demand.SuppressedArtwork&(1u<<screen)) &&
                demand.ArtworkPatch[screen].Empty() ? ~FragmentedRows[screen].Final :
                half&~FragmentedRows[screen].Final) | FragmentedRows[screen].Current;
    }

    if (RetainBitmapLCD && !CaptureOverlayUnavailable)
    {
        for (u32 engine=0;engine<2 && !CaptureOverlayUnavailable;++engine)
            if (CaptureOverlayModes[engine]!=3u)
                for (u32 screen=0;screen<2;++screen)
                {
                    auto& replaced=replacements[screen].Halves;
                    const auto& overlay=CaptureOverlayRows[engine][screen].Halves;
                    if (((overlay[0]&~replaced[0])|(overlay[1]&~replaced[1])).none()) continue;
                    if (!EnsureCaptureOverlay()) break;
                    demand.OverlayScreens|=1u<<screen;
                    demand.OverlayEngines|=1u<<engine;
                    replaced[0]|=overlay[0];
                    replaced[1]|=overlay[1];
                }
    }
    for (u32 screen=0;screen<2;++screen)
    {
        auto& replaced=replacements[screen].Halves;
        const auto& probes=CaptureEndpointRows[screen].Halves;
        if (((probes[0]&~replaced[0])|(probes[1]&~replaced[1])).any() &&
            EnsureFinalUpscale() && EnsureCaptureOverlay(true))
        {
            demand.EndpointScreens|=1u<<screen;
            replaced[0]|=probes[0];
            replaced[1]|=probes[1];
        }
        demand.Base[screen]=~(replaced[0]&replaced[1]);
    }
    return demand;
}

bool VulkanScanoutRenderer::EnsureCaptureOverlay(bool endpoints)
{
    auto& unavailable=endpoints ? EndpointOverlayUnavailable : CaptureOverlayUnavailable;
    auto& target=endpoints ? EndpointOverlay : CaptureOverlay;
    if (unavailable) return false;
    if (!target)
    {
        const auto native=Pass->GetOutput().buffer;
        const auto enhanced=Presentation->GetOutput().buffer;
        const VkDeviceSize pairBytes=2*Area*Scale*Scale*sizeof(u32);
        const VkDeviceSize baseOffset=EnhancedWords*Scale*Scale*sizeof(u32)+pairBytes;
        auto overlay=std::make_unique<VulkanScanoutCaptureOverlay>(Context,Scale,FinalAlgorithm);
        if (!overlay->Init({native,NativeForegroundWords*sizeof(u32),2*Area*sizeof(u32)},
                           {enhanced,baseOffset,pairBytes},{native,FinalControlOffset,FinalControlBytes},
                           {enhanced,baseOffset-pairBytes,pairBytes},
                           {endpoints ? native : VK_NULL_HANDLE,HybridBlackWords*sizeof(u32),4*Area*sizeof(u32)}))
        {
            unavailable=true;
            Platform::Log(Platform::LogLevel::Warn,"Vulkan scanout: mixed captured bitmap presentation unavailable\n");
            return false;
        }
        target=std::move(overlay);
    }
    return true;
}

// A complete main-engine identity reader with fresh ordinary OBJ can
// replay the live presentation operator. Other readers need the actual
// captured artwork, including sprites baked into that capture.
VkDescriptorBufferInfo VulkanScanoutRenderer::CaptureSpriteUnderlay(const PresentationDemand& demand) const
{
    if (!FinalUpscale || demand.OverlayEngines!=1u || CaptureOverlayModes[0]!=1u ||
        (demand.OverlayScreens!=1u && demand.OverlayScreens!=2u)) return {};
    const u32 screen=demand.OverlayScreens>>1;
    if (!CaptureOverlayRows[0][screen].Full()) return {};
    bool sprites=false;
    u32 mapping=0;
    for (u32 y=0;y<192;++y)
    {
        const auto& row=Batch->Rows[y];
        const auto& e=row.Engines[0];
        const u32 bg=(e.StackOptions>>CapturedBitmapLayerShift)&3u;
        const auto& source=e.BG[bg];
        if (row.Y!=y || row.MainLCD!=screen || e.Layers!=(16u|(1u<<bg)) ||
            !(e.StackOptions&CapturedBitmapOverlay) || (e.Display&0xe000u) ||
            ((e.Blend&128u) && ((e.Factors>>16)&31u) && (e.Blend&e.Layers)) ||
            source.Type!=DirectBitmap || (source.Size&65535u)!=256u || (source.Size>>16u)<192u ||
            (source.Tile&SavedBitmapRow) || (source.Map&(BankBytes-1)) ||
            !CapturePresentation::IdentityBitmapRow(y,source.X,source.Y,source.DX,source.StepYX,
                source.DY,source.StepYY,e.Control[bg]&64u)) return {};
        sprites|=e.OBJCount!=0;
        const u32 bank=e.BGMap[((source.Map+y*512u)&0x7ffffu)>>14];
        if (!y) mapping=bank;
        if (mapping!=bank) return {};
    }
    if (!sprites || !mapping || mapping>8u || (mapping&(mapping-1u))) return {};
    const u32 bank=__builtin_ctz(mapping);
    if (!WholeSceneCaptureRows[bank].all()) return {};
    for (u32 slot=0;slot<2;++slot)
        if (CapturePresentationBanks[slot]==bank && UnderlayReady[slot])
            return {CaptureUnderlays[slot].Handle,0,CaptureUnderlays[slot].Size};
    return {};
}

bool VulkanScanoutRenderer::SubmitLayerPresentation(VkDescriptorBufferInfo output, const PresentationDemand& demand, u32 retainedAlreadyCopied)
{
    if (demand.OverlayScreens)
    {
        const auto clean=CaptureSpriteUnderlay(demand);
        CaptureOverlay->Record(LayerCommand,output,demand.OverlayScreens,demand.OverlayEngines,
            clean.buffer ? FinalUpscale.get() : nullptr,Pass->GetOutput().buffer,0,clean);
    }
    if (demand.EndpointScreens)
        EndpointOverlay->Record(LayerCommand,output,demand.EndpointScreens,0,FinalUpscale.get(),Pass->GetOutput().buffer);
    CopyEnhancedLCDRows(output,demand,retainedAlreadyCopied);
    if (!demand.ArtworkPatch[0].Empty() || !demand.ArtworkPatch[1].Empty())
    {
        ArtworkPatchPass->Begin(LayerCommand,Presentation->GetOutput(),output);
        for (u32 screen=0;screen<2;++screen)
        {
            const auto& patch=demand.ArtworkPatch[screen];
            const auto& marker=demand.MarkerPatch[screen];
            const std::array<u32,4> rect=marker.Empty() ? std::array<u32,4>{} :
                std::array<u32,4>{u32(marker.Left),u32(marker.Top),u32(marker.Right),u32(marker.Bottom)};
            if (!patch.Empty()) ArtworkPatchPass->Record(LayerCommand,patch.Left,patch.Top,patch.Right,patch.Bottom,
                rect,Scale,screen,BackBuffer,
                demand.PatchPadding[screen],demand.PatchCoverage[screen]);
        }
        ArtworkPatchPass->End(LayerCommand);
    }
    RecordMaskedEdges(output);
    CopyFragmentedLCDRows(output);
    const bool submitted=SubmitLayerCommands();
    if (submitted && demand.EndpointScreens && !CaptureEndpointFrames++)
        Platform::Log(Platform::LogLevel::Info,"Vulkan scanout: captured background endpoints active\n");
    if (submitted && demand.OverlayScreens && !CaptureOverlayFrames++)
        Platform::Log(Platform::LogLevel::Info,"Vulkan scanout: mixed captured bitmap presentation active\n");
    return submitted;
}

bool VulkanScanoutRenderer::SubmitLayerCommands()
{
    if (vkEndCommandBuffer(LayerCommand)!=VK_SUCCESS || vkResetFences(Context.GetDevice(),1,&LayerFence)!=VK_SUCCESS) return false;
    VkSubmitInfo submit {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount=1;
    submit.pCommandBuffers=&LayerCommand;
    LayerPending=vkQueueSubmit(Context.GetQueue(),1,&submit,LayerFence)==VK_SUCCESS;
    return LayerPending;
}

void VulkanScanoutRenderer::FinishFilteredCapture()
{
    if (!FilteredCaptureRequested || FilteredCaptureUnavailable || FilteredCaptureRows!=192) return;
    FilteredCaptureRows=0;
    if (!WaitForLayerPresentation()) return;
    const auto native=Pass->GetOutput();
    if (!FilteredCapture)
    {
        auto filter=std::make_unique<VulkanScanoutFilteredCapture>(Context,Scale);
        const auto shader=ScanoutFilteredCaptureShader(offsetof(Inputs,Rows)/4,sizeof(Row)/4,
            offsetof(Row,SourceB)/4,offsetof(Row,EnhancedB)/4,sizeof(Inputs)/4);
        if (!filter->Init(FinalAlgorithm,shader,Presentation->GetDeviceInputs(),Presentation->GetOutput()))
        {
            FilteredCaptureUnavailable=true;
            Platform::Log(Platform::LogLevel::Warn,"Vulkan scanout: filtered capture workspace unavailable\n");
            return;
        }
        FilteredCapture=std::move(filter);
    }
    if (!FilteredCapture->FilterSource({native.buffer,FilteredCaptureInputWords*sizeof(u32),Area*sizeof(u32)}) ||
        !BeginLayerPresentation(false)) return;
    FilteredCapture->Record(LayerCommand,FilteredCaptureControl);
    if (SubmitLayerCommands()) ++FilteredCaptureFrames;
}

void VulkanScanoutRenderer::ResetOrdinaryFrame()
{
    OrdinaryRows.reset();
    BitmapStackRows={};
    OrdinaryWindows=false;
    OrdinaryCaptureSafe=true;
    OrdinaryFramePrepared=false;
    OrdinaryCaptureBanks=0;
}

void VulkanScanoutRenderer::FinishOrdinaryLayers()
{
    const u32 mixed=(u32(BitmapStackRows[0].all())|(u32(BitmapStackRows[1].all())<<1u));
    if (OrdinaryFramePrepared || (!OrdinaryLayersRequested && !mixed) || OrdinaryLayersUnavailable || !OrdinaryRows.all()) return;
    OrdinaryFramePrepared=true;
    if (!WaitForLayerPresentation()) return;
    if (!OrdinaryLayers || (OrdinaryWindows && OrdinaryLayers->PlaneCount()<6))
    {
        auto reconstruction=std::make_unique<VulkanScanoutOrdinaryLayers>(Context,Scale,mixed ? 2 : OrdinaryWindows ? 6 : 3,
            OrdinaryAlgorithm);
        if (!reconstruction->Init(Pass->GetOutput(),Presentation->GetDeviceInputs(),Presentation->GetOutput()))
        {
            OrdinaryLayersUnavailable=true;
            Platform::Log(Platform::LogLevel::Warn,"Vulkan scanout: ordinary layer workspace unavailable\n");
            return;
        }
        OrdinaryLayers=std::move(reconstruction);
    }
    static const auto constants=[] {
        const std::pair<const char*,size_t> values[]{
            {"FirstRow",offsetof(Inputs,Rows)}, {"RowWords",sizeof(Row)}, {"CountY",offsetof(Row,Y)},
            {"MainLCD",offsetof(Row,MainLCD)}, {"CaptureControl",offsetof(Row,CaptureControl)},
            {"CaptureWidth",offsetof(Row,CaptureWidth)}, {"CaptureOffset",offsetof(Row,CaptureOffset)},
            {"FirstEngine",offsetof(Row,Engines)}, {"EngineWords",sizeof(EngineRow)},
            {"LayerOutput",offsetof(EngineRow,Output)}, {"DisplayMode",offsetof(EngineRow,Mode)},
            {"DisplayControl",offsetof(EngineRow,Display)}, {"RasterEnabled",offsetof(Row,RasterEnabled)},
            {"Layers",offsetof(EngineRow,Layers)}, {"Scroll",offsetof(Row,Scroll)},
            {"BGControl",offsetof(EngineRow,Control)}, {"Blend",offsetof(EngineRow,Blend)},
            {"Factors",offsetof(EngineRow,Factors)}, {"Brightness",offsetof(EngineRow,Brightness)},
            {"StackOptions",offsetof(EngineRow,StackOptions)}, {"ForegroundOffset",offsetof(Inputs,ForegroundOffset)},
            {"OrdinaryWindow",OrdinaryWindowWords*sizeof(u32)}, {"SourceB",offsetof(Row,SourceB)},
            {"EnhancedB",offsetof(Row,EnhancedB)}, {"Feedback",sizeof(Inputs)}
        };
        std::string source="const uint MixedBitmap="+std::to_string(HybridBitmapStack)+"u;\n";
        for (const auto& [name,bytes] : values)
            source+="const uint "+std::string(name)+"="+std::to_string(bytes/sizeof(u32))+"u;\n";
        return source;
    }();
    if (!OrdinaryLayers->BindRaster(constants,Raster().GetScaledRasterImage()) || !BeginLayerPresentation(false)) return;
    OrdinaryLayers->Record(LayerCommand,BackBuffer,RetainEnhancedCapture && OrdinaryLayersRequested &&
        OrdinaryCaptureSafe && OrdinaryCaptureBanks!=0,mixed);
    if (SubmitLayerCommands())
    {
        ++OrdinaryLayerFrames;
        OrdinaryProductsSlot=BackBuffer;
        OrdinaryProductsMask=mixed ? mixed : 3u;
        ReconstructedArtworkScreens|=mixed;
        RequiredArtworkScreens|=mixed;
    }
}

VkDescriptorBufferInfo VulkanScanoutRenderer::RetainedLCD(u32 screen) const
{
    if (!Presentation || Scale!=FinalScale || !RetainedLCDRows[screen].Full()) return {};
    const VkDeviceSize bytes=Area*Scale*Scale*sizeof(u32);
    return {Presentation->GetOutput().buffer,(2*BackBuffer+screen)*bytes,bytes};
}

std::optional<VulkanScanoutRenderer::LiveCapture> VulkanScanoutRenderer::FindHybridCapture(
    const PresentationDemand& demand, const VulkanRenderer3D::RasterImage& raster) const
{
    if (!RetainBitmapLCD || !Batch->Rows[0].CaptureWidth ||
        Native3DForLCD ||
        HybridLiveRasterChanged || raster.Revision!=HybridLiveRasterRevision ||
        raster.Extent.width!=256*Scale || raster.Extent.height!=192*Scale)
        return {};
    const auto& first=Batch->Rows[0];
    const u32 screen=first.MainLCD;
    // Having Improved Rotation enabled is not, by itself, an artwork
    // conflict. Reject an actual late artwork writer over this LCD instead.
    if ((ArtworkScreens()&(1u<<screen)) || (demand.OverlayScreens&(1u<<screen))) return {};
    if (!HybridLiveRows[screen].all() || demand.Base[screen].none() ||
        FragmentedRows[screen].Current.any() || FragmentedRows[screen].Final.any()) return {};

    // This capture is the authorization, not the input texture. Sample the
    // exact live raster that produced a complete Engine A scene capture.
    const u32 control=first.CaptureControl;
    for (const auto& row:Batch->Rows)
    {
        const auto& main=row.Engines[0];
        if (row.MainLCD!=screen || row.CaptureControl!=control || !CanResolvePostprocessCapture(row) ||
            row.Scroll || main.Mode!=1u)
            return {};
    }
    const u32 bank=DisplayCaptureLayout::Decode(control).Bank;
    for (u32 chunk=0;chunk<2*192;++chunk)
        if (!EnhancedChunks[bank].test(chunk)) return {};
    return LiveCapture{screen,bank};
}

std::optional<u32> VulkanScanoutRenderer::IsolatedCaptureReaderBank(u32 screen) const
{
    if (!RetainedLCDRows[screen].Full() || FragmentedRows[screen].Current.any() || FragmentedRows[screen].Final.any()) return {};
    u32 mapping=0;
    for (u32 y=0;y<192;++y)
    {
        const auto& row=Batch->Rows[y];
        const auto& sub=row.Engines[1];
        if (row.Y!=y || (row.MainLCD^1u)!=screen || sub.Mode!=1u || sub.Output!=ComposeLayers ||
            (sub.Layers!=4u && sub.Layers!=8u) || (sub.Display&0xe000u) ||
            MayBlendCaptureLayers(sub)) return {};
        const u32 bg=sub.Layers==4u ? 2u : 3u;
        const auto& source=sub.BG[bg];
        // Only an isolated identity reader can consume the pre-master LCD
        // companion. Transforms, mixes and guest writes use real VRAM.
        const u32 rowMapping=sub.BGMap[y/32u];
        if (!y) mapping=rowMapping;
        if (source.Type!=DirectBitmap || (source.Size&65535u)!=256u || (source.Size>>16u)<192u ||
            (source.Map&0x1ffffu) || rowMapping!=mapping ||
            !CapturePresentation::IdentityBitmapRow(y,source.X,source.Y,source.DX,source.StepYX,
                source.DY,source.StepYY,sub.Control[bg]&64u)) return {};
    }
    if (!mapping || mapping>8u || (mapping&(mapping-1u))) return {};
    return __builtin_ctz(mapping);
}

bool VulkanScanoutRenderer::CanReuseHybridLCD(const LiveCapture& source) const
{
    const u32 screen=source.Screen;
    if (!LayerReady[BackBuffer^1u] || !WholeSceneCaptureRows[source.Bank].all())
        return false;

    return !source.Master && CanRestoreCaptureLCD(screen,source.Bank);
}

// Only a pre-master companion can take new LCD brightness.
bool VulkanScanoutRenderer::CanRestoreCaptureLCD(u32 screen,u32 bank,bool preMaster) const
{
    using namespace CapturePresentation;
    const bool sprites=IdentityOBJRows.all();
    if (sprites)
    {
        if (!RetainedLCDRows[screen].Full() || FragmentedRows[screen].Current.any() ||
            FragmentedRows[screen].Final.any()) return false;
    }
    else if (IsolatedCaptureReaderBank(screen)!=bank) return false;
    for (u32 y=0; y<192; ++y)
    {
        const auto& row=Batch->Rows[y];
        const auto& sub=row.Engines[1];
        if (!preMaster && MasterActive(sub.Brightness)) return false;
        if (sprites && (row.Y!=y || row.MainLCD==screen || sub.OBJMap[y/32]!=(1u<<bank))) return false;
        // The identity sprite proof includes alpha 16. A backdrop second
        // target therefore leaves that pixel unchanged, even with BLDCNT set.
        const auto effect=ClassifyEffect(sprites ? 0xd0u : sub.Layers,32u,sub.Blend,
            sub.Factors&31u,(sub.Factors>>8)&31u,(sub.Factors>>16)&31u);
        if (Select(false,effect,Effect::None,false,false)!=Product::Complete) return false;
    }
    return true;
}

u32 VulkanScanoutRenderer::PreviousCaptureOverlay(const LiveCapture& live, const PresentationDemand& demand) const
{
    const auto bank=CapturePresentationBanks[BackBuffer^1u];
    const u32 screen=live.Screen^1u;
    if (!bank || *bank==live.Bank || !WholeSceneCaptureRows[*bank].all() ||
        demand.Base[screen].any() || IsolatedCaptureReaderBank(screen)!=bank) return 0;
    return 1u<<screen;
}

u32 VulkanScanoutRenderer::PlanFlatCaptureBrightnessRelease()
{
    const auto carry=std::exchange(WhiteReleaseCarry, {});
    if (!Ready[BackBuffer] || !RetainBitmapLCD || !FinalRequested || FinalFailed) return 0;
    const auto* rows=Batch->Rows;
    const u16 first=Batch->Rows[0].Engines[1].Brightness;
    const u16 last=Batch->Rows[191].Engines[1].Brightness;
    bool release=false;
    if (first!=last && !last)
    {
        const auto* boundary=std::find_if(rows+1,rows+192,[first](const Row& row) {
            return row.Engines[1].Brightness!=first;
        });
        release=ShouldPlanPhysicalBrightnessForCaptureBackedRelease({true,int(boundary-rows),first,last,1}) &&
            std::all_of(boundary,rows+192,[](const Row& row) { return row.Engines[1].Brightness==0; });
    }
    if (!release && NativeWhiteCaptureBanks.none()) return 0;

    u32 white=0;
    for (u32 screen=0;screen<2;++screen)
    {
        const auto bank=IsolatedCaptureReaderBank(screen);
        if (!bank || !WholeSceneCaptureRows[*bank].all()) continue;
        // A flat white bank need not display white after a reader-side fade.
        if (std::any_of(rows,rows+192,[](const Row& row) {
            const auto& sub=row.Engines[1];
            return (sub.Blend&sub.Layers) && (sub.Blend&0x80u) && (sub.Factors&0x1f0000u);
        })) continue;
        if (release)
        {
            // A mapped LCD reader already has coherent native capture bytes.
            // Never download a bank to make this presentation-only decision.
            // Only a completely flat, opaque white native product qualifies.
            const auto* pixels=GPU.VRAM[*bank];
            if (!NativeWhiteCaptureBanks[*bank] && (DirtyChunks[*bank].any() ||
                !std::all_of(pixels,pixels+Area*sizeof(u16),[](u8 byte) { return byte==0xff; }))) continue;
            NativeWhiteCaptureBanks.set(*bank);
            WhiteReleaseCarry[screen]=bank;
            white|=1u<<screen;
        }
        if (!NativeWhiteCaptureBanks[*bank]) continue;
        if (carry[screen]==bank && !first && !last &&
            std::all_of(std::begin(Batch->Rows),std::end(Batch->Rows),[](const Row& row) {
                return row.Engines[1].Brightness==0;
            })) white|=1u<<screen;

        // This product is a flat fade endpoint. Subpixel detail from its
        // enhanced capture (e.g. uncovered viewport edges) should not turn
        // into a dark border on release. Keep the usual native-LCD filter
        // for this reader until the bank acquires a new capture or is edited.
        RetainedLCDRows[screen]={};
        ArtworkRows[screen].reset();
    }
    return white;
}

void VulkanScanoutRenderer::PresentWhiteEndpoint(u32 screens)
{
    if (!screens || (!LayerReady[BackBuffer] && !FinalReady[BackBuffer])) return;
    const auto& layer=LayerImages[BackBuffer];
    const auto output=FinalReady[BackBuffer] ? FinalUpscale->GetGPUOutput(BackBuffer) :
        VkDescriptorBufferInfo{layer.Handle,0,layer.Size};
    if (!BeginLayerPresentation(false)) return;
    const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
        VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(LayerCommand,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&ready,0,nullptr,0,nullptr);
    const VkDeviceSize bytes=Area*FinalScale*FinalScale*sizeof(u32);
    for (u32 screen=0;screen<2;++screen)
        if (screens&(1u<<screen)) vkCmdFillBuffer(LayerCommand,output.buffer,output.offset+screen*bytes,bytes,~0u);
    const VkMemoryBarrier visible {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT};
    vkCmdPipelineBarrier(LayerCommand,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        0,1,&visible,0,nullptr,0,nullptr);
    SubmitLayerCommands();
}

bool VulkanScanoutRenderer::PresentHybrid(VkDescriptorBufferInfo input, const PresentationDemand& demand)
{
    const auto raster=LCDRaster();
    if (!raster || !FinalResolve || !WaitForLayerPresentation()) return false;
    const u32 size=2*Area*Scale*Scale*sizeof(u32);
    const auto native=Pass->GetOutput().buffer;
    if (!Hybrid)
    {
        VkDescriptorBufferInfo foreground {}, base {};
        if (ForegroundProducts)
        {
            const auto enhanced=Presentation->GetOutput().buffer;
            const auto offset=(RetainEnhancedCapture ? EnhancedWords : CaptureBase)*Scale*Scale*sizeof(u32);
            foreground={enhanced,offset,size};
            base={enhanced,offset+size,size};
        }
        auto compositor=std::make_unique<VulkanHybridCompositor>(Context,Scale);
        if (!compositor->Init({native,HybridRowsWords*sizeof(u32),FinalControlBytes},
                {native,FinalControlOffset,FinalControlBytes},{native,HybridMetadataWords*sizeof(u32),2*Area*3*sizeof(u32)},
                FinalResolve->GetInfo(),HybridSettings.Conservative,HybridSettings.CleanLegacy,foreground,base)) return false;
        Hybrid=std::move(compositor);
    }
    auto capture=FindHybridCapture(demand,*raster);
    // Only the simple 3D + OBJ route may bypass the normal Hybrid compositor.
    // Keep the clean underlay for the next LCD reader at any aspect ratio.
    const auto live=LiveCaptureOverlayRows.all() && Hybrid->CanStoreCaptureOverlay() ? capture : std::nullopt;
    const u32 liveMask=live ? 1u<<live->Screen : 0u;
    u32 previousMask=live ? PreviousCaptureOverlay(*live,demand) : 0u;
    // Neutral LCDs keep the fast copy. During a fade, resolve the stored
    // scene with the reader's controls, even if the factor changes mid-frame.
    const auto& prior=HybridLCDCaptures[BackBuffer^1u];
    if (!previousMask && prior && prior->Companion && LayerReady[BackBuffer^1u] &&
        WholeSceneCaptureRows[prior->Bank].all() && demand.Base[prior->Screen].none() &&
        !((demand.EndpointScreens|demand.OverlayScreens|ArtworkScreens()|liveMask)&(1u<<prior->Screen)) &&
        (prior->Master || std::any_of(std::begin(Batch->Rows),std::end(Batch->Rows),
            [](const Row& row) { return CapturePresentation::MasterActive(row.Engines[1].Brightness); })) &&
        CanRestoreCaptureLCD(prior->Screen,prior->Bank,true))
        previousMask=1u<<prior->Screen;
    auto completed=demand;
    bool sparsePatch=false;
    for (u32 screen=0;screen<2;++screen)
    {
        const auto& footprint=ArtworkFootprints[screen];
        if (demand.ArtworkPatch[screen].Empty() || !footprint.ProvenRows.all() ||
            !FinalUpscale->SupportsFallbackRows() || !VulkanNativeLayerUpscale::PreservesUniformBackdrop(FinalAlgorithm))
            continue;
        // With a proven clamped BG and constant backdrop, only ordinary
        // artwork and its filter support can need a different base. Keep
        // the full ordered rows elsewhere, including the affine plane.
        const auto band=footprint.Ordinary.Expand(demand.PatchPadding[screen].Guard);
        if (band.Empty()) continue;
        for (int y=0;y<band.Top;++y) completed.Base[screen].reset(y);
        for (int y=band.Bottom;y<192;++y) completed.Base[screen].reset(y);
        sparsePatch|=!completed.Base[screen].all();
    }
    auto rows=completed.Base;
    if (previousMask) rows[previousMask>>1u].set();
    const auto dispatchRows=Hybrid->CoverDispatchRows(rows);
    LCDRows fallbackRows;
    u32 fallbackScreens=0, endpointScreens=0;
    for (u32 screen=0;screen<2;++screen)
    {
        const u32 bit=1u<<screen;
        if (previousMask&bit) continue;
        auto selector=dispatchRows[screen];
        if (HybridSettings.Conservative) selector&=~FragmentedRows[screen].Final;
        if (!HybridSettings.DebugTint) selector&=HybridLiveRows[screen];
        if (selector.any()) endpointScreens|=bit;
        if (liveMask&bit) continue;

        // The conservative per-pixel selector can choose fallback even when
        // 3D is live. Overlay mode only reads it on rows without live 3D.
        fallbackRows[screen]=dispatchRows[screen];
        if (!HybridSettings.Conservative)
        {
            if (HybridSettings.DebugTint) fallbackRows[screen].reset();
            else fallbackRows[screen]&=~HybridLiveRows[screen];
        }
        if (fallbackRows[screen].any()) fallbackScreens|=bit;
    }
    auto settings=HybridSettings;
    for (u32 screen=0;screen<2;++screen)
    {
        settings.ReplacedRows[screen]=~dispatchRows[screen];
        // When the other LCD has live 3D, Hybrid still processes this LCD.
        // Do not let the per-row strict candidate displace the final-filter
        // base that the late, localized artwork pass expects.
        const bool keepCompleted=(demand.SuppressedArtwork&(1u<<screen)) ||
            !demand.ArtworkPatch[screen].Empty();
        for (u32 y=0;y<192;++y)
        {
            const auto word=screen*6+y/32, bit=1u<<(y%32);
            const bool filtered=FragmentedRows[screen].Final.test(y);
            if (filtered || (keepCompleted && !HybridLiveRows[screen].test(y)))
                settings.FinalRows[word]|=bit;
            if (filtered) settings.FilteredRows[word]|=bit;
        }
    }
    const auto needsClean=[&](u32 screen) {
        return !(liveMask&(1u<<screen)) && CleanLegacyRows[screen].all() &&
            (demand.Base[screen]&HybridLiveRows[screen]&~FragmentedRows[screen].Final).any();
    };
    const u32 cleanLCD=needsClean(0) ? 0 : 1;
    settings.CleanLegacy=false;
    const u32 paneBit=1u<<cleanLCD;
    if (HybridSettings.CleanLegacy && needsClean(cleanLCD) && ForegroundProducts && ReconstructAffineCoverage &&
        raster->Extent.width==256*Scale && raster->Extent.height==192*Scale &&
        !settings.DebugTint && (endpointScreens&paneBit) && !(previousMask&paneBit) &&
        !demand.OverlayScreens && !demand.EndpointScreens && demand.Base[cleanLCD].all() &&
        HybridLiveRows[cleanLCD].all() && FragmentedRows[cleanLCD].Final.none() &&
        FragmentedRows[cleanLCD].Current.none() && demand.ArtworkPatch[cleanLCD].Empty())
    {
        const auto patch=ForegroundPanes[cleanLCD].GetPatch();
        if (!patch.Empty())
        {
            settings.PaneScreens=paneBit;
            settings.PaneBounds={u32(patch.Left),u32(patch.Top),u32(patch.Right),u32(patch.Bottom)};
        }
    }
    // Select one consistent source for the fallback, legacy and probe
    // filters. The compositor still uses original metadata for ownership.
    const bool usePane=settings.PaneScreens!=0;
    if (usePane) input={native,PaneInputWords*sizeof(u32),2*Area*sizeof(u32)};
    const bool pairedFallback=fallbackScreens==3u && !sparsePatch;
    if (pairedFallback ? !FinalUpscale->RenderGPU(BackBuffer,input,false,VK_NULL_HANDLE,false) :
        !FinalUpscale->Wait()) return false;
    if (!BeginLayerPresentation()) return false;
    const auto& buffer=LayerImages[BackBuffer];
    if (HybridSettings.CleanLegacy && Hybrid->SupportsLegacyCandidate() && !CleanLegacyUnavailable &&
        needsClean(cleanLCD) && raster->Extent.width==256*Scale && raster->Extent.height==192*Scale)
    {
        const bool allocated=CleanLegacyImage.Handle || Vulkan::CreateDeviceBuffer(Context,CleanLegacyImage,size,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        const VkDescriptorBufferInfo candidate {CleanLegacyImage.Handle,0,CleanLegacyImage.Size};
        auto& stack=usePane ? PaneStack : NativeStack;
        auto& resolver=usePane ? PaneResolve : NativeStackResolve;
        if (allocated && EnsureNativeStack(candidate,usePane) && resolver->BindRaster(*raster) && Hybrid->BindLegacyCandidate(candidate))
        {
            stack->RecordPlane(LayerCommand,cleanLCD,!HybridSettings.SourceBoundaryGuard);
            resolver->Record(LayerCommand,true,false,false,false,false,cleanLCD);
            settings.CleanLegacy=true;
        }
        else if (!usePane) CleanLegacyUnavailable=true;
    }
    for (u32 screen=0;screen<2;++screen)
        if (endpointScreens&(1u<<screen))
        {
            // Keep the normal probes intact until the entire frame has
            // qualified for live presentation, including across early flushes.
            const bool separate=(liveMask&(1u<<screen)) && !LiveArtworkBlocked &&
                std::any_of(std::begin(Batch->Rows),std::end(Batch->Rows),
                    [](const Row& row) { return row.Engines[0].StackOptions&LiveAffineOBJ; });
            settings.LiveAffineArtwork|=separate;
            // The clean pair stores just Engine A. RecordEndpoints indexes
            // physical LCDs, so position the range relative to that LCD.
            const bool pane=(settings.PaneScreens&(1u<<screen))!=0;
            const u32 black=pane ? PaneBlackWords-screen*Area : separate ? LiveBlackWords-screen*Area : HybridBlackWords;
            const u32 white=pane ? PaneWhiteWords-screen*Area : separate ? LiveWhiteWords-screen*Area : HybridWhiteWords;
            const auto bytes=(screen+1)*Area*sizeof(u32);
            FinalUpscale->RecordEndpoints(LayerCommand,screen,{native,black*sizeof(u32),bytes},
                {native,white*sizeof(u32),bytes},
                Hybrid->GetInfo(VulkanHybridCompositor::Black),Hybrid->GetInfo(VulkanHybridCompositor::White));
        }
    auto fallback=Hybrid->GetInfo(VulkanHybridCompositor::Black); // valid descriptor when no invocation can read it
    if (pairedFallback) fallback=FinalUpscale->GetGPUOutput(BackBuffer);
    else for (u32 screen=0;screen<2;++screen)
    {
        // Sparse dispatches use physical LCD indices in both the input
        // and output, so filtering the second LCD preserves the first.
        if (fallbackScreens&(1u<<screen))
            fallback=FinalUpscale->RecordFallbackRows(LayerCommand,input,screen,fallbackRows[screen]);
    }
    // Retain an optional clean source alongside the composited picture.
    // The latter is still required for readers without a new sprite layer.
    VkDescriptorBufferInfo clean {};
    if (live && Hybrid->CanRetainRaster() && !UnderlayUnavailable[BackBuffer] &&
        !settings.LiveAffineArtwork && !settings.DebugTint &&
        std::none_of(std::begin(Batch->Rows),std::end(Batch->Rows),[](const Row& row) {
            const auto& e=row.Engines[0];
            return (e.Blend&128u) && (e.Blend&1u) && ((e.Factors>>16)&31u);
        }))
    {
        auto& target=CaptureUnderlays[BackBuffer];
        if (target.Handle || Vulkan::CreateDeviceBuffer(Context,target,size/2,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))
            clean={target.Handle,0,target.Size};
        else
        {
            Vulkan::DestroyBuffer(Context.GetDevice(),target);
            UnderlayUnavailable[BackBuffer]=true;
        }
    }
    if (!Hybrid->Bind(*raster,fallback,{buffer.Handle,0,buffer.Size},clean.buffer ? &clean : nullptr)) return false;
    // Reuse the existing parity slots alongside the white endpoints. A
    // partially replaced scene has no complete pre-master image to retain.
    if (capture && (HybridSettings.DebugTint || !WholeSceneCaptureRows[capture->Bank].all()))
        capture.reset();
    if (capture)
    {
        capture->Master=std::any_of(std::begin(Batch->Rows),std::end(Batch->Rows),
            [](const Row& row) { return CapturePresentation::MasterActive(row.Engines[0].Brightness); });
        capture->Companion=Hybrid->CanStoreCaptureOverlay() && demand.Base[capture->Screen].all() &&
            !(demand.EndpointScreens&(1u<<capture->Screen));
    }
    const u32 retainMask=capture && capture->Companion ? 1u<<capture->Screen : 0u;
    // The pre-brightness image lives in the tail of the endpoint buffer.
    // An intervening LCD-only pass leaves that slot intact. Retire its bank
    // before either kind of write, even if later presentation fails. Bank
    // captures and CPU edits invalidate both slots independently.
    if (liveMask || retainMask) CapturePresentationBanks[BackBuffer].reset();
    Hybrid->Record(LayerCommand,settings,liveMask,previousMask,BackBuffer,
        clean.buffer ? std::optional<u32>{0u} : std::nullopt,retainMask);
    if (!SubmitLayerPresentation({buffer.Handle,0,buffer.Size},completed,previousMask)) return false;
    if (TraceRotation())
        Platform::Log(Platform::LogLevel::Info,
            "Vulkan Hybrid submitted frame=%u clean=%d lcd=%u eligibleRows=%u liveRows=%u baseRows=%u "
            "overlay=%x endpoints=%x panes=%x rect=%u,%u,%u,%u artworkPatch=%d/%d\n",
            RotationTraceFrame,bool(settings.CleanLegacy),cleanLCD,unsigned(CleanLegacyRows[cleanLCD].count()),
            unsigned(HybridLiveRows[cleanLCD].count()),unsigned(completed.Base[cleanLCD].count()),
            unsigned(completed.OverlayScreens),unsigned(completed.EndpointScreens),settings.PaneScreens,
            settings.PaneBounds[0],settings.PaneBounds[1],settings.PaneBounds[2],settings.PaneBounds[3],
            !completed.ArtworkPatch[0].Empty(),!completed.ArtworkPatch[1].Empty());
    if (capture && !(settings.PaneScreens&(1u<<capture->Screen)) && completed.ArtworkPatch[capture->Screen].Empty())
        HybridLCDCaptures[BackBuffer]=capture;
    if (live)
    {
        CapturePresentationBanks[BackBuffer]=live->Bank;
        UnderlayReady[BackBuffer]=clean.buffer!=VK_NULL_HANDLE;
        if (!LiveCaptureOverlayFrames++)
            Platform::Log(Platform::LogLevel::Info,"Vulkan scanout: live capture overlay active\n");
    }
    LiveCaptureOverlayScreens=liveMask;
    PreviousCaptureOverlayScreens=previousMask;
    HybridFallbackScreens=fallbackScreens;
    HybridEndpointScreens=endpointScreens;
    if (settings.CleanLegacy && !CleanLegacyFrames++)
        Platform::Log(Platform::LogLevel::Info,"Vulkan scanout: clean native-stack Hybrid candidate active\n");
    return true;
}

bool VulkanScanoutRenderer::EnsureNativeStack(VkDescriptorBufferInfo output, bool pane)
{
    auto& stack=pane ? PaneStack : NativeStack;
    auto& resolver=pane ? PaneResolve : NativeStackResolve;
    if (stack) return true;
    const auto native=Pass->GetOutput().buffer;
    auto upscale=std::make_unique<VulkanNativeLayerUpscale>(Context,256,192,Scale,2,FinalAlgorithm);
    auto resolve=std::make_unique<VulkanNativeLayerResolve>(Context,Scale);
    if (!upscale->Init({native,(pane ? PaneMetadataWords : HybridMetadataWords)*sizeof(u32),2*Area*sizeof(VulkanNativeLayerPixel)}) ||
        !resolve->Init(upscale->GetInfo(),{native,HybridRowsWords*sizeof(u32),FinalControlBytes},
            {native,FinalControlOffset,FinalControlBytes},output,2)) return false;
    stack=std::move(upscale);
    resolver=std::move(resolve);
    return true;
}

bool VulkanScanoutRenderer::PresentNativeStack(VkDescriptorBufferInfo input, const PresentationDemand& demand)
{
    if (!WaitForLayerPresentation() || !FinalUpscale->RenderGPU(BackBuffer,input,false,VK_NULL_HANDLE,false) || !BeginLayerPresentation()) return false;
    const auto& image=LayerImages[BackBuffer];
    const VkDescriptorBufferInfo output {image.Handle,0,image.Size};
    if (!EnsureNativeStack(output)) return false;
    NativeStackResolve->BindOutput(output);
    if (!NativeStackResolve->BindCompletedScreen(FinalUpscale->GetGPUOutput(BackBuffer))) return false;
    const auto raster=Raster().GetScaledRasterImage();
    if (!(raster ? NativeStackResolve->BindRaster(*raster) : NativeStackResolve->BindNoRaster())) return false;
    bool foreground=NativeStackForegroundRequested && NativeStackForegroundRows && raster.has_value() &&
        !NativeStackForegroundUnavailable;
    if (foreground && !NativeStack->GetForegroundInfo().buffer)
    {
        const auto native=Pass->GetOutput().buffer;
        foreground=NativeStack->InitForeground({native,NativeForegroundWords*sizeof(u32),2*Area*sizeof(u32)}) &&
            NativeStackResolve->BindForeground(NativeStack->GetForegroundInfo());
        NativeStackForegroundUnavailable=!foreground;
    }
    NativeStack->Record(LayerCommand,!NativeStackGuard,foreground);
    NativeStackResolve->Record(LayerCommand,false,true,NativeStackExact,foreground,SourceDiagnostic!=0);
    if (!SubmitLayerPresentation(output,demand)) return false;
    NativeStackProductsSlot=BackBuffer;
    if (foreground) ++NativeStackForegroundFrames;
    return true;
}

void VulkanScanoutRenderer::PrepareCaptureDisplay()
{
    // Direct display consumes the previous bank in scanout. Only a
    // complete new producer can publish a replacement at frame end.
    const auto previous=std::exchange(CaptureDisplayBanks,{});
    if (!RetainBitmapLCD || !Ready[BackBuffer] || !Presentation || !FinalRequested ||
        FinalFailed || Scale!=FinalScale) return;
    const auto& first=Batch->Rows[0];
    const u32 screen=first.MainLCD, sub=screen^1u;
    const u32 bank=(first.Engines[0].Display>>18)&3u;
    const bool writing=CaptureDisplayRows.all();
    if (!writing && !DisplayImages[bank].Valid.all() &&
        !HybridLCDCaptures[0] && !HybridLCDCaptures[1]) return;
    bool hasOverlay=false;
    bool direct=RetainedLCDRows[screen].Full();
    for (u32 y=0;y<192;++y)
    {
        const auto& row=Batch->Rows[y];
        const auto& a=row.Engines[0];
        if (row.Y!=y || row.MainLCD!=screen || a.Mode!=2 || ((a.Display>>18)&3u)!=bank ||
            row.CaptureWidth!=(writing ? 256u : 0u)) return;
        if (!writing)
        {
            direct &= row.EnhancedAux==3u && !CapturePresentation::MasterActive(a.Brightness);
            continue;
        }
        if (row.CaptureControl!=first.CaptureControl || !(a.StackOptions&CaptureEndpoints)) return;
        hasOverlay|=(a.Layers&14u) || ((a.Layers&16u) && a.OBJCount);
    }
    const VkDeviceSize bytes=Area*Scale*Scale*sizeof(u32);
    std::array<VkDescriptorBufferInfo,2> restore {};
    bool applyMaster=false;
    if (!writing)
    {
        if (DisplayImages[bank].Valid.all()) CaptureDisplayBanks[screen]=bank;
        // The game can stop alternating live scenes and hold both banks.
        // Each reader must show an unchanged, complete capture. Copy only
        // to the LCD output, never into the capture used by the guest.
        for (u32 slot=0;slot<2;++slot)
        {
            const auto& source=HybridLCDCaptures[slot];
            if (!source || source->Master || !WholeSceneCaptureRows[source->Bank].all()) continue;
            const VkDescriptorBufferInfo src {LayerImages[slot].Handle,source->Screen*bytes,bytes};
            if (direct && source->Bank==bank) restore[screen]=src;
            if (CanRestoreCaptureLCD(sub,source->Bank)) restore[sub]=src;
        }
    }
    else if (previous[sub] && previous[sub]!=bank && DisplayImages[*previous[sub]].Valid.all() &&
             CanRestoreCaptureLCD(sub,*previous[sub],true))
    {
        restore[sub]={DisplayImages[*previous[sub]].Pixels.Handle,0,bytes};
        applyMaster=std::any_of(std::begin(Batch->Rows),std::end(Batch->Rows),
            [](const Row& row) { return CapturePresentation::MasterActive(row.Engines[1].Brightness); });
    }
    const bool copying=restore[0].buffer || restore[1].buffer;
    if (!hasOverlay && !copying) return;
    auto& image=DisplayImages[bank];
    if ((hasOverlay || applyMaster) && !EnsureCaptureOverlay(true)) return;
    if (hasOverlay && (!EnsureFinalUpscale() ||
        (!image.Pixels.Handle && !Vulkan::CreateDeviceBuffer(Context,image.Pixels,bytes,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) ||
        !FinalUpscale->Wait())) return;
    if (!BeginLayerPresentation(false)) return;
    if (applyMaster)
    {
        const VkDescriptorBufferInfo lcd {Presentation->GetOutput().buffer,(2*BackBuffer+sub)*bytes,bytes};
        EndpointOverlay->RestoreLCD(LayerCommand,sub,restore[sub],lcd);
    }
    else if (copying)
    {
        const VkMemoryBarrier ready {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
            VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT};
        vkCmdPipelineBarrier(LayerCommand,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&ready,0,nullptr,0,nullptr);
        for (u32 lcd=0;lcd<2;++lcd)
        {
            if (!restore[lcd].buffer) continue;
            const VkBufferCopy copy {restore[lcd].offset,(2*BackBuffer+lcd)*bytes,bytes};
            vkCmdCopyBuffer(LayerCommand,restore[lcd].buffer,Presentation->GetOutput().buffer,1,&copy);
        }
        const VkMemoryBarrier visible {VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
            VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT};
        vkCmdPipelineBarrier(LayerCommand,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            0,1,&visible,0,nullptr,0,nullptr);
    }
    if (hasOverlay)
        EndpointOverlay->Record(LayerCommand,{image.Pixels.Handle,0,bytes},1u<<screen,0,
                                FinalUpscale.get(),Pass->GetOutput().buffer,first.CaptureControl|0x80000000u);
    if (SubmitLayerCommands())
    {
        if (hasOverlay)
        {
            image.Reset(true);
            CaptureDisplayBanks[screen]=bank;
        }
        if (writing && restore[sub].buffer) CaptureDisplayBanks[sub]=previous[sub];
    }
}

void VulkanScanoutRenderer::PrepareCrossfade()
{
    const auto& first = Batch->Rows[0];
    const u32 screen = first.MainLCD, bank = (first.Engines[0].Display >> 18) & 3u;
    const bool retained = first.EnhancedAux == 3;
    if (!CrossfadeRowsValid || !Ready[BackBuffer] || !RetainBitmapLCD || !FinalRequested ||
        FinalFailed || Scale != FinalScale || !Presentation ||
        !std::all_of(std::begin(Batch->Rows),std::end(Batch->Rows),[&](const Row& row) {
            const auto& engine = row.Engines[0];
            return row.MainLCD == screen && engine.Mode == 2 && !CapturePresentation::MasterActive(engine.Brightness) &&
                ((engine.Display >> 18) & 3u) == bank && row.EnhancedAux == (retained ? 3u : 0u);
        }))
    {
        if (Crossfade.Displaying()) Crossfade.Reset();
        return;
    }
    if (retained) return Crossfade.Displayed(bank,screen);
    if (!Crossfade.Armed()) return Crossfade.Reset();
    auto plan = Crossfade.Observe(bank,screen,[&](int y) { return Batch->Rows[y].Aux; },
                                  GPU.NDS.MainRAM,GPU.NDS.MainRAMMask + 1);
    if (!plan) return;
    const auto lcd = Presentation->GetOutput();
    if (plan->First && (!CrossfadePass->PrepareImages(lcd,Scale) ||
                        !EnsureFinalUpscale() || !FinalUpscale->Wait())) return Crossfade.Reset();
    if (!BeginLayerPresentation(false)) return Crossfade.Reset();
    VkDescriptorBufferInfo filtered {};
    if (plan->First)
    {
        std::vector<u32> pixels(Area);
        Crossfade.WriteBitmap(pixels.data(),true);
        filtered = FinalUpscale->RecordBitmap(LayerCommand,screen,pixels.data());
    }
    CrossfadePass->Record(LayerCommand,2*BackBuffer+screen,Scale,lcd.buffer,filtered,*plan);
    if (!SubmitLayerCommands()) return Crossfade.Reset();
    for (auto& half : RetainedLCDRows[screen].Halves) half.set();
}

void VulkanScanoutRenderer::PreparePresentation()
{
    if (PresentationPrepared) return;
    PresentationPrepared=true;
    PrepareCaptureDisplay();
    if (Crossfade.Watching()) PrepareCrossfade();
    const auto white=PlanFlatCaptureBrightnessRelease();
    PrepareScaledPresentation();
    PresentWhiteEndpoint(white);
    // Expanded view reads DisplayOutput before the buffer swap. Resolve
    // the movie here so it never samples the previous use of this slot.
    if (Movies)
    {
        Movies->Ready[BackBuffer] = false;
        if (Ready[BackBuffer] && Movies->HasPixels())
        {
            u32 scale;
            const auto base = DisplayOutput(BackBuffer, scale);
            const VkDescriptorBufferInfo mask {Pass->GetOutput().buffer,MovieMaskWords*sizeof(u32),2*Area*sizeof(u32)};
            Movies->Ready[BackBuffer] = scale == Movies->Scale && Movies->Render(BackBuffer,base,GPU.NDS.NumFrames,mask);
        }
        // Never present a skipped base if the movie scaler couldn't run.
        if (!Movies->Ready[BackBuffer] && (OpaqueMovieRows[0].all() || OpaqueMovieRows[1].all()))
        {
            OpaqueMovieRows = {};
            PrepareScaledPresentation();
        }
    }
}

bool VulkanScanoutRenderer::EnsureFinalUpscale()
{
    const auto buffer=Pass->GetOutput().buffer;
    if (!FinalUpscale)
    {
        const auto initUpscale=[&](RendererSettings::GLScaleAlgorithm algorithm) {
            auto upscale=std::make_unique<VulkanFinalUpscale>(Context,FinalScale);
            if (!upscale->Init(algorithm,{buffer,FinalControlOffset,FinalControlBytes},
                    VulkanFinalUpscale::LCDEncoding::ExpandShiftedRGB6)) return false;
            FinalUpscale = std::move(upscale);
            return true;
        };
        if (!initUpscale(FinalAlgorithm) && FinalAlgorithm!=RendererSettings::GLScaleAlgorithm::Spline36 &&
            initUpscale(RendererSettings::GLScaleAlgorithm::Spline36))
            Platform::Log(Platform::LogLevel::Warn,"Vulkan scanout: selected screen scaler unavailable, using Spline36\n");
    }
    return FinalUpscale!=nullptr;
}

void VulkanScanoutRenderer::PrepareScaledPresentation()
{
    FinalReady[BackBuffer] = false;
    LayerReady[BackBuffer] = false;
    HybridFallbackScreens=HybridEndpointScreens=FinalFilterScreens=0;
    LiveCaptureOverlayScreens=PreviousCaptureOverlayScreens=0;
    if (Ready[BackBuffer] && FinalRequested && !FinalFailed)
    {
        auto demand=GetPresentationDemand();
        if (Movies && Movies->HasPixels() && Scale == FinalScale && !Wide && !NativeStackRequested &&
            !HybridLiveRows[0].any() && !HybridLiveRows[1].any())
        {
            for (unsigned lcd = 0; lcd < 2; ++lcd)
                if (OpaqueMovieRows[lcd].all())
                    demand.Base[lcd].reset();
        }
        const u32 baseScreens=u32(demand.Base[0].any())|(u32(demand.Base[1].any())<<1u);
        if (!baseScreens)
        {
            // If all replacements already live in scanout's LCD buffer, it
            // is the final output. Don't copy it to another pair of images.
            if (!demand.OverlayScreens && !demand.EndpointScreens && !MaskedEdgeScreens()) return;
            if (BeginLayerPresentation())
            {
                const auto& image=LayerImages[BackBuffer];
                LayerReady[BackBuffer]=SubmitLayerPresentation({image.Handle,0,image.Size},demand);
                if (LayerReady[BackBuffer]) return;
            }
        }
        const auto buffer = Pass->GetOutput().buffer;
        EnsureFinalUpscale();
        const VkDescriptorBufferInfo input {buffer, FinalInputOffset+BackBuffer*2*Area*sizeof(u32), 2*Area*sizeof(u32)};
        if (FinalUpscale && !LayerPresentationFailed &&
            (NativeStackRequested || (HybridRequested && (HybridLiveRows[0].any() || HybridLiveRows[1].any()))))
        {
            LayerReady[BackBuffer] = NativeStackRequested ? PresentNativeStack(input,demand) : PresentHybrid(input,demand);
            if (LayerReady[BackBuffer]) return;
            LayerPresentationFailed=true;
            Platform::Log(Platform::LogLevel::Warn, "Vulkan scanout: layer reconstruction unavailable\n");
        }
        const u32 retainedScreen=RetainedLCD(0).buffer ? 0 : 1;
        const auto retained=RetainedLCD(retainedScreen);
        // If the late writers cover an entire LCD, the other LCD still sees
        // its full native filter footprint, including rows that are patched.
        const u32 omittedLCD=retained.buffer ? retainedScreen : baseScreens==1u ? 1u : baseScreens==2u ? 0u : 2u;
        FinalReady[BackBuffer] = FinalUpscale && FinalUpscale->RenderGPU(BackBuffer,input,false,VK_NULL_HANDLE,true,
            retained,omittedLCD);
        const u32 retainedAlreadyCopied=retained.buffer ? 1u<<retainedScreen : 0;
        const u32 retainedScreens=u32(RetainedLCDRows[0].Any())|(u32(RetainedLCDRows[1].Any())<<1u);
        const bool retainedRows=(retainedScreens&~retainedAlreadyCopied)!=0;
        const bool fragmentedCurrent=FragmentedRows[0].Current.any() || FragmentedRows[1].Current.any();
        if (FinalReady[BackBuffer] && Scale==FinalScale &&
            (retainedRows || demand.OverlayScreens || demand.EndpointScreens || (ArtworkScreens()&~demand.SuppressedArtwork) || MaskedEdgeScreens() || fragmentedCurrent))
            FinalReady[BackBuffer]=BeginLayerPresentation(false) &&
                SubmitLayerPresentation(FinalUpscale->GetGPUOutput(BackBuffer),demand,retainedAlreadyCopied);
        if (!FinalReady[BackBuffer])
        {
            FinalFailed = true;
            Platform::Log(Platform::LogLevel::Warn, "Vulkan scanout: final screen upscale unavailable\n");
        }
        else FinalFilterScreens=3u & ~(1u<<omittedLCD);
    }
}

void VulkanScanoutRenderer::SwapBuffers()
{
    Flush();
    PublishPendingCaptures();
    FinishOrdinaryLayers();
    FinishFilteredCapture();
    PreparePresentation();
    PrepareWidePresentation();
    Renderer::SwapBuffers();
    FrameRowsSubmitted = false;
    // The next frame may never allocate a capture. Keep the completed
    // products for readback, but collect its LCD rows from scratch.
    ResetOrdinaryFrame();
    WidePrepared=false;
    PresentationPrepared=false;
    HybridLiveRows={};
    IdentityOBJRows.reset();
    LiveCaptureOverlayRows.reset();
    LiveArtworkBlocked=false;
    HybridLiveRasterRevision=0;
    HybridLiveRasterChanged=false;
    CleanLegacyRows={};
    NativeStackForegroundRows=false;
    RetainedLCDRows={};
    ArtworkRows={};
    ArtworkFootprints={};
    SpriteFootprints={};
    ForegroundPanes={};
    ReconstructedArtworkScreens=0;
    ArtworkNeedsGeometryScreens=RequiredArtworkScreens=0;
    MaskedEdgeRows={};
    MaskedEdgeCandidates=0;
    MaskedBackgroundCandidates=0;
    FragmentedRows={};
    CaptureOverlayModes={};
    CaptureOverlayRows={};
    CaptureEndpointRows={};
    CaptureDisplayRows.reset();
}
void VulkanScanoutRenderer::AllocCapture(u32 bank,u32 start,u32 size)
{
    PublishPendingCaptures(0xFu << (bank * 4));
    if (CrossfadePass && RetainBitmapLCD) Crossfade.Capture(bank,start,size,GPU.CaptureCnt);
    Flush();
    for (auto& source:CapturePresentationBanks)
        if (source==bank) source.reset();
    for (auto& source:HybridLCDCaptures)
        if (source && source->Bank==bank) source.reset();
    for (size_t slot=0;slot<CopiedBanks.size();++slot)
    {
        const auto& record=CopiedCaptures.Get(slot);
        if (CopiedBanks[slot]!=bank || !record.Generation) continue;
        // A completed opaque capture was copied into RAM and its bank is
        // about to be overwritten. Preserve only an intact enhanced image.
        auto& saved=SavedCopies[slot];
        const VkDeviceSize stride=Scale*Scale*sizeof(u32);
        const VkDeviceSize bytes=Area*stride;
        constexpr u32 chunks=CaptureCopyTracker::ImageBytes/256;
        const auto& valid=EnhancedChunks[bank];
        if (RetainEnhancedCapture && (valid<<(valid.size()-chunks)).count()==chunks &&
            CaptureCopyTracker::IsOpaque(record.Bytes.data()) &&
            (saved.Buffer.Handle || Vulkan::CreateDeviceBuffer(Context,saved.Buffer,bytes,
                VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT)))
        {
            saved.SourceBank=bank;
            saved.Pending={(CaptureBase+bank*BankBytes/2)*stride,0,bytes};
            CopiedBanks[slot]=SavedBank;
        }
        else CopiedCaptures.Invalidate(slot);
    }
    ActiveCaptureBank=bank;
    RemapReadbacks[bank]<<=1;
    CaptureDisplayRows.reset();
    FilteredCaptureRows=0;
    ResetOrdinaryFrame();
    TrackCaptureWrites[bank]=false;
    if (DisplayCaptureLayout{bank,start,size}.BlockMask()&7u)
    {
        WholeSceneCaptureRows[bank].reset();
        NativeWhiteCaptureBanks.reset(bank);
        for (auto& source:WhiteReleaseCarry)
            if (source==bank) source.reset();
        PrecisionCaptureRows[bank].reset();
        ResolvedCaptureRows[bank].reset();
    }
    if (Wide) Wide->BeginCapture(bank,start,size);
}

void VulkanScanoutRenderer::PublishCaptureBank(u32 bank, u32 offset, u32 writeBytes)
{
    if (bank>=4 || DirtyChunks[bank].none()) return;
    // Capture owns complete 256-byte chunks. Until a store reaches one,
    // leave those rows on the device. A partial hit must publish first so
    // the store preserves the other bytes. Unknown or wrapped spans drain.
    if (writeBytes && offset<BankBytes && writeBytes<=BankBytes-offset)
    {
        const u32 last=(offset+writeBytes-1)/256;
        u32 chunk=offset/256;
        while (chunk<=last && !DirtyChunks[bank][chunk]) ++chunk;
        if (chunk>last) return;
    }
    Flush();
    // Any publication reuses the single host buffer. Retire its producer
    // before reading it or letting another bank overwrite it.
    const auto staged=StagedCapture;
    StagedCapture={};
    if (staged.size) Require(Pass->Wait(), "Vulkan capture staging wait failed");
    if (!HostCapture.Handle)
        Require(Vulkan::CreateHostBuffer(Context,HostCapture,BankBytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT,VK_MEMORY_PROPERTY_HOST_CACHED_BIT),
                "Vulkan guest capture staging allocation failed");
    for (unsigned first=0;first<512;) {
        if (!DirtyChunks[bank][first]) { ++first; continue; }
        unsigned end=first+1;
        while(end<512 && DirtyChunks[bank][end]) ++end;
        const u32 offset=first*256, bytes=(end-first)*256;
        const u32 source=CaptureBase*4+bank*BankBytes+offset;
        if (staged.srcOffset==source && staged.size==bytes)
            ++CaptureStageHits;
        else
            Require(Vulkan::ReadbackBuffer(Context,Pass->OutputBuffer(),HostCapture,source,bytes),
                    "Vulkan packed capture readback failed");
        std::memcpy(GPU.VRAM[bank]+offset,HostCapture.Mapped,bytes);
        for (unsigned i=first;i<end;++i) GPU.VRAMDirty[bank][i/2]=true;
        ++CaptureDownloads;
        first=end;
    }
    DirtyChunks[bank].reset();
    PendingCaptureBlocks &= ~(0xFu << (bank * 4));
}

void VulkanScanoutRenderer::SyncVRAMCapture(u32 bank,u32 start,u32 size,bool complete,bool invalidate,CaptureSync reason)
{
    PublishCaptureBank(bank);
    if (bank<4) Crossfade.OnSync(bank,start,size,complete,invalidate,reason,GPU.VRAM[bank]);
    if (Wide && invalidate) Wide->InvalidateCapture(bank,DisplayCaptureLayout{bank,start,size}.BlockMask());
    // The core may mark this allocation synced or invalidate it after a mid-frame access.
    if (!complete && GPU.CaptureEnable) TrackCaptureWrites[bank]=true;
}
void VulkanScanoutRenderer::NotifyVRAMWrite(u32 bank,u32 offset,u32 bytes,bool changed)
{
    if (changed) Fragmentation.RecordWrite(bank,offset,bytes);
    if (Movies) Movies->Detector.Write(GPU,bank,offset,bytes);
    if (Wide) Wide->VRAMWrite(bank,offset,bytes);
    if (bank>=4 || !changed || !bytes) return;
    if (offset<Area*sizeof(u16))
    {
        for (auto& source:CapturePresentationBanks)
            if (source==bank) source.reset();
        for (auto& source:HybridLCDCaptures)
            if (source && source->Bank==bank) source.reset();
        DisplayImages[bank].Write(offset,bytes);
        for (auto& source:CaptureDisplayBanks)
            if (source==bank) source.reset();
        if (ActiveCaptureBank==bank) CaptureDisplayRows.reset();
        WholeSceneCaptureRows[bank].reset();
        NativeWhiteCaptureBanks.reset(bank);
        for (auto& source:WhiteReleaseCarry)
            if (source==bank) source.reset();
    }
    if (FilteredCaptureRows && bank==DisplayCaptureLayout::Decode(FilteredCaptureControl).Bank)
        FilteredCaptureRows=0;
    if (OrdinaryCaptureBanks&(1u<<bank)) OrdinaryCaptureSafe=false;
    if (!NativeCapturePrecision && !RetainEnhancedCapture) return;
    const auto first=offset/256;
    const auto last=((offset+bytes-1)&(BankBytes-1))/256;
    const bool overlap=BatchWrites[bank][first] || BatchWrites[bank][last];
    const bool queued=BatchWrites[bank].any();
    const bool precision=NativeCapturePrecision && offset<Area*sizeof(u16) &&
        (queued || PrecisionCaptureRows[bank].any());
    const bool enhanced=RetainEnhancedCapture &&
        (overlap || EnhancedChunks[bank][first] || EnhancedChunks[bank][last]);
    if (!precision && !enhanced) return;

    // LCDC display and feedback inputs are latched per row. A mapping
    // change flushes the batch, so BG/OBJ cannot be sampling this bank's
    // live chunk mask. Keep nonoverlapping capture writes queued, but
    // don't let an earlier row revalidate the image when Flush runs.
    if ((GPU.VRAMMap_LCDC&(1u<<bank)) && !overlap && bytes<=4 &&
        offset+bytes<=BankBytes && queued)
    {
        if (offset<Area*sizeof(u16)) FirstValidCaptureLine[bank]=Last+1;
    }
    else Flush();
    if (precision)
    {
        PrecisionCaptureRows[bank].reset();
        ResolvedCaptureRows[bank].reset();
    }
    if (enhanced)
    {
        EnhancedChunks[bank].reset(first);
        EnhancedChunks[bank].reset(last);
    }
}

void VulkanScanoutRenderer::NotifyCaptureBankMapping(u32 bank,u8 control)
{
    if (bank<4 && (FilteredCaptureBankMask&(1u<<bank))) FilteredCaptureRows=0;
    if (bank<4 && (OrdinaryCaptureBanks&(1u<<bank))) OrdinaryCaptureSafe=false;
    if (bank<4)
    {
        Flush();
        if (DirtyChunks[bank].any()) RemapReadbacks[bank]|=1;
        PublishCaptureBank(bank);
        TrackCaptureWrites[bank]=true;
    }
    CopiedCaptures.InvalidateVRAMLinks();
    if (Wide) Wide->BankMapping(bank,control);
    if (Movies) Movies->Detector.BankMapping(bank);
}

void VulkanScanoutRenderer::NotifyDMA9Copy(u32 source,u32 destination,u32 bytes)
{
    if (Wide) Wide->ObserveCopyDMA(source,destination,bytes);
    if (!RetainEnhancedCapture) return;
    const auto copy=GPU.ObserveCaptureCopy(CopiedCaptures,source,destination,bytes);
    if (!copy || EnhancedChunks[copy->Bank].none() ||
        !CaptureCopyTracker::MatchesBank(copy->Data,GPU.VRAM[copy->Bank])) return;
    CopiedBanks[CopiedCaptures.Store(copy->RAMOffset,copy->Data)]=copy->Bank;
}
void VulkanScanoutRenderer::PreSavestate()
{
    Flush();
    for (u32 bank=0;bank<4;++bank) PublishCaptureBank(bank);
}
bool VulkanScanoutRenderer::RetainCheckpointCapture()
{
    CheckpointChunks = {};
    if (!RetainEnhancedCapture) return false;
    Flush();
    if (std::none_of(EnhancedChunks.begin(),EnhancedChunks.end(),[](const auto& bank) { return bank.any(); }))
        return false;
    const VkDeviceSize offset=CaptureBase*Scale*Scale*sizeof(u32);
    const VkDeviceSize size=4*BankBytes/sizeof(u16)*Scale*Scale*sizeof(u32);
    if (!CheckpointCapture.Handle &&
        !Vulkan::CreateDeviceBuffer(Context,CheckpointCapture,size,
                                    VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT))
        return false;
    if (!Vulkan::CopyDeviceBuffer(Context,Presentation->OutputBuffer(),CheckpointCapture,{offset,0,size}))
        return false;
    CheckpointChunks=EnhancedChunks;
    return true;
}

void VulkanScanoutRenderer::RestoreCheckpointCapture()
{
    if (!RetainEnhancedCapture ||
        std::none_of(CheckpointChunks.begin(),CheckpointChunks.end(),[](const auto& bank) { return bank.any(); }))
        return;
    const VkDeviceSize offset=CaptureBase*Scale*Scale*sizeof(u32);
    if (Vulkan::CopyDeviceBuffer(Context,CheckpointCapture,Presentation->OutputBuffer(),{0,offset,CheckpointCapture.Size}))
        EnhancedChunks=CheckpointChunks;
}

void VulkanScanoutRenderer::PostSavestate(SavestateBoundary boundary)
{
    if (boundary==SavestateBoundary::Save) {
        if (Wide && FrameRowsSubmitted) Wide->MarkScanoutPrefix();
    } else {
        const auto checkpoint=CheckpointChunks;
        const auto displayed=Ready;
        const u32 drawSlot=BackBuffer;
        ResetScanout(boundary==SavestateBoundary::Load);
        // LCD buffers are renderer state, outside the savestate. Keep the
        // scanned prefix so a mid-frame load continues into the same slot.
        BackBuffer=drawSlot;
        Ready=displayed;
        if (boundary==SavestateBoundary::Load) {
            // The frontend verifies the state digest before restoring these products.
            CheckpointChunks=checkpoint;
            TrackCaptureWrites.fill(true);
            // Renderer-owned OBJ prefetch is discarded by Reset. Rebuild the
            // first row for an end-of-frame checkpoint before scanout resumes.
            if (GPU.VCount>=192) DrawSprites(0);
            Start3DRendering();
        }
    }
}

u64 VulkanScanoutRenderer::RasterReadbackCopies() const
{
    return static_cast<const VulkanRenderer3D&>(*Rend3D).GetRasterFrameStats().ReadbackCopies;
}

u64 VulkanScanoutRenderer::GetArtworkReconstructionCount() const
{
    return ArtworkCache ? ArtworkCache->GetReconstructionCount() : 0;
}

u64 VulkanScanoutRenderer::GetBackgroundReconstructionCount() const
{
    return BackgroundCache ? BackgroundCache->GetReconstructionCount() : 0;
}

bool VulkanScanoutRenderer::ReadLCD(VulkanScanoutPass& pass, u32 area, void** top, void** bottom)
{
    const unsigned slot=BackBuffer^1;
    if (!Ready[slot]) return false;
    const size_t bytes=2*area*sizeof(u32);
    if (HostLCD.Size < bytes) Vulkan::DestroyBuffer(Context.GetDevice(),HostLCD);
    if (!HostLCD.Handle && !Vulkan::CreateHostBuffer(Context,HostLCD,bytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                                         VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) return false;
    if (!Vulkan::ReadbackBuffer(Context,pass.OutputBuffer(),HostLCD,slot*2*area*4,2*area*4)) return false;
    *top=HostLCD.Mapped;
    *bottom=static_cast<u32*>(HostLCD.Mapped)+area;
    ++LCDDownloads;
    return true;
}

bool VulkanScanoutRenderer::GetFramebuffers(void** top, void** bottom)
{
    return ReadLCD(*Pass, Area, top, bottom);
}

bool VulkanScanoutRenderer::GetPresentationFramebuffers(void** top, void** bottom, int& width, int& height)
{
    if (Wide && Wide->Ready(BackBuffer^1)) return Wide->GetFramebuffers(BackBuffer^1,top,bottom,width,height);
    if (Movies && Movies->Ready[BackBuffer^1])
    {
        width=256*Movies->Scale;
        height=192*Movies->Scale;
        return Movies->Readback(BackBuffer^1,top,bottom);
    }
    if (FinalReady[BackBuffer^1])
    {
        width=FinalUpscale->GetWidth();
        height=FinalUpscale->GetHeight();
        return FinalUpscale->GetFramebuffers(BackBuffer^1,top,bottom);
    }
    if (LayerReady[BackBuffer^1])
    {
        width=256*Scale;
        height=192*Scale;
        const auto& image=LayerImages[BackBuffer^1];
        if (HostLCD.Size<image.Size) Vulkan::DestroyBuffer(Context.GetDevice(),HostLCD);
        if (!HostLCD.Handle && !Vulkan::CreateHostBuffer(Context,HostLCD,image.Size,VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) return false;
        if (!Vulkan::ReadbackBuffer(Context,image,HostLCD)) return false;
        *top=HostLCD.Mapped;
        *bottom=static_cast<u32*>(HostLCD.Mapped)+width*height;
        ++LCDDownloads;
        return true;
    }
    width=256*Scale;
    height=192*Scale;
    return ReadLCD(Presentation ? *Presentation : *Pass, Area*Scale*Scale, top, bottom);
}

bool VulkanScanoutRenderer::ReadNativeStackView(u32 screen,u32 field,bool upscaled,int& width,int& height,
    std::vector<u32>& rgba)
{
    if (screen>=2) return false;
    const bool ordinary=OrdinaryLayers && OrdinaryProductsSlot==int(BackBuffer^1) && (OrdinaryProductsMask&(1u<<screen));
    if (!ordinary && (!NativeStack || NativeStackProductsSlot!=int(BackBuffer^1))) return false;
    const u32 scale=upscaled ? Scale : 1;
    const u32 pixels=Area*scale*scale;
    const u32 fields=upscaled ? sizeof(VulkanReconstructedLayerPixel)/sizeof(u32) :
        sizeof(VulkanNativeLayerPixel)/sizeof(u32);
    const VkDeviceSize bytes=VkDeviceSize(pixels)*fields*sizeof(u32);
    const auto view=upscaled ? (ordinary ? OrdinaryLayers->GetInfo() : NativeStack->GetInfo()) : Pass->GetOutput();
    const auto nativeBase=(ordinary ? OrdinaryLayerWords : HybridMetadataWords)*sizeof(u32);
    const VkDeviceSize offset=view.offset+(upscaled ? 0 : nativeBase)+screen*bytes;
    Vulkan::Buffer staging;
    if (!Vulkan::CreateHostBuffer(Context,staging,bytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) return false;
    const Vulkan::Buffer source {view.buffer,VK_NULL_HANDLE,view.offset+view.range};
    const bool read=Vulkan::ReadbackBuffer(Context,source,staging,offset,bytes);
    if (read)
    {
        width=256*scale;
        height=192*scale;
        rgba.resize(pixels);
        const auto* words=static_cast<const u32*>(staging.Mapped);
        for (u32 p=0;p<pixels;++p)
        {
            const u32 value=words[p*fields+field];
            rgba[p]=field==2 ? DecodeNativeLayerMeta(value) : field==3 ? DecodeNativeLayerCoverage(value) : value;
        }
    }
    Vulkan::DestroyBuffer(Context.GetDevice(),staging);
    return read;
}

bool VulkanScanoutRenderer::ReadWholeScene2DDebugView(int screen, WholeScene2DDebugView view, int& width,
                                                     int& height, std::vector<u32>& rgba, std::string* status,
                                                     WholeScene2DDebugReadContext* context)
{
    if (view==WholeScene2DDebugView::Expanded3D)
        return Raster().ReadExpandedRasterRGBA(width,height,rgba);
    if (screen==0 && view==WholeScene2DDebugView::Direct3D)
        return Raster().ReadRasterRGBA(width,height,rgba);
    u32 field=0;
    bool upscaled=false;
    switch (view)
    {
    case WholeScene2DDebugView::NativeTopColor: break;
    case WholeScene2DDebugView::NativeSecondColor: field=1; break;
    case WholeScene2DDebugView::NativeMeta: field=2; break;
    case WholeScene2DDebugView::UpscaledTopColor: upscaled=true; break;
    case WholeScene2DDebugView::UpscaledSecondColor: upscaled=true; field=1; break;
    case WholeScene2DDebugView::UpscaledMeta: upscaled=true; field=2; break;
    case WholeScene2DDebugView::UpscaledCoverage: upscaled=true; field=3; break;
    default: field=4; break;
    }
    if (field<4)
    {
        const bool read=ReadNativeStackView(u32(screen),field,upscaled,width,height,rgba);
        if (status) *status=read ? "Completed Vulkan scanout Native Stack operands." :
            "No completed Vulkan scanout Native Stack operands.";
        return read;
    }
    if ((view==WholeScene2DDebugView::FinalUpscaleInputTop || view==WholeScene2DDebugView::FinalUpscaleInputBottom) &&
        (FinalReady[BackBuffer^1] || LayerReady[BackBuffer^1]))
    {
        const u32 lcd=view==WholeScene2DDebugView::FinalUpscaleInputTop ? 0u : 1u;
        const auto offset=FinalInputOffset+((BackBuffer^1)*2+lcd)*Area*sizeof(u32);
        Vulkan::Buffer staging;
        if (!Vulkan::CreateHostBuffer(Context,staging,Area*sizeof(u32),VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) return false;
        const bool read=Vulkan::ReadbackBuffer(Context,Pass->OutputBuffer(),staging,offset,Area*sizeof(u32));
        if (read)
        {
            width=256;
            height=192;
            const auto* pixels=static_cast<const u32*>(staging.Mapped);
            rgba.resize(Area);
            std::transform(pixels,pixels+Area,rgba.begin(),[](u32 bgra) {
                return (bgra&0xff00ff00u)|((bgra&255u)<<16u)|((bgra>>16u)&255u);
            });
        }
        Vulkan::DestroyBuffer(Context.GetDevice(),staging);
        if (read) return true;
    }
    if (RetainEnhancedCapture && view>=WholeScene2DDebugView::CaptureOutput256Bank0 &&
        view<=WholeScene2DDebugView::CaptureOutput256Bank3)
    {
        const u32 bank=u32(view)-u32(WholeScene2DDebugView::CaptureOutput256Bank0);
        const auto resident=[&](const DisplayCaptureLayout& layout) {
            const u32 first=layout.RowAddress(0)/256u, chunks=layout.Width()*layout.Height()/128u;
            for (u32 chunk=0;chunk<chunks;++chunk)
                if (!EnhancedChunks[bank][(first+chunk)%512u]) return false;
            return true;
        };
        std::optional<DisplayCaptureLayout> layout;
        for (u32 block=0;block<4 && !layout;++block)
            if (const auto capture=GPU.GetCompletedCaptureLayout(bank,block); capture && resident(*capture)) layout=capture;
        // Independent renderer fixtures can feed the full surface directly
        // without the GPU's capture-allocation registers.
        if (!layout && resident({bank,0,3})) layout=DisplayCaptureLayout{bank,0,3};
        if (layout)
        {
            const u32 samples=Scale*Scale;
            const VkDeviceSize first=layout->RowAddress(0)/sizeof(u16);
            const VkDeviceSize bankOffset=(CaptureBase+bank*BankBytes/2)*samples*sizeof(u32);
            const VkDeviceSize bytes=VkDeviceSize(layout->Width())*layout->Height()*samples*sizeof(u32);
            const VkDeviceSize initial=std::min(bytes,(BankBytes/2-first)*samples*sizeof(u32));
            Vulkan::Buffer staging;
            if (!Vulkan::CreateHostBuffer(Context,staging,bytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                          VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) return false;
            const bool read=Vulkan::ReadbackBuffer(Context,Presentation->OutputBuffer(),staging,
                bankOffset+first*samples*sizeof(u32),initial) && (initial==bytes ||
                Vulkan::ReadbackBuffer(Context,Presentation->OutputBuffer(),staging,bankOffset,bytes-initial,initial));
            if (read)
            {
                width=layout->Width()*Scale;
                height=layout->Height()*Scale;
                rgba.assign(width*height,0);
                const auto* pixels=static_cast<const u32*>(staging.Mapped);
                for (u32 y=0; y<layout->Height(); ++y)
                    for (u32 x=0; x<layout->Width(); ++x)
                    {
                        for (u32 sy=0; sy<Scale; ++sy)
                            for (u32 sx=0; sx<Scale; ++sx)
                            {
                                const u32 c=pixels[(y*layout->Width()+x)*samples+sy*Scale+sx];
                                const u32 rgb=c&0x003f3f3fu;
                                rgba[(y*Scale+sy)*width+x*Scale+sx]=(rgb<<2)|((rgb>>4)&0x00030303u)|
                                                                  ((c>>24) ? 0xFF000000u : 0);
                            }
                    }
            }
            Vulkan::DestroyBuffer(Context.GetDevice(),staging);
            if (read) return true;
        }
    }
    return Renderer::ReadWholeScene2DDebugView(screen,view,width,height,rgba,status,context);
}

VkDescriptorBufferInfo VulkanScanoutRenderer::DisplayOutput(u32 slot, u32& scale) const
{
    if (Movies && Movies->Ready[slot])
    {
        scale=Movies->Scale;
        return Movies->Output(slot);
    }
    if (FinalReady[slot])
    {
        scale=FinalScale;
        return FinalUpscale->GetGPUOutput(slot);
    }
    if (LayerReady[slot])
    {
        scale=Scale;
        const auto& buffer=LayerImages[slot];
        return {buffer.Handle,0,buffer.Size};
    }
    scale=Scale;
    auto output=(Presentation ? *Presentation : *Pass).GetOutput();
    output.range=2*Area*scale*scale*sizeof(u32);
    output.offset=slot*output.range;
    return output;
}

bool VulkanScanoutRenderer::GetWindowPixels(std::vector<Vulkan::WindowPixels>& sources)
{
    const unsigned slot=BackBuffer^1;
    if (!Ready[slot]) return false;
    if (Wide && Wide->GetWindowPixels(slot,sources)) return true;
    u32 scale;
    const auto output=DisplayOutput(slot,scale);
    const u32 area=Area*scale*scale;
    for (unsigned screen=0;screen<2;++screen)
        sources.push_back({output,nullptr,256*scale,192*scale,screen*area,256*scale});
    return true;
}
Vulkan::WindowPresenter* VulkanScanoutRenderer::FindWindowPresenter(u64 window)
{
    auto it=Windows.find(window);
    return it==Windows.end() ? nullptr : it->second.get();
}
bool VulkanScanoutRenderer::AddWindowPresenter(u64 window,VkSurfaceKHR surface)
{
    auto p=std::make_unique<Vulkan::WindowPresenter>(Context);
    if (!p->Init(surface,window)) return false;
    Windows[window]=std::move(p);
    return true;
}
void VulkanScanoutRenderer::ReleaseWindowPresenter(u64 window) { Windows.erase(window); }
}
