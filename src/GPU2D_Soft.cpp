/*
    Copyright 2016-2026 melonDS team

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

#include "OBJGeometry.h"
#include "GPU_Soft.h"
#include "BitmapRowSampling.h"
#include "TiledBGSourceLayout.h"
#include "GPU_ColorOp.h"
#include "LayerCompositionRules.h"
#include "NativeCapturePresentation.h"
#include <algorithm>
#include <type_traits>

namespace melonDS
{

// A native text row and its Hybrid layer operands have the same inputs.
// Keep one result per VCOUNT, independent of LCD swap and master brightness.
struct SoftRenderer2D::TextRowCache
{
    struct Inputs
    {
        u64 BGRevision, OBJPaletteRevision;
        u32 SpriteCount, MosaicLine, MosaicX, FullPrecision;
        u16 Control[4], ScrollX[4], ScrollY[4];
        u16 Blend, Layers;
        u8 EVA, EVB, EVY, Reserved;
    };
    static_assert(std::has_unique_object_representations_v<Inputs>);
    struct Row
    {
        bool Valid = false;
        Inputs State;
        u8 Palette[1024];
        u32 Sprites[256];
        DisplayCaptureLayerPixel Layers[256];
        u32 Colors[256], Stack[512];
    };
    std::array<Row, 192> Rows;
};

struct SoftRenderer2D::OperandRowCache
{
    struct Inputs
    {
        u64 Revision;
        u32 Display, Layers, MosaicLine, MosaicWidth, FullPrecision, Centered;
        u16 Control[4], ScrollX[4], ScrollY[4];
        s32 RefX[2], RefY[2];
        s16 RotA[2], RotB[2], RotC[2], RotD[2];
    };
    static_assert(std::has_unique_object_representations_v<Inputs>);
    struct Row
    {
        bool Valid = false;
        Inputs State;
        u8 Palette[1024];
        u32 Sprites[256], OBJPriorityMask;
        DisplayCaptureLayerPixel Layers[256];
    };
    std::array<Row, 192> Rows;
};

SoftRenderer2D::SoftRenderer2D(melonDS::GPU2D& gpu2D, SoftRenderer& parent, AffineSampling affineSampling)
    : Renderer2D(gpu2D), Parent(parent), Sampling(affineSampling)
{
    // mosaic table is initialized at compile-time
}

SoftRenderer2D::~SoftRenderer2D()
{
}

void SoftRenderer2D::Reset()
{
    TextRows.reset();
    OperandRows.reset();
    memset(BGOBJLine, 0, sizeof(BGOBJLine));
    memset(WindowMask, 0, sizeof(WindowMask));
    PrimarySprites = {};
    CenteredSprites = {};
    ActiveSprites = &PrimarySprites;
    CenteredSpritesReady = false;
    RecordSpriteCaptureAddresses = false;
    CaptureLayers = nullptr;
    AffineBounds = {};
    CaptureUnwindowedLayers = false;
}

SoftRenderer2D::ColorEffect SoftRenderer2D::ResolveColorEffect(int i, u32 val1, u32 val2) const
{
    return ResolveColorEffect(val1, val2, (WindowMask[i] & 0x20) != 0);
}

SoftRenderer2D::ColorEffect SoftRenderer2D::ResolveColorEffect(u32 val1, u32 val2, bool windowEffects) const
{
    const u32 first = val1 >> 24;
    const u32 second = val2 >> 24;
    const u32 firstMask = (first & 0x80) ? 0x10 : (first & 0x40) ? 1 : first;
    const u32 secondMask = (second & 0x80) ? 0x10 : (second & 0x40) ? 1 : second;
    const u32 special = (first & 0x80) ? ((first & 0x40) ? 3 : 2) : (first & 0x40) ? 1 : 0;
    return ResolveLayerColorEffect(firstMask, secondMask, special, first & 31,
        GPU2D.BlendCnt, (GPU2D.BlendCnt >> 6) & 3, GPU2D.EVA, GPU2D.EVB, GPU2D.EVY, windowEffects);
}

u32 SoftRenderer2D::ColorComposite(int i, u32 val1, u32 val2) const
{
    const auto effect = ResolveColorEffect(i, val1, val2);
    return Apply2DColorEffect(val1, val2, effect.Mode, effect.EVA, effect.EVB);
}

void SoftRenderer2D::RecordCapture3DComposition(const u32* nativeColor)
{
    constexpr u32 placeholder = 0x5F000000;
    const u32 priority = GPU2D.BGCnt[0] & 3;
    const auto is3D = [](u32 color) { return (color & 0xC0000000) == 0x40000000; };
    for (int x = 0; x < 256; ++x)
    {
        auto& pixel = Capture3DComposition[x];
        pixel = {nativeColor[x], 0, 0};
        if (!(WindowMask[x] & 1u))
            continue;

        const auto aboveLayer = [&](u32 color)
        {
            const u32 flags = color >> 24;
            if (flags & 0x90)
                return LayerOrderKey(4, (ActiveSprites->Pixels[x] & OBJ_BGPrioMask) >> 16) < LayerOrderKey(0, priority);
            if (flags & 0x0F)
            {
                const u32 other = __builtin_ctz(flags & 0x0F);
                const u32 otherPriority = GPU2D.BGCnt[other] & 3;
                return LayerOrderKey(other, otherPriority) < LayerOrderKey(0, priority);
            }
            return false;
        };

        u32 top = BGOBJLine[x];
        u32 second = BGOBJLine[x + 256];
        if (is3D(top))
        {
            top = Under3D[x];
            second = Under3D[x + 256];
        }
        else if (is3D(second))
            second = Under3D[x];

        const bool layerOnTop = !aboveLayer(top);
        if (!layerOnTop && aboveLayer(second))
            continue;
        const auto effect = ResolveColorEffect(x, layerOnTop ? placeholder : top, layerOnTop ? top : placeholder);
        pixel = {ColorComposite(x, top, second), top,
                 effect.Pack() | (layerOnTop ? 8u : 0u) | 16u};
    }
}

void SoftRenderer2D::DrawScanline(u32 line)
{
    u32* dst = Parent.Output2D[GPU2D.Num];
    Capture3DCompositionReady = false;

    if (!GPU2D.Enabled)
    {
        // if this 2D unit is disabled in POWCNT, the output is a fixed color
        // (black for unit A, white for unit B)
        u32 fillcolor = (GPU2D.Num == 0) ? 0xFF000000 : 0xFF3F3F3F;
        for (int i = 0; i < 256; i++)
            dst[i] = fillcolor;

        return;
    }

    if (GPU2D.ForcedBlank)
    {
        // forced blank
        for (int i = 0; i < 256; i++)
            dst[i] = 0xFF3F3F3F;

        return;
    }

    const bool separatePresentation = PrepareScanlineLayers();
    // Mode 0 on Engine B has four text BGs. The cache covers the standard BG
    // palette and both OBJ palettes. Windowed rows still calculate their masks.
    if (GPU2D.Num && !(GPU2D.DispCnt & (7u | 0xE000u)) && CaptureLayers && !MovieRow.Pixels &&
        !separatePresentation && line < 192 && !UsesExtendedTextPalette())
    {
        DrawCachedTextRow(line, dst);
        return;
    }
    DrawScanline_BGOBJ(line, dst);

    if (separatePresentation && (CenteredSpritesReady || CenteredBackgroundNeeded))
    {
        // Keep Output2D[0] native for DoCapture. Only the direct LCD output
        // consumes this second line, which uses the same VRAM and OBJ snapshot.
        CenterAffineBackgrounds = true;
        if (CenteredSpritesReady)
        {
            ActiveSprites = &CenteredSprites;
            ApplySpriteMosaicX();
        }
        DrawScanline_BGOBJ(line, Parent.MainPresentationLine);
        Parent.MainDisplayLine = Parent.MainPresentationLine;
    }
}

bool SoftRenderer2D::UsesExtendedTextPalette() const
{
    if (!(GPU2D.DispCnt & (1u << 30))) return false;
    for (u32 bg = 0; bg < 4; ++bg)
        if ((GPU2D.LayerEnable & (1u << bg)) && (GPU2D.BGCnt[bg] & 0x80)) return true;
    return false;
}

void SoftRenderer2D::DrawCachedTextRow(u32 line, u32* dst)
{
    if (!TextRows) TextRows = std::make_unique<TextRowCache>();
    auto& row = TextRows->Rows[line];
    TextRowCache::Inputs inputs {};
    inputs.BGRevision = GPU.FlatBBGRevision;
    inputs.OBJPaletteRevision = GPU.FlatBOBJExtPalRevision;
    std::copy_n(GPU2D.BGCnt, 4, inputs.Control);
    std::copy_n(GPU2D.BGXPos, 4, inputs.ScrollX);
    std::copy_n(GPU2D.BGYPos, 4, inputs.ScrollY);
    inputs.Layers = GPU2D.LayerEnable;
    inputs.Blend = GPU2D.BlendCnt;
    inputs.EVA = GPU2D.EVA;
    inputs.EVB = GPU2D.EVB;
    inputs.EVY = GPU2D.EVY;
    inputs.SpriteCount = ActiveSprites->Count;
    inputs.FullPrecision = Parent.CapturePresentationFullPrecision;
    inputs.MosaicLine = GPU2D.BGMosaicLine;
    inputs.MosaicX = GPU2D.BGMosaicSize[0];
    const auto* palette = GPU.Palette + 0x400;
    // The OBJ snapshot is taken at prefetch, including any earlier VRAM/OAM
    // state. Use its actual samples even if the guest changed OBJ registers.
    if (row.Valid && !std::memcmp(&row.State, &inputs, sizeof(inputs)) &&
        !std::memcmp(row.Palette, palette, sizeof(row.Palette)) &&
        !std::memcmp(row.Sprites, ActiveSprites->Pixels, sizeof(row.Sprites)))
    {
        std::memcpy(dst, row.Colors, sizeof(row.Colors));
        std::memcpy(CaptureLayers, row.Layers, sizeof(row.Layers));
        std::memcpy(BGOBJLine, row.Stack, sizeof(row.Stack));
        std::memset(WindowMask, 0xFF, sizeof(WindowMask));
        return;
    }
    DrawScanline_BGOBJ(line, dst);
    row.State = inputs;
    std::memcpy(row.Palette, palette, sizeof(row.Palette));
    std::memcpy(row.Sprites, ActiveSprites->Pixels, sizeof(row.Sprites));
    std::memcpy(row.Colors, dst, sizeof(row.Colors));
    std::memcpy(row.Layers, CaptureLayers, sizeof(row.Layers));
    std::memcpy(row.Stack, BGOBJLine, sizeof(row.Stack));
    row.Valid = true;
}

bool SoftRenderer2D::PrepareScanlineLayers()
{
    if (GPU2D.Num == 0)
    {
        auto bgDirty = GPU.VRAMDirty_ABG.DeriveState(GPU.VRAMMap_ABG, GPU);
        GPU.MakeVRAMFlat_ABGCoherent(bgDirty);
        auto bgExtPalDirty = GPU.VRAMDirty_ABGExtPal.DeriveState(GPU.VRAMMap_ABGExtPal, GPU);
        GPU.MakeVRAMFlat_ABGExtPalCoherent(bgExtPalDirty);
        auto objExtPalDirty = GPU.VRAMDirty_AOBJExtPal.DeriveState(&GPU.VRAMMap_AOBJExtPal, GPU);
        GPU.MakeVRAMFlat_AOBJExtPalCoherent(objExtPalDirty);
    }
    else
    {
        auto bgDirty = GPU.VRAMDirty_BBG.DeriveState(GPU.VRAMMap_BBG, GPU);
        GPU.MakeVRAMFlat_BBGCoherent(bgDirty);
        auto bgExtPalDirty = GPU.VRAMDirty_BBGExtPal.DeriveState(GPU.VRAMMap_BBGExtPal, GPU);
        GPU.MakeVRAMFlat_BBGExtPalCoherent(bgExtPalDirty);
        auto objExtPalDirty = GPU.VRAMDirty_BOBJExtPal.DeriveState(&GPU.VRAMMap_BOBJExtPal, GPU);
        GPU.MakeVRAMFlat_BOBJExtPalCoherent(objExtPalDirty);
    }

    // render BG layers and sprites
    const auto sources = DisplayCaptureLayout::DecodeSources(GPU.CaptureCnt);
    const bool captureNeedsNative = Sampling == AffineSampling::PixelCentersWithNativeCapture &&
        GPU.CaptureEnable && !sources.Direct3D && sources.ReadsA();
    const bool separatePresentation = captureNeedsNative &&
        (((GPU2D.DispCnt >> 16) & 3) == 1 || Parent.CapturePresentationFullPrecision);
    CenterAffineBackgrounds = Sampling != AffineSampling::Native && !captureNeedsNative;
    CheckForAffineBackgrounds = separatePresentation;
    CenteredBackgroundNeeded = false;

    ActiveSprites = CenteredSpritesReady && !captureNeedsNative ? &CenteredSprites : &PrimarySprites;
    ApplySpriteMosaicX();
    return separatePresentation;
}

#define DoDrawBG(type, line, num, raw) \
    do \
    { \
        if ((bgCnt[num] & (1<<6)) && (GPU2D.BGMosaicSize[0] > 0)) \
            DrawBG_##type<true, raw>(line, num); \
        else \
            DrawBG_##type<false, raw>(line, num); \
    } while (false)

#define DoDrawBG_Large(line) \
    do \
    { \
        if ((bgCnt[2] & (1<<6)) && (GPU2D.BGMosaicSize[0] > 0)) \
        { \
            DrawBG_Large<true>(line); \
        } \
        else \
        { \
            DrawBG_Large<false>(line); \
        } \
    } while (false)

template<u32 bgmode, bool operandsOnly>
void SoftRenderer2D::DrawScanlineBGMode(u32 line)
{
    u32 dispCnt = GPU2D.DispCnt;
    u16* bgCnt = GPU2D.BGCnt;
    for (int i = 3; i >= 0; i--)
    {
        if ((bgCnt[3] & 0x3) == i)
        {
            if (GPU2D.LayerEnable & (1<<3))
            {
                if (bgmode >= 3)
                    DoDrawBG(Extended, line, 3, operandsOnly);
                else if (bgmode >= 1)
                    DoDrawBG(Affine, line, 3, operandsOnly);
                else
                    DoDrawBG(Text, line, 3, operandsOnly);
            }
        }
        if ((bgCnt[2] & 0x3) == i)
        {
            if (GPU2D.LayerEnable & (1<<2))
            {
                if (bgmode == 5)
                    DoDrawBG(Extended, line, 2, operandsOnly);
                else if (bgmode == 4 || bgmode == 2)
                    DoDrawBG(Affine, line, 2, operandsOnly);
                else
                    DoDrawBG(Text, line, 2, operandsOnly);
            }
        }
        if ((bgCnt[1] & 0x3) == i)
        {
            if (GPU2D.LayerEnable & (1<<1))
            {
                DoDrawBG(Text, line, 1, operandsOnly);
            }
        }
        if ((bgCnt[0] & 0x3) == i)
        {
            if (GPU2D.LayerEnable & (1<<0))
            {
                if (!GPU2D.Num && (dispCnt & 0x8))
                {
                    if constexpr (!operandsOnly) DrawBG_3D();
                }
                else
                    DoDrawBG(Text, line, 0, operandsOnly);
            }
        }
        if (!operandsOnly && (GPU2D.LayerEnable & (1<<4)) && ActiveSprites->Count)
        {
            InterleaveSprites(i);
        }

    }
}

void SoftRenderer2D::DrawScanlineBGMode6(u32 line)
{
    u32 dispCnt = GPU2D.DispCnt;
    u16* bgCnt = GPU2D.BGCnt;
    for (int i = 3; i >= 0; i--)
    {
        if ((bgCnt[2] & 0x3) == i)
        {
            if (GPU2D.LayerEnable & (1<<2))
            {
                DoDrawBG_Large(line);
            }
        }
        if ((bgCnt[0] & 0x3) == i)
        {
            if (GPU2D.LayerEnable & (1<<0))
            {
                if ((!GPU2D.Num) && (dispCnt & 0x8))
                    DrawBG_3D();
            }
        }
        if ((GPU2D.LayerEnable & (1<<4)) && ActiveSprites->Count)
        {
            InterleaveSprites(i);
        }
    }
}

void SoftRenderer2D::DrawScanlineBGMode7(u32 line)
{
    u32 dispCnt = GPU2D.DispCnt;
    u16* bgCnt = GPU2D.BGCnt;
    // mode 7 only has text-mode BG0 and BG1

    for (int i = 3; i >= 0; i--)
    {
        if ((bgCnt[1] & 0x3) == i)
        {
            if (GPU2D.LayerEnable & (1<<1))
            {
                DoDrawBG(Text, line, 1, false);
            }
        }
        if ((bgCnt[0] & 0x3) == i)
        {
            if (GPU2D.LayerEnable & (1<<0))
            {
                if (!GPU2D.Num && (dispCnt & 0x8))
                    DrawBG_3D();
                else
                    DoDrawBG(Text, line, 0, false);
            }
        }
        if ((GPU2D.LayerEnable & (1<<4)) && ActiveSprites->Count)
        {
            InterleaveSprites(i);
        }
    }
}

template<bool operandsOnly>
void SoftRenderer2D::DrawBackgroundLayers(u32 line)
{
    switch (GPU2D.DispCnt & 0x7)
    {
        case 0: DrawScanlineBGMode<0, operandsOnly>(line); break;
        case 1: DrawScanlineBGMode<1, operandsOnly>(line); break;
        case 2: DrawScanlineBGMode<2, operandsOnly>(line); break;
        case 3: DrawScanlineBGMode<3, operandsOnly>(line); break;
        case 4: DrawScanlineBGMode<4, operandsOnly>(line); break;
        case 5: DrawScanlineBGMode<5, operandsOnly>(line); break;
        case 6: if constexpr (!operandsOnly) DrawScanlineBGMode6(line); break;
        case 7: if constexpr (!operandsOnly) DrawScanlineBGMode7(line); break;
    }
}

void SoftRenderer2D::DrawScanline_BGOBJ(u32 line, u32* dst)
{
    u64 backdrop;
    if (GPU2D.Num)
        backdrop = *(u16*)&GPU.Palette[0x400];
    else
        backdrop = *(u16*)&GPU.Palette[0];

    {
        u8 r = (backdrop & 0x001F) << 1;
        u8 g = ((backdrop & 0x03E0) >> 4) | ((backdrop & 0x8000) >> 15);
        u8 b = (backdrop & 0x7C00) >> 9;

        backdrop = r | (g << 8) | (b << 16) | 0x20000000;
        backdrop |= (backdrop << 32);

        for (int i = 0; i < 256; i+=2)
            *(u64*)&BGOBJLine[i] = backdrop;
        for (int i = 256; i < 512; i+=2)
            *(u64*)&BGOBJLine[i] = 0;
    }

    if (GPU2D.DispCnt & 0xE000)
        GPU2D.CalculateWindowMask(WindowMask, ActiveSprites->Window);
    else
        memset(WindowMask, 0xFF, 256);

    CurBGXMosaicTable = MosaicTable[GPU2D.BGMosaicSize[0]].data();

    if (CaptureLayers && !ActiveSprites->Count && !GPU2D.BlendCnt && !(GPU2D.DispCnt & 0xE000) &&
        (GPU2D.Num || !(GPU2D.DispCnt & 8) || !(GPU2D.LayerEnable & 1)))
    {
        // An empty OBJ prefetch leaves every priority at zero. Open windows and
        // disabled effects make the top background sample the exact LCD color.
        static constexpr auto openRow = [] {
            std::array<DisplayCaptureLayerPixel, 256> pixels {};
            for (auto& pixel : pixels) pixel.WindowPriority = 0xFF;
            return pixels;
        }();
        std::copy(openRow.begin(), openRow.end(), CaptureLayers);
        ObservedOBJPriorityMask = 0;
        DrawBackgroundLayers<false>(line);
        std::copy_n(BGOBJLine, 256, dst);
    }
    else
    {
        RecordSpriteLayer();
        DrawBackgroundLayers<false>(line);
        for (int i = 0; i < 256; ++i)
            dst[i] = ColorComposite(i, BGOBJLine[i], BGOBJLine[256+i]);
    }

    if (MovieRow.Pixels) {
        const auto* addresses = MovieRow.Layer == 16 ? GetSpriteCaptureAddresses(line) : nullptr;
        for (unsigned x = 0; x < 256; ++x) {
            const u32 tag = BGOBJLine[x] >> 24;
            u32 control = 0;
            if (MovieRow.Layer == tag && tag != 16)
                control = MovieRow.Control;
            else if (addresses && tag == 0xd0) {
                const u32 raw = addresses[x];
                const u32 address = raw & DisplayCaptureSpritePixel::AddressMask;
                const u32 offset = (address & 0x1ffff) - MovieRow.Base;
                if ((raw & ~DisplayCaptureSpritePixel::AddressMask) == DisplayCaptureSpritePixel::Valid &&
                    SpriteCaptureMapping[(address >> 14) & (GPU2D.Num ? 7 : 15)] == (1u << MovieRow.Bank) &&
                    offset < MovieRow.Height * 512 && (offset & 511) == 2*x)
                    control = MovieRow.Control | (offset / 512 + 1);
            }
            if (MovieRow.Scanout) {
                const u32 c=BGOBJLine[x];
                MovieRow.Scanout[x]=((c>>1)&31)|((c>>4)&0x3e0)|((c>>7)&0x7c00);
            }
            MovieRow.Pixels[x] = control && !ResolveColorEffect(int(x), BGOBJLine[x], BGOBJLine[x+256]).Mode ? control : 0;
        }
    }
    if (Capture3DCompositionReady)
        RecordCapture3DComposition(dst);
}

void SoftRenderer2D::RecordSpriteLayer()
{
    // The winning OBJ sample and window permissions are independent of BG
    // decoding. Resolve once for both the native interleave and raw observers.
    ObservedOBJPriorityMask = 0;
    if (CaptureLayers)
    {
        std::fill_n(CaptureLayers, 256, DisplayCaptureLayerPixel{});
        const auto* palette = reinterpret_cast<const u16*>(GPU.Palette + (GPU2D.Num ? 0x600 : 0x200));
        const auto* extended = GPU2D.GetOBJExtPal();
        for (u32 x = 0; x < 256; ++x)
        {
            const u32 sprite = ActiveSprites->Pixels[x];
            const u32 priority = (sprite & OBJ_BGPrioMask) >> 16;
            CaptureLayers[x].WindowPriority = WindowMask[x] | (priority << 8);
            if ((GPU2D.LayerEnable & 16) && (CaptureUnwindowedLayers || (WindowMask[x] & 16)) && (sprite & OBJ_IsOpaque))
            {
                CaptureLayers[x].OBJ = ResolveSpriteColor(sprite, palette, extended);
                if (WindowMask[x] & 16) ObservedOBJPriorityMask |= 1u << priority;
            }
        }
    }

}


void SoftRenderer2D::DrawPixel(u32* dst, u16 color, u32 flag)
{
    if (CaptureUnwindowedLayers)
    {
        DrawBackgroundColor(u32(dst-BGOBJLine),PackBGOBJColor(color,flag),__builtin_ctz(flag>>24));
        return;
    }
    const u32 packed = PackBGOBJColor(color, flag);
    if (CaptureLayers)
        CaptureLayers[dst-BGOBJLine].BG[__builtin_ctz(flag>>24)] = packed;
    *(dst+256) = *dst;
    *dst = packed;
}

template<bool operandsOnly>
void SoftRenderer2D::DrawBackgroundPixel(u32 x, u16 color, u32 background)
{
    const u32 tag = 0x01000000u << background;
    if constexpr (operandsOnly)
        CaptureLayers[x].BG[background] = PackBGOBJColor(color, tag);
    else
        DrawPixel(&BGOBJLine[x], color, tag);
}

template<bool operandsOnly>
void SoftRenderer2D::DrawBackgroundColor(u32 x, u32 color, u32 background)
{
    if constexpr (operandsOnly)
    {
        CaptureLayers[x].BG[background] = color;
        return;
    }
    const bool visible = (WindowMask[x] & (1u<<background)) != 0;
    if (CaptureLayers && (CaptureUnwindowedLayers || visible)) CaptureLayers[x].BG[background] = color;
    if (!visible) return;
    BGOBJLine[x+256] = BGOBJLine[x];
    BGOBJLine[x] = color;
}

void SoftRenderer2D::DrawBG_3D()
{
    const auto sources = DisplayCaptureLayout::DecodeSources(GPU.CaptureCnt);
    Capture3DCompositionReady = Parent.ObserveCapture3DComposition && Parent.ObserveCaptureLines &&
        GPU.CaptureEnable && !sources.Direct3D && sources.UsesA();
    if (Capture3DCompositionReady)
        std::copy_n(BGOBJLine, Under3D.size(), Under3D.data());

    for (int i = 0; i < 256; i++)
    {
        u32 c = Parent.Output3D[i];

        if ((c >> 24) == 0) continue;
        DrawBackgroundColor(i,c | 0x40000000,0);
    }
}

template<bool mosaic, bool operandsOnly>
void SoftRenderer2D::DrawBG_Text(u32 line, u32 bgnum)
{
    // workaround for backgrounds missing on aarch64 with lto build
    asm volatile ("" : : : "memory");

    u16 bgcnt = GPU2D.BGCnt[bgnum];

    u32 tilesetaddr, tilemapaddr;
    u16* pal;
    u32 extpal, extpalslot;

    u16 xoff = GPU2D.BGXPos[bgnum];
    u16 yoff = GPU2D.BGYPos[bgnum];

    if (bgcnt & (1<<6))
        yoff += GPU2D.BGMosaicLine;
    else
        yoff += line;
    /*u16 yoff = GPU2D.BGYPos[bgnum] + line;

    if (bgcnt & (1<<6))
    {
        // vertical mosaic
        yoff -= GPU2D.BGMosaicY;
    }*/

    u32 widexmask = (bgcnt & (1<<14)) ? 0x100 : 0;

    extpal = (GPU2D.DispCnt & (1<<30));
    if (extpal) extpalslot = ((bgnum<2) && (bgcnt&0x2000)) ? (2+bgnum) : bgnum;

    u8* bgvram;
    u32 bgvrammask;
    GPU2D.GetBGVRAM(bgvram, bgvrammask);
    if (GPU2D.Num)
    {
        tilesetaddr = ((bgcnt & 0x003C) << 12);
        tilemapaddr = ((bgcnt & 0x1F00) << 3);

        pal = (u16*)&GPU.Palette[0x400];
    }
    else
    {
        tilesetaddr = ((GPU2D.DispCnt & 0x07000000) >> 8) + ((bgcnt & 0x003C) << 12);
        tilemapaddr = ((GPU2D.DispCnt & 0x38000000) >> 11) + ((bgcnt & 0x1F00) << 3);

        pal = (u16*)&GPU.Palette[0];
    }

    // adjust Y position in tilemap
    if (bgcnt & (1<<15))
    {
        tilemapaddr += ((yoff & 0x1F8) << 3);
        if (bgcnt & (1<<14))
            tilemapaddr += ((yoff & 0x100) << 3);
    }
    else
        tilemapaddr += ((yoff & 0xF8) << 3);

    u16 curtile;
    u16* curpal;
    u32 pixelsaddr;
    u8 color;
    u32 lastxpos;

    if (bgcnt & (1<<7))
    {
        // 256-color

        // preload shit as needed
        if ((xoff & 0x7) || mosaic)
        {
            curtile = *(u16*)&bgvram[(tilemapaddr + ((xoff & 0xF8) >> 2) + ((xoff & widexmask) << 3)) & bgvrammask];

            if (extpal) curpal = GPU2D.GetBGExtPal(extpalslot, curtile>>12);
            else        curpal = pal;

            pixelsaddr = tilesetaddr + ((curtile & 0x03FF) << 6)
                                     + (((curtile & (1<<11)) ? (7-(yoff&0x7)) : (yoff&0x7)) << 3);
        }

        if (mosaic) lastxpos = xoff;

        for (int i = 0; i < 256; i++)
        {
            u32 xpos;
            if (mosaic) xpos = xoff - CurBGXMosaicTable[i];
            else        xpos = xoff;

            if ((!mosaic && (!(xpos & 0x7))) ||
                (mosaic && ((xpos >> 3) != (lastxpos >> 3))))
            {
                // load a new tile
                curtile = *(u16*)&bgvram[(tilemapaddr + ((xpos & 0xF8) >> 2) + ((xpos & widexmask) << 3)) & bgvrammask];

                if (extpal) curpal = GPU2D.GetBGExtPal(extpalslot, curtile>>12);
                else        curpal = pal;

                pixelsaddr = tilesetaddr + ((curtile & 0x03FF) << 6)
                                         + (((curtile & (1<<11)) ? (7-(yoff&0x7)) : (yoff&0x7)) << 3);

                if (mosaic) lastxpos = xpos;
            }

            // draw pixel
            if (CaptureUnwindowedLayers || (WindowMask[i] & (1<<bgnum)))
            {
                u32 tilexoff = (curtile & (1<<10)) ? (7-(xpos&0x7)) : (xpos&0x7);
                color = bgvram[(pixelsaddr + tilexoff) & bgvrammask];

                if (color)
                    DrawBackgroundPixel<operandsOnly>(i, curpal[color], bgnum);
            }

            xoff++;
        }
    }
    else
    {
        // 16-color

        // preload shit as needed
        if ((xoff & 0x7) || mosaic)
        {
            curtile = *(u16*)&bgvram[((tilemapaddr + ((xoff & 0xF8) >> 2) + ((xoff & widexmask) << 3))) & bgvrammask];
            curpal = pal + ((curtile & 0xF000) >> 8);
            pixelsaddr = tilesetaddr + ((curtile & 0x03FF) << 5)
                                     + (((curtile & (1<<11)) ? (7-(yoff&0x7)) : (yoff&0x7)) << 2);
        }

        if (mosaic) lastxpos = xoff;

        for (int i = 0; i < 256; i++)
        {
            u32 xpos;
            if (mosaic) xpos = xoff - CurBGXMosaicTable[i];
            else        xpos = xoff;

            if ((!mosaic && (!(xpos & 0x7))) ||
                (mosaic && ((xpos >> 3) != (lastxpos >> 3))))
            {
                // load a new tile
                curtile = *(u16*)&bgvram[(tilemapaddr + ((xpos & 0xF8) >> 2) + ((xpos & widexmask) << 3)) & bgvrammask];
                curpal = pal + ((curtile & 0xF000) >> 8);
                pixelsaddr = tilesetaddr + ((curtile & 0x03FF) << 5)
                                         + (((curtile & (1<<11)) ? (7-(yoff&0x7)) : (yoff&0x7)) << 2);

                if (mosaic) lastxpos = xpos;
            }

            // draw pixel
            if (CaptureUnwindowedLayers || (WindowMask[i] & (1<<bgnum)))
            {
                u32 tilexoff = (curtile & (1<<10)) ? (7-(xpos&0x7)) : (xpos&0x7);
                if (tilexoff & 0x1)
                {
                    color = bgvram[(pixelsaddr + (tilexoff >> 1)) & bgvrammask] >> 4;
                }
                else
                {
                    color = bgvram[(pixelsaddr + (tilexoff >> 1)) & bgvrammask] & 0x0F;
                }

                if (color)
                    DrawBackgroundPixel<operandsOnly>(i, curpal[color], bgnum);
            }

            xoff++;
        }
    }
}

std::pair<s32, s32> SoftRenderer2D::AffineBGOrigin(u32 rotation, bool mosaic)
{
    s32 x = GPU2D.BGXRefInternal[rotation];
    s32 y = GPU2D.BGYRefInternal[rotation];
    if (!mosaic && (CenterAffineBackgrounds || CheckForAffineBackgrounds))
    {
        // Transform the half-pixel offset on both axes in BG 8.8 coordinates.
        const s32 offsetX = (GPU2D.BGRotA[rotation] + GPU2D.BGRotB[rotation]) >> 1;
        const s32 offsetY = (GPU2D.BGRotC[rotation] + GPU2D.BGRotD[rotation]) >> 1;
        if (CenterAffineBackgrounds)
        {
            x += offsetX;
            y += offsetY;
        }
        else if (offsetX || offsetY)
        {
            CenteredBackgroundNeeded = true;
        }
    }
    return {x, y};
}

template<bool mosaic, bool operandsOnly>
void SoftRenderer2D::DrawBG_Affine(u32 line, u32 bgnum)
{
    u16 bgcnt = GPU2D.BGCnt[bgnum];

    u32 tilesetaddr, tilemapaddr;
    u16* pal;

    u32 coordmask;
    u32 yshift;
    switch ((bgcnt >> 14) & 0x3)
    {
        case 0: coordmask = 0x07800; yshift = 7; break;
        case 1: coordmask = 0x0F800; yshift = 8; break;
        case 2: coordmask = 0x1F800; yshift = 9; break;
        case 3: coordmask = 0x3F800; yshift = 10; break;
    }

    u32 overflowmask;
    if (bgcnt & (1<<13)) overflowmask = 0;
    else                 overflowmask = ~(coordmask | 0x7FF);

    s16 rotA = GPU2D.BGRotA[bgnum-2];
    s16 rotC = GPU2D.BGRotC[bgnum-2];

    auto [rotX, rotY] = AffineBGOrigin(bgnum-2, mosaic);

    u8* bgvram;
    u32 bgvrammask;
    GPU2D.GetBGVRAM(bgvram, bgvrammask);

    if (GPU2D.Num)
    {
        tilesetaddr = ((bgcnt & 0x003C) << 12);
        tilemapaddr = ((bgcnt & 0x1F00) << 3);

        pal = (u16*)&GPU.Palette[0x400];
    }
    else
    {
        tilesetaddr = ((GPU2D.DispCnt & 0x07000000) >> 8) + ((bgcnt & 0x003C) << 12);
        tilemapaddr = ((GPU2D.DispCnt & 0x38000000) >> 11) + ((bgcnt & 0x1F00) << 3);

        pal = (u16*)&GPU.Palette[0];
    }

    u16 curtile;
    u8 color;

    yshift -= 3;

    int first = 0, end = 256;
    if (!mosaic && overflowmask && AffineBounds[bgnum - 2])
    {
        const auto& bounds = *AffineBounds[bgnum - 2];
        AffineTileBounds::Clip(rotX, rotA, bounds.Left, bounds.Right, first, end);
        AffineTileBounds::Clip(rotY, rotC, bounds.Top, bounds.Bottom, first, end);
        if (first >= end) return;
        rotX += first * rotA;
        rotY += first * rotC;
    }
    for (int i = first; i < end; i++)
    {
        if (CaptureUnwindowedLayers || (WindowMask[i] & (1<<bgnum)))
        {
            s32 finalX, finalY;
            if (mosaic)
            {
                int im = CurBGXMosaicTable[i];
                finalX = rotX - (im * rotA);
                finalY = rotY - (im * rotC);
            }
            else
            {
                finalX = rotX;
                finalY = rotY;
            }

            if ((!((finalX|finalY) & overflowmask)))
            {
                curtile = bgvram[(tilemapaddr + ((((finalY & coordmask) >> 11) << yshift) + ((finalX & coordmask) >> 11))) & bgvrammask];

                // draw pixel
                u32 tilexoff = (finalX >> 8) & 0x7;
                u32 tileyoff = (finalY >> 8) & 0x7;

                color = bgvram[(tilesetaddr + (curtile << 6) + (tileyoff << 3) + tilexoff) & bgvrammask];

                if (color)
                    DrawBackgroundPixel<operandsOnly>(i, pal[color], bgnum);
            }
        }

        rotX += rotA;
        rotY += rotC;
    }
}

template<bool mosaic, bool operandsOnly>
void SoftRenderer2D::DrawBG_Extended(u32 line, u32 bgnum)
{
    u16 bgcnt = GPU2D.BGCnt[bgnum];

    u32 tilesetaddr, tilemapaddr;
    u16* pal;
    u32 extpal;

    u8* bgvram;
    u32 bgvrammask;
    GPU2D.GetBGVRAM(bgvram, bgvrammask);

    extpal = (GPU2D.DispCnt & (1<<30));

    s16 rotA = GPU2D.BGRotA[bgnum-2];
    s16 rotC = GPU2D.BGRotC[bgnum-2];

    auto [rotX, rotY] = AffineBGOrigin(bgnum-2, mosaic);

    if (bgcnt & (1<<7))
    {
        // bitmap modes

        const auto bitmap = ExtendedBitmapLayout::Decode(bgcnt);
        const u32 xmask = (bitmap.Width << 8) - 1;
        const u32 ymask = (bitmap.Height << 8) - 1;
        const u32 yshift = bitmap.RowShift;

        u32 ofxmask, ofymask;
        if (bgcnt & (1<<13))
        {
            ofxmask = 0;
            ofymask = 0;
        }
        else
        {
            ofxmask = ~xmask;
            ofymask = ~ymask;
        }

        tilemapaddr = bitmap.MapOffset;

        if (bgcnt & (1<<2))
        {
            // direct color bitmap
            if constexpr (!mosaic)
            {
                const u32 rotation = bgnum - 2;
                if (GPU2D.Num && GPU2D.LayerEnable == (1u << bgnum) &&
                    tilemapaddr == 0 && xmask == 0xFFFF && ymask == 0xFFFF &&
                    rotA == 256 && rotC == 0 && GPU2D.BGRotB[rotation] == 0 &&
                    GPU2D.BGRotD[rotation] == 256 && GPU2D.BGXRefInternal[rotation] == 0 &&
                    GPU2D.BGYRefInternal[rotation] == static_cast<s32>(line << 8))
                {
                    const u32* row = Parent.CapturePresentationFullPrecision
                        ? Parent.FindSubCapturePresentationLine(line, true) : nullptr;
                    u32 colorMask = 0x003F3F3F;
                    if (!row)
                    {
                        row = Parent.FindSubCapturePresentationLine(line, false);
                        colorMask = 0x003E3E3E;
                    }
                    if (row)
                    {
                        for (int x = 0; x < 256; ++x)
                        {
                            if ((CaptureUnwindowedLayers || (WindowMask[x] & (1u << bgnum))) && (row[x] >> 24))
                            {
                                DrawBackgroundColor<operandsOnly>(x,(row[x] & colorMask) | (0x01000000u << bgnum),bgnum);
                            }
                        }
                        return;
                    }
                }
            }

            CaptureBitmapPages capturePages;
            const u32* copiedRow = nullptr;
            if (Parent.CapturePresentationFullPrecision)
            {
                const auto& capture = *Parent.CapturePresentation;
                if (capture.HasPrecision())
                    capturePages = FindCaptureBitmapPages(false, 1u << yshift);
                if constexpr (!mosaic)
                {
                    if (xmask == 0xFFFF && ymask == 0xFFFF && capture.HasCopiedVRAMLinks())
                    {
                        const u32 rotation = bgnum - 2;
                        const BitmapRowSampling sampling {5, 256, 256, tilemapaddr,
                            GPU2D.BGXRefInternal[rotation], GPU2D.BGYRefInternal[rotation],
                            rotA, GPU2D.BGRotB[rotation], rotC, GPU2D.BGRotD[rotation], false};
                        const int address = BitmapRowSourceAddress(sampling, bgvrammask + 1);
                        if (address >= 0)
                        {
                            const u32 base = GPU2D.Num ? 0x06200000 : 0x06000000;
                            copiedRow = capture.FindCopiedRow(base + address, bgvram + address, line);
                        }
                    }
                }
                if ((capturePages.Any || copiedRow) && !CenterAffineBackgrounds && CheckForAffineBackgrounds)
                    CenteredBackgroundNeeded = true;
            }

            u16 color;

            for (int i = 0; i < 256; i++)
            {
                if (CaptureUnwindowedLayers || (WindowMask[i] & (1<<bgnum)))
                {
                    s32 finalX, finalY;
                    if (mosaic)
                    {
                        int im = CurBGXMosaicTable[i];
                        finalX = rotX - (im * rotA);
                        finalY = rotY - (im * rotC);
                    }
                    else
                    {
                        finalX = rotX;
                        finalY = rotY;
                    }

                    if (!(finalX & ofxmask) && !(finalY & ofymask))
                    {
                        const u32 pixel = (((finalY & ymask) >> 8) << yshift) + ((finalX & xmask) >> 8);
                        const u32 address = (tilemapaddr + pixel * sizeof(u16)) & bgvrammask;
                        const u32* retained = nullptr;
                        if (CenterAffineBackgrounds)
                        {
                            if (copiedRow)
                                retained = copiedRow + i;
                            else if (capturePages.Any)
                                retained = capturePages.Find(address);
                        }
                        if (retained)
                        {
                            if (*retained >> 24)
                            {
                                DrawBackgroundColor<operandsOnly>(i,(*retained & 0x003F3F3F) | (0x01000000u << bgnum),bgnum);
                            }
                        }
                        else
                        {
                            color = *reinterpret_cast<const u16*>(bgvram + address);
                            if (color & 0x8000)
                                DrawBackgroundPixel<operandsOnly>(i, color & 0x7FFF, bgnum);
                        }
                    }
                }

                rotX += rotA;
                rotY += rotC;
            }
        }
        else
        {
            // 256-color bitmap

            if (GPU2D.Num) pal = (u16*)&GPU.Palette[0x400];
            else           pal = (u16*)&GPU.Palette[0];

            u8 color;

            for (int i = 0; i < 256; i++)
            {
                if (CaptureUnwindowedLayers || (WindowMask[i] & (1<<bgnum)))
                {
                    s32 finalX, finalY;
                    if (mosaic)
                    {
                        int im = CurBGXMosaicTable[i];
                        finalX = rotX - (im * rotA);
                        finalY = rotY - (im * rotC);
                    }
                    else
                    {
                        finalX = rotX;
                        finalY = rotY;
                    }

                    if (!(finalX & ofxmask) && !(finalY & ofymask))
                    {
                        color = bgvram[(tilemapaddr + (((finalY & ymask) >> 8) << yshift) + ((finalX & xmask) >> 8)) & bgvrammask];

                        if (color)
                            DrawBackgroundPixel<operandsOnly>(i, pal[color], bgnum);
                    }
                }

                rotX += rotA;
                rotY += rotC;
            }
        }
    }
    else
    {
        // mixed affine/text mode

        u32 coordmask;
        u32 yshift;
        switch ((bgcnt >> 14) & 0x3)
        {
            case 0: coordmask = 0x07800; yshift = 7; break;
            case 1: coordmask = 0x0F800; yshift = 8; break;
            case 2: coordmask = 0x1F800; yshift = 9; break;
            case 3: coordmask = 0x3F800; yshift = 10; break;
        }

        u32 overflowmask;
        if (bgcnt & (1<<13)) overflowmask = 0;
        else                 overflowmask = ~(coordmask | 0x7FF);

        if (GPU2D.Num)
        {
            tilesetaddr = ((bgcnt & 0x003C) << 12);
            tilemapaddr = ((bgcnt & 0x1F00) << 3);

            pal = (u16*)&GPU.Palette[0x400];
        }
        else
        {
            tilesetaddr = ((GPU2D.DispCnt & 0x07000000) >> 8) + ((bgcnt & 0x003C) << 12);
            tilemapaddr = ((GPU2D.DispCnt & 0x38000000) >> 11) + ((bgcnt & 0x1F00) << 3);

            pal = (u16*)&GPU.Palette[0];
        }

        u16 curtile;
        u16* curpal;
        u8 color;

        yshift -= 3;
        // The raw display route requests all background samples with an open window.
        if constexpr (operandsOnly && !mosaic)
        {
            if (rotA == 256 && rotC == 0)
            {
                for (int x = 0; x < 256;)
                {
                    const u32 tx = (u32(rotX) >> 8) & 7;
                    const int count = std::min(8 - int(tx), 256 - x);
                    if (!((rotX | rotY) & overflowmask))
                    {
                        const u32 tileIndex = (((rotY & coordmask) >> 11) << yshift) + ((rotX & coordmask) >> 11);
                        const u16 tile = *(u16*)&bgvram[(tilemapaddr + 2 * tileIndex) & bgvrammask];
                        const u16* palette = extpal ? GPU2D.GetBGExtPal(bgnum, tile >> 12) : pal;
                        const u32 row = ((u32(rotY) >> 8) & 7) ^ ((tile & (1 << 11)) ? 7 : 0);
                        const u32 flip = (tile & (1 << 10)) ? 7 : 0;
                        const u32 base = tilesetaddr + ((tile & 0x3FF) << 6) + 8 * row;
                        for (int j = 0; j < count; ++j)
                        {
                            const u8 index = bgvram[(base + ((tx + j) ^ flip)) & bgvrammask];
                            if (index) DrawBackgroundPixel<true>(x + j, palette[index], bgnum);
                        }
                    }
                    rotX += 256 * count;
                    x += count;
                }
                return;
            }
        }

        for (int i = 0; i < 256; i++)
        {
            if (CaptureUnwindowedLayers || (WindowMask[i] & (1<<bgnum)))
            {
                s32 finalX, finalY;
                if (mosaic)
                {
                    int im = CurBGXMosaicTable[i];
                    finalX = rotX - (im * rotA);
                    finalY = rotY - (im * rotC);
                }
                else
                {
                    finalX = rotX;
                    finalY = rotY;
                }

                if ((!((finalX|finalY) & overflowmask)))
                {
                    curtile = *(u16*)&bgvram[(tilemapaddr + (((((finalY & coordmask) >> 11) << yshift) + ((finalX & coordmask) >> 11)) << 1)) & bgvrammask];

                    if (extpal) curpal = GPU2D.GetBGExtPal(bgnum, curtile>>12);
                    else        curpal = pal;

                    // draw pixel
                    u32 tilexoff = (finalX >> 8) & 0x7;
                    u32 tileyoff = (finalY >> 8) & 0x7;

                    if (curtile & (1<<10)) tilexoff = 7-tilexoff;
                    if (curtile & (1<<11)) tileyoff = 7-tileyoff;

                    color = bgvram[(tilesetaddr + ((curtile & 0x03FF) << 6) + (tileyoff << 3) + tilexoff) & bgvrammask];

                    if (color)
                        DrawBackgroundPixel<operandsOnly>(i, curpal[color], bgnum);
                }
            }

            rotX += rotA;
            rotY += rotC;
        }
    }
}

template<bool mosaic>
void SoftRenderer2D::DrawBG_Large(u32 line) // BG is always BG2
{
    u16 bgcnt = GPU2D.BGCnt[2];

    u16* pal;

    // large BG sizes:
    // 0: 512x1024
    // 1: 1024x512
    // 2: 512x256
    // 3: 512x512
    u32 xmask, ymask;
    u32 yshift;
    switch ((bgcnt >> 14) & 0x3)
    {
        case 0: xmask = 0x1FFFF; ymask = 0x3FFFF; yshift = 9; break;
        case 1: xmask = 0x3FFFF; ymask = 0x1FFFF; yshift = 10; break;
        case 2: xmask = 0x1FFFF; ymask = 0x0FFFF; yshift = 9; break;
        case 3: xmask = 0x1FFFF; ymask = 0x1FFFF; yshift = 9; break;
    }

    u32 ofxmask, ofymask;
    if (bgcnt & (1<<13))
    {
        ofxmask = 0;
        ofymask = 0;
    }
    else
    {
        ofxmask = ~xmask;
        ofymask = ~ymask;
    }

    s16 rotA = GPU2D.BGRotA[0];
    s16 rotC = GPU2D.BGRotC[0];

    auto [rotX, rotY] = AffineBGOrigin(0, mosaic);

    u8* bgvram;
    u32 bgvrammask;
    GPU2D.GetBGVRAM(bgvram, bgvrammask);

    // 256-color bitmap

    if (GPU2D.Num) pal = (u16*)&GPU.Palette[0x400];
    else           pal = (u16*)&GPU.Palette[0];

    u8 color;

    for (int i = 0; i < 256; i++)
    {
        if (CaptureUnwindowedLayers || (WindowMask[i] & (1<<2)))
        {
            s32 finalX, finalY;
            if (mosaic)
            {
                int im = CurBGXMosaicTable[i];
                finalX = rotX - (im * rotA);
                finalY = rotY - (im * rotC);
            }
            else
            {
                finalX = rotX;
                finalY = rotY;
            }

            if (!(finalX & ofxmask) && !(finalY & ofymask))
            {
                color = bgvram[((((finalY & ymask) >> 8) << yshift) + ((finalX & xmask) >> 8)) & bgvrammask];

                if (color)
                    DrawPixel(&BGOBJLine[i], pal[color], 0x01000000<<2);
            }
        }

        rotX += rotA;
        rotY += rotC;
    }
}


void SoftRenderer2D::ApplySpriteMosaicX()
{
    /*
     * apply X mosaic if needed
     * X mosaic for sprites is applied after all sprites are rendered
     *
     * rules:
     * pixels are processed from left to right
     * current pixel value is latched if:
     * - the X mosaic counter is 0
     * - the current pixel doesn't receive sprite mosaic
     * - the current pixel receives sprite mosaic and the previous one didn't, or vice versa
     * - the current BG-relative priority value is lower than the previous one
     */

    u8 mosw = GPU2D.OBJMosaicSize[0];
    if (mosw == 0) return;

    u8 mosx = 0;
    u32 latchcolor = 0;
    for (int i = 0; i < 256; i++)
    {
        u32 curcolor = ActiveSprites->Pixels[i];
        const bool latch = ShouldLatchOBJMosaic(mosx,curcolor&OBJ_Mosaic,latchcolor&OBJ_Mosaic,
            curcolor&OBJ_BGPrioMask,latchcolor&OBJ_BGPrioMask);

        if (latch)
            latchcolor = curcolor;

        ActiveSprites->Pixels[i] = latchcolor;

        if (mosx == mosw)
            mosx = 0;
        else
            mosx++;
    }
}

void SoftRenderer2D::InterleaveSprites(u32 prio)
{
    if (CaptureLayers && !(ObservedOBJPriorityMask & (1u << prio))) return;
    u32 attrmask = (prio << 16) | OBJ_IsOpaque;
    u16* pal = (u16*)&GPU.Palette[GPU2D.Num ? 0x600 : 0x200];
    u16* extpal = CaptureLayers ? nullptr : GPU2D.GetOBJExtPal();

    for (u32 i = 0; i < 256; i++)
    {
        if ((ActiveSprites->Pixels[i] & OBJ_OpaPrioMask) != attrmask)
            continue;
        if (!(WindowMask[i] & 0x10))
            continue;

        BGOBJLine[i + 256] = BGOBJLine[i];
        BGOBJLine[i] = CaptureLayers ? CaptureLayers[i].OBJ : ResolveSpriteColor(ActiveSprites->Pixels[i], pal, extpal);
    }
}

u32 SoftRenderer2D::ResolveSpriteColor(u32 pixel, const u16* pal, const u16* extpal) const
{
    u32 flags = pixel & 0xFF000000;
    u16 color;
    if (pixel & OBJ_DirectColor)
    {
        color = pixel & 0x7FFF;
        if ((pixel & OBJ_CaptureColorMask) && Parent.CapturePresentationFullPrecision)
            flags |= ((pixel >> 21) & 1) | ((pixel >> 14) & 0x100) | ((pixel >> 7) & 0x10000);
    }
    else if (pixel & OBJ_StandardPal)
        color = pal[pixel & 0xFF];
    else
        color = extpal[pixel & 0xFFF];
    return PackBGOBJColor(color, flags);
}

const DisplayCaptureLayerPixel* SoftRenderer2D::PrepareDisplayOperands(u32 y)
{
    // Full-precision direct-color bitmap samples can also come from retained
    // capture images outside flattened BG VRAM.
    const u32 mode = GPU2D.DispCnt & 7;
    const auto usesDirectBitmap = [&](u32 bg) {
        return (GPU2D.LayerEnable & (1u << bg)) && (GPU2D.BGCnt[bg] & 0x84) == 0x84;
    };
    if (Parent.CapturePresentationFullPrecision &&
        ((mode >= 3 && usesDirectBitmap(3)) || (mode == 5 && usesDirectBitmap(2))))
    {
        RecordSpriteLayer();
        DrawBackgroundLayers<true>(y);
        return CaptureLayers;
    }

    if (!OperandRows)
    {
        OperandRows = std::make_unique<OperandRowCache>();
        if (!GPU.EngineAOperandRevision) GPU.EngineAOperandRevision = 1;
    }
    auto& row = OperandRows->Rows[y];
    OperandRowCache::Inputs inputs {};
    inputs.Revision = GPU.EngineAOperandRevision;
    inputs.Display = GPU2D.DispCnt;
    inputs.Layers = GPU2D.LayerEnable;
    inputs.FullPrecision = Parent.CapturePresentationFullPrecision;
    inputs.Centered = CenterAffineBackgrounds;
    for (unsigned bg = 0; bg < 4; ++bg)
    {
        inputs.Control[bg] = GPU2D.BGCnt[bg];
        inputs.ScrollX[bg] = GPU2D.BGXPos[bg];
        inputs.ScrollY[bg] = GPU2D.BGYPos[bg];
        if ((inputs.Layers & (1u << bg)) && (inputs.Control[bg] & (1u << 6)))
        {
            inputs.MosaicWidth = GPU2D.BGMosaicSize[0];
            inputs.MosaicLine = GPU2D.BGMosaicLine;
        }
    }
    for (unsigned r = 0; r < 2; ++r)
    {
        inputs.RefX[r] = GPU2D.BGXRefInternal[r];
        inputs.RefY[r] = GPU2D.BGYRefInternal[r];
        inputs.RotA[r] = GPU2D.BGRotA[r];
        inputs.RotB[r] = GPU2D.BGRotB[r];
        inputs.RotC[r] = GPU2D.BGRotC[r];
        inputs.RotD[r] = GPU2D.BGRotD[r];
    }
    // Sprite pixels contain the latched fetch, including per-pixel priority.
    // Palette reads are live at draw time on both a cache hit and a miss.
    if (row.Valid && !std::memcmp(&row.State, &inputs, sizeof(inputs)) &&
        !std::memcmp(row.Palette, GPU.Palette, sizeof(row.Palette)) &&
        !std::memcmp(row.Sprites, ActiveSprites->Pixels, sizeof(row.Sprites)))
    {
        ObservedOBJPriorityMask = row.OBJPriorityMask;
        return row.Layers;
    }
    // Decode in host memory so the LCD upload and the Hybrid observer can
    // both copy from it without reading back through the mapped upload buffer.
    CaptureLayers = row.Layers;
    RecordSpriteLayer();
    DrawBackgroundLayers<true>(y);
    row.Valid = true;
    row.State = inputs;
    row.OBJPriorityMask = ObservedOBJPriorityMask;
    std::memcpy(row.Palette, GPU.Palette, sizeof(row.Palette));
    std::memcpy(row.Sprites, ActiveSprites->Pixels, sizeof(row.Sprites));
    return row.Layers;
}

void SoftRenderer2D::PrepareEngineALayerOperands(u32 y, EngineAPresentationLine& line, DisplayCaptureLayerPixel* pixels)
{
    // Decode the same scanline snapshot, without native CPU interleaving,
    // 3D sampling or effects. Guest capture never enters this display-only route.
    auto* observed = CaptureLayers;
    CaptureLayers = pixels;
    Capture3DCompositionReady = false;
    PrepareScanlineLayers();
    std::memset(WindowMask, 0xFF, sizeof(WindowMask));
    CurBGXMosaicTable = MosaicTable[GPU2D.BGMosaicSize[0]].data();
    const auto* source = PrepareDisplayOperands(y);
    if (source != pixels) std::copy_n(source, 256, pixels);
    if (observed && source != observed) std::copy_n(source, 256, observed);
    CaptureLayers = observed;
    line.Mode = EngineAPresentationLine::RawLayers;
    line.Backdrop = PackBGOBJColor(*reinterpret_cast<const u16*>(GPU.Palette), 0x20000000);
    for (u32 bg=0; bg<4; ++bg) line.Priorities |= (GPU2D.BGCnt[bg]&3u) << (bg*2u);
    line.Blend = GPU2D.BlendCnt;
    line.Factors = GPU2D.EVA | (GPU2D.EVB<<8u) | (GPU2D.EVY<<16u);
}

#define DoDrawSprite(type, ...) \
    do \
    { \
        if (iswin) \
        { \
            DrawSprite_##type<true>(__VA_ARGS__); \
        } \
        else \
        { \
            DrawSprite_##type<false>(__VA_ARGS__); \
        } \
    } while (0)

void SoftRenderer2D::DrawSprites(u32 line)
{
    // the OBJ buffers don't get updated at all if the 2D engine is disabled
    if (!GPU2D.Enabled)
        return;

    if (GPU2D.Num == 0)
    {
        auto objDirty = GPU.VRAMDirty_AOBJ.DeriveState(GPU.VRAMMap_AOBJ, GPU);
        GPU.MakeVRAMFlat_AOBJCoherent(objDirty);
    }
    else
    {
        auto objDirty = GPU.VRAMDirty_BOBJ.DeriveState(GPU.VRAMMap_BOBJ, GPU);
        GPU.MakeVRAMFlat_BOBJCoherent(objDirty);
    }

    // The capture has the stride of a 2D bitmap. The primary Engine A
    // sprite pass keeps raw VRAM for the guest capture source.
    SpriteCapture.Any = false;
    if (GPU2D.OBJEnable && Parent.CapturePresentationFullPrecision &&
        Parent.CapturePresentation->HasPrecision() && !(GPU2D.DispCnt & 0x40))
        SpriteCapture = FindCaptureBitmapPages(true, (GPU2D.DispCnt & 0x20) ? 256 : 128);
    ActiveSprites = &PrimarySprites;
    CenteredSpritesReady = false;
    RecordSpriteCaptureAddresses = (Parent.ObserveCaptureLines || ObserveMovieSprites) && GPU2D.OBJEnable &&
        !(GPU2D.DispCnt & 0x40) && !GPU2D.OBJMosaicSize[0] && !GPU2D.OBJMosaicSize[1];
    if (RecordSpriteCaptureAddresses)
    {
        const auto* mapping = GPU2D.Num ? GPU.VRAMMap_BOBJ : GPU.VRAMMap_AOBJ;
        std::copy_n(mapping, GPU2D.Num ? 8 : 16, SpriteCaptureMapping.data());
    }
    SpriteCaptureLine = line;
    RasterizeAtPixelCenters = Sampling == AffineSampling::PixelCenters;
    CheckForAffineSprites = Sampling == AffineSampling::PixelCentersWithNativeCapture;
    RasterizeSprites(line);
    if (CenteredSpritesReady)
    {
        ActiveSprites = &CenteredSprites;
        RasterizeAtPixelCenters = true;
        RasterizeSprites(line);
    }
}

void SoftRenderer2D::RasterizeSprites(u32 line)
{
    *ActiveSprites = {};
    ActiveSpriteCaptureAddresses = nullptr;
    if (RecordSpriteCaptureAddresses)
    {
        auto& addresses = SpriteCaptureAddresses[ActiveSprites == &CenteredSprites];
        addresses.fill(0);
        ActiveSpriteCaptureAddresses = addresses.data();
    }

    if (!GPU2D.OBJEnable)
        return;

    u16* oam = (u16*)&GPU.OAM[GPU2D.Num ? 0x400 : 0];

    for (int sprnum = 0; sprnum < 128; sprnum++)
    {
        u16* attrib = &oam[sprnum*4];

        u16 sprtype = (attrib[0] >> 8) & 0x3;
        if (sprtype == 2) // disabled
            continue;

        bool iswin = (((attrib[0] >> 10) & 0x3) == 2);

        u32 sizeparam = (attrib[0] >> 14) | ((attrib[1] & 0xC000) >> 12);
        s32 width = OBJGeometry::Widths[sizeparam];
        s32 height = OBJGeometry::Heights[sizeparam];
        s32 boundwidth = width;
        s32 boundheight = height;

        if (sprtype == 3) // double-size rotscale sprite
        {
            boundwidth <<= 1;
            boundheight <<= 1;
        }

        // TODO checkme (128-tall sprite overflow thing)
        s32 ypos = attrib[0] & 0xFF;
        if (((line - ypos) & 0xFF) >= boundheight)
            continue;

        s32 xpos = (s32)(attrib[1] << 23) >> 23;
        if (xpos <= -boundwidth)
            continue;

        if ((attrib[0] & (1<<12)) && (!iswin))
        {
            // adjust Y position for sprite mosaic
            // (sprite mosaic does not apply to OBJ-window sprites)
            // a ypos greater than the sprite height means we underflowed, due to OBJMosaicLine being
            // latched before the sprite's top, so we clamp it to 0
            ypos = (GPU2D.OBJMosaicLine - ypos) & 0xFF;
            if (ypos >= boundheight) ypos = 0;
        }
        else
            ypos = (line - ypos) & 0xFF;

        if (sprtype & 1)
            DoDrawSprite(Rotscale, sprnum, boundwidth, boundheight, width, height, xpos, ypos);
        else
            DoDrawSprite(Normal, sprnum, width, height, xpos, ypos);

        ActiveSprites->Count++;
    }
}

SoftRenderer2D::CaptureBitmapPages SoftRenderer2D::FindCaptureBitmapPages(bool obj, u32 width) const
{
    CaptureBitmapPages pages;
    if (width != 128 && width != 256)
        return pages;

    int captureInfo[32];
    if (obj)
        GPU2D.GetCaptureInfo_OBJ(captureInfo);
    else
        GPU2D.GetCaptureInfo_BG(captureInfo);
    const u32 count = GPU2D.Num ? 8 : (obj ? 16 : 32);
    for (u32 page = 0; page < count; ++page)
    {
        const auto* block = Parent.CapturePresentation->FindBlock(captureInfo[page], (page >> 1) & 3, width);
        if (block)
        {
            pages.Pixels[page] = block + (page & 1) * (CaptureBitmapPages::PageBytes / sizeof(u16));
            pages.Any = true;
        }
    }
    return pages;
}

int SoftRenderer2D::ReadBitmapSpritePixel(const u8* vram, u32 address) const
{
    const auto* retained = SpriteCapture.Any && RasterizeAtPixelCenters
        ? SpriteCapture.Find(address) : nullptr;
    if (retained)
    {
        const u32 color = *retained;
        if (!(color >> 24))
            return -1;
        const u32 lowBits = ((color & 1) << 21) | ((color & 0x100) << 14) |
                            ((color & 0x10000) << 7);
        return PackCaptureColor(color) | lowBits;
    }
    const u16 color = *reinterpret_cast<const u16*>(vram + address);
    return (color & 0x8000) ? color : -1;
}

const u32* SoftRenderer2D::GetSpriteCaptureAddresses(u32 line) const
{
    if (!RecordSpriteCaptureAddresses || SpriteCaptureLine != line)
        return nullptr;
    const auto* mapping = GPU2D.Num ? GPU.VRAMMap_BOBJ : GPU.VRAMMap_AOBJ;
    if (!std::equal(mapping, mapping + (GPU2D.Num ? 8 : 16), SpriteCaptureMapping.begin()))
        return nullptr;
    return SpriteCaptureAddresses[ActiveSprites == &CenteredSprites].data();
}

template<bool window>
void SoftRenderer2D::DrawSpritePixel(int color, u32 pixelattr, s32 xpos, u32 captureAddress)
{
    if (window)
    {
        if (color != -1)
            ActiveSprites->Window[xpos] = 1;
    }
    else
    {
        u32 oldpixel = ActiveSprites->Pixels[xpos];
        bool oldisopaque = !!(oldpixel & OBJ_IsOpaque);
        bool newisopaque = (color != -1);
        bool priocheck = (pixelattr & OBJ_BGPrioMask) < (oldpixel & OBJ_BGPrioMask);

        if (newisopaque && (!oldisopaque || priocheck))
        {
            ActiveSprites->Pixels[xpos] = color | pixelattr;
            if (ActiveSpriteCaptureAddresses)
                ActiveSpriteCaptureAddresses[xpos] = captureAddress;
        }
        else if (!newisopaque && !oldisopaque)
        {
            ActiveSprites->Pixels[xpos] &= ~(OBJ_Mosaic | OBJ_BGPrioMask);
            ActiveSprites->Pixels[xpos] |= (pixelattr & (OBJ_IsSprite | OBJ_Mosaic | OBJ_BGPrioMask));
        }
    }
}

template<bool window>
void SoftRenderer2D::DrawSprite_Rotscale(u32 num, u32 boundwidth, u32 boundheight, u32 width, u32 height, s32 xpos, s32 ypos)
{
    u16* oam = (u16*)&GPU.OAM[GPU2D.Num ? 0x400 : 0];
    u16* attrib = &oam[num * 4];
    u16* rotparams = &oam[(((attrib[1] >> 9) & 0x1F) * 16) + 3];

    u32 pixelattr = ((attrib[2] & 0x0C00) << 6) | OBJ_IsSprite | OBJ_IsOpaque;
    u32 tilenum = attrib[2] & 0x03FF;
    u32 spritemode = window ? 0 : ((attrib[0] >> 10) & 0x3);

    u32 ytilefactor;

    u8* objvram;
    u32 objvrammask;
    GPU2D.GetOBJVRAM(objvram, objvrammask);

    s32 centerX = boundwidth >> 1;
    s32 centerY = boundheight >> 1;

    if ((attrib[0] & (1<<12)) && !window)
    {
        // apply Y mosaic
        pixelattr |= OBJ_Mosaic;
    }

    u32 xoff;
    if (xpos >= 0)
    {
        xoff = 0;
        if ((xpos+boundwidth) > 256)
            boundwidth = 256-xpos;
    }
    else
    {
        xoff = -xpos;
        xpos = 0;
    }

    s16 rotA = (s16)rotparams[0];
    s16 rotB = (s16)rotparams[4];
    s16 rotC = (s16)rotparams[8];
    s16 rotD = (s16)rotparams[12];

    s32 rotX = ((xoff-centerX) * rotA) + ((ypos-centerY) * rotB) + (width << 7);
    s32 rotY = ((xoff-centerX) * rotC) + ((ypos-centerY) * rotD) + (height << 7);
    if (!(pixelattr & OBJ_Mosaic) && (RasterizeAtPixelCenters || CheckForAffineSprites))
    {
        const s32 offsetX = (rotA + rotB) >> 1;
        const s32 offsetY = (rotC + rotD) >> 1;
        if (RasterizeAtPixelCenters)
        {
            rotX += offsetX;
            rotY += offsetY;
        }
        else if (offsetX || offsetY)
        {
            CenteredSpritesReady = true;
        }
    }

    width <<= 8;
    height <<= 8;

    u16 color = 0; // transparent in all cases

    if (spritemode == 3)
    {
        u32 alpha = attrib[2] >> 12;
        if (!alpha) return;
        alpha++;

        pixelattr |= (0xC0000000 | (alpha << 24));

        if (CheckForAffineSprites && SpriteCapture.Any)
            CenteredSpritesReady = true;

        u32 pixelsaddr;
        if (GPU2D.DispCnt & 0x40)
        {
            if (GPU2D.DispCnt & 0x20)
            {
                // 'reserved'
                // draws nothing

                return;
            }
            else
            {
                pixelsaddr = tilenum << (7 + ((GPU2D.DispCnt >> 22) & 0x1));
                ytilefactor = ((width >> 8) * 2);
            }
        }
        else
        {
            if (GPU2D.DispCnt & 0x20)
            {
                pixelsaddr = ((tilenum & 0x01F) << 4) + ((tilenum & 0x3E0) << 7);
                ytilefactor = (256 * 2);
            }
            else
            {
                pixelsaddr = ((tilenum & 0x00F) << 4) + ((tilenum & 0x3F0) << 7);
                ytilefactor = (128 * 2);
            }
        }

        const u32 transform = DisplayCaptureSpritePixel::ExactAffineTransform(rotA, rotB, rotC, rotD);
        for (; xoff < boundwidth;)
        {
            if ((u32)rotX < width && (u32)rotY < height)
            {
                const u32 address = pixelsaddr + ((rotY >> 8) * ytilefactor) + ((rotX >> 8) << 1);
                const u32 mapped = address & objvrammask;
                DrawSpritePixel<window>(ReadBitmapSpritePixel(objvram, mapped), pixelattr, xpos,
                                        transform ? mapped | transform : 0);
            }

            rotX += rotA;
            rotY += rotC;
            xoff++;
            xpos++;
        }
    }
    else
    {
        u32 pixelsaddr = tilenum;
        if (GPU2D.DispCnt & (1<<4))
        {
            pixelsaddr <<= ((GPU2D.DispCnt >> 20) & 0x3);
            ytilefactor = (width >> 11) << ((attrib[0] & 0x2000) ? 1:0);
        }
        else
        {
            ytilefactor = 0x20;
        }

        if (spritemode == 1) pixelattr |= 0x80000000;
        else                 pixelattr |= 0x10000000;

        ytilefactor <<= 5;
        pixelsaddr <<= 5;

        if (attrib[0] & (1<<13))
        {
            // 256-color

            if (!window)
            {
                if (!(GPU2D.DispCnt & (1<<31)))
                    pixelattr |= OBJ_StandardPal;
                else
                    pixelattr |= ((attrib[2] & 0xF000) >> 4);
            }

            for (; xoff < boundwidth;)
            {
                if ((u32)rotX < width && (u32)rotY < height)
                {
                    color = objvram[(pixelsaddr + ((rotY>>11)*ytilefactor) + ((rotY&0x700)>>5) + ((rotX>>11)*64) + ((rotX&0x700)>>8)) & objvrammask];

                    DrawSpritePixel<window>(color ? color : -1, pixelattr, xpos);
                }

                rotX += rotA;
                rotY += rotC;
                xoff++;
                xpos++;
            }
        }
        else
        {
            // 16-color
            if (!window)
            {
                pixelattr |= OBJ_StandardPal;
                pixelattr |= ((attrib[2] & 0xF000) >> 8);
            }

            for (; xoff < boundwidth;)
            {
                if ((u32)rotX < width && (u32)rotY < height)
                {
                    color = objvram[(pixelsaddr + ((rotY>>11)*ytilefactor) + ((rotY&0x700)>>6) + ((rotX>>11)*32) + ((rotX&0x700)>>9)) & objvrammask];
                    if (rotX & 0x100)
                        color >>= 4;
                    else
                        color &= 0x0F;

                    DrawSpritePixel<window>(color ? color : -1, pixelattr, xpos);
                }

                rotX += rotA;
                rotY += rotC;
                xoff++;
                xpos++;
            }
        }
    }
}

template<bool window>
void SoftRenderer2D::DrawSprite_Normal(u32 num, u32 width, u32 height, s32 xpos, s32 ypos)
{
    u16* oam = (u16*)&GPU.OAM[GPU2D.Num ? 0x400 : 0];
    u16* attrib = &oam[num * 4];

    u32 pixelattr = ((attrib[2] & 0x0C00) << 6) | OBJ_IsSprite | OBJ_IsOpaque;
    u32 tilenum = attrib[2] & 0x03FF;
    u32 spritemode = window ? 0 : ((attrib[0] >> 10) & 0x3);

    u32 wmask = width - 8; // really ((width - 1) & ~0x7)

    if ((attrib[0] & (1<<12)) && !window)
    {
        // apply Y mosaic
        pixelattr |= OBJ_Mosaic;
    }

    u8* objvram;
    u32 objvrammask;
    GPU2D.GetOBJVRAM(objvram, objvrammask);

    // yflip
    if (attrib[1] & (1<<13))
        ypos = height-1 - ypos;

    u32 xoff;
    u32 xend = width;
    if (xpos >= 0)
    {
        xoff = 0;
        if ((xpos+xend) > 256)
            xend = 256-xpos;
    }
    else
    {
        xoff = -xpos;
        xpos = 0;
    }

    u16 color = 0; // transparent in all cases

    if (spritemode == 3)
    {
        // bitmap sprite

        u32 alpha = attrib[2] >> 12;
        if (!alpha) return;
        alpha++;

        pixelattr |= (0xC0000000 | (alpha << 24));

        if (CheckForAffineSprites && SpriteCapture.Any)
            CenteredSpritesReady = true;

        u32 pixelsaddr = tilenum;
        if (GPU2D.DispCnt & 0x40)
        {
            if (GPU2D.DispCnt & 0x20)
            {
                // 'reserved'
                // draws nothing

                return;
            }
            else
            {
                pixelsaddr <<= (7 + ((GPU2D.DispCnt >> 22) & 0x1));
                pixelsaddr += (ypos * width * 2);
            }
        }
        else
        {
            if (GPU2D.DispCnt & 0x20)
            {
                pixelsaddr = ((tilenum & 0x01F) << 4) + ((tilenum & 0x3E0) << 7);
                pixelsaddr += (ypos * 256 * 2);
            }
            else
            {
                pixelsaddr = ((tilenum & 0x00F) << 4) + ((tilenum & 0x3F0) << 7);
                pixelsaddr += (ypos * 128 * 2);
            }
        }

        s32 pixelstride;

        if (attrib[1] & (1<<12)) // xflip
        {
            pixelsaddr += ((width-1) << 1);
            pixelsaddr -= (xoff << 1);
            pixelstride = -2;
        }
        else
        {
            pixelsaddr += (xoff << 1);
            pixelstride = 2;
        }

        const u32 captureFlags = DisplayCaptureSpritePixel::Valid |
            ((attrib[1] & (1 << 12)) ? DisplayCaptureSpritePixel::FlipX : 0) |
            ((attrib[1] & (1 << 13)) ? DisplayCaptureSpritePixel::FlipY : 0);
        for (; xoff < xend;)
        {
            const u32 mapped = pixelsaddr & objvrammask;
            DrawSpritePixel<window>(ReadBitmapSpritePixel(objvram, mapped), pixelattr, xpos, mapped | captureFlags);
            pixelsaddr += pixelstride;

            xoff++;
            xpos++;
        }
    }
    else
    {
        u32 pixelsaddr = tilenum;
        if (GPU2D.DispCnt & (1<<4))
        {
            pixelsaddr <<= ((GPU2D.DispCnt >> 20) & 0x3);
            pixelsaddr += ((ypos >> 3) * (width >> 3)) << ((attrib[0] & 0x2000) ? 1:0);
        }
        else
        {
            pixelsaddr += ((ypos >> 3) * 0x20);
        }

        if (spritemode == 1) pixelattr |= 0x80000000;
        else                 pixelattr |= 0x10000000;

        if (attrib[0] & (1<<13))
        {
            // 256-color
            pixelsaddr <<= 5;
            pixelsaddr += ((ypos & 0x7) << 3);
            s32 pixelstride;

            if (!window)
            {
                if (!(GPU2D.DispCnt & (1<<31)))
                    pixelattr |= OBJ_StandardPal;
                else
                    pixelattr |= ((attrib[2] & 0xF000) >> 4);
            }

            if (attrib[1] & (1<<12)) // xflip
            {
                pixelsaddr += (((width-1) & wmask) << 3);
                pixelsaddr += ((width-1) & 0x7);
                pixelsaddr -= ((xoff & wmask) << 3);
                pixelsaddr -= (xoff & 0x7);
                pixelstride = -1;
            }
            else
            {
                pixelsaddr += ((xoff & wmask) << 3);
                pixelsaddr += (xoff & 0x7);
                pixelstride = 1;
            }

            for (; xoff < xend;)
            {
                color = objvram[pixelsaddr & objvrammask];

                pixelsaddr += pixelstride;

                DrawSpritePixel<window>(color ? color : -1, pixelattr, xpos);

                xoff++;
                xpos++;
                if (!(xoff & 0x7)) pixelsaddr += (56 * pixelstride);
            }
        }
        else
        {
            // 16-color
            pixelsaddr <<= 5;
            pixelsaddr += ((ypos & 0x7) << 2);
            s32 pixelstride;

            if (!window)
            {
                pixelattr |= OBJ_StandardPal;
                pixelattr |= ((attrib[2] & 0xF000) >> 8);
            }

            // TODO: optimize VRAM access!!
            // TODO: do xflip better? the 'two pixels per byte' thing makes it a bit shitty

            if (attrib[1] & (1<<12)) // xflip
            {
                pixelsaddr += (((width-1) & wmask) << 2);
                pixelsaddr += (((width-1) & 0x7) >> 1);
                pixelsaddr -= ((xoff & wmask) << 2);
                pixelsaddr -= ((xoff & 0x7) >> 1);
                pixelstride = -1;
            }
            else
            {
                pixelsaddr += ((xoff & wmask) << 2);
                pixelsaddr += ((xoff & 0x7) >> 1);
                pixelstride = 1;
            }

            for (; xoff < xend;)
            {
                if (attrib[1] & (1<<12))
                {
                    if (xoff & 0x1) { color = objvram[pixelsaddr & objvrammask] & 0x0F; pixelsaddr--; }
                    else              color = objvram[pixelsaddr & objvrammask] >> 4;
                }
                else
                {
                    if (xoff & 0x1) { color = objvram[pixelsaddr & objvrammask] >> 4; pixelsaddr++; }
                    else              color = objvram[pixelsaddr & objvrammask] & 0x0F;
                }

                DrawSpritePixel<window>(color ? color : -1, pixelattr, xpos);

                xoff++;
                xpos++;
                if (!(xoff & 0x7)) pixelsaddr += ((attrib[1] & 0x1000) ? -28 : 28);
            }
        }
    }
}

}
