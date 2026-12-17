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

#pragma once

#include <utility>
#include <memory>

#include "GPU2D.h"
#include "DisplayCaptureComposition.h"
#include "DisplayCaptureLayers.h"
#include "EngineAPresentation.h"
#include "LayerCompositionRules.h"
#include "PixelCenterSampling.h"

namespace melonDS
{
class SoftRenderer;
struct AffineTileBounds;

class SoftRenderer2D : public Renderer2D
{
public:
    enum class AffineSampling
    {
        Native,
        PixelCenters,
        PixelCentersWithNativeCapture,
    };

    SoftRenderer2D(melonDS::GPU2D& gpu2D, SoftRenderer& parent, AffineSampling affineSampling);
    ~SoftRenderer2D() override;
    bool Init() override { return true; }
    void Reset() override;

    void DrawScanline(u32 line) override;
    void DrawSprites(u32 line) override;
    bool ObserveMovieSprites = false;
    struct MovieScanline {
        u32* Pixels = nullptr;
        u32 Layer = 0, Bank = 0, Base = 0, Height = 0, Control = 0;
        u16* Scanout = nullptr;
    } MovieRow;
    void VBlank() override {}
    void VBlankEnd() override {};

private:
    friend class SoftRenderer;

    SoftRenderer& Parent;
    const AffineSampling Sampling;

    enum
    {
        OBJ_StandardPal = (1<<12),
        OBJ_DirectColor = (1<<15),
        OBJ_BGPrioMask = (0x3<<16),
        OBJ_IsOpaque = (1<<18),
        OBJ_OpaPrioMask = (OBJ_BGPrioMask | OBJ_IsOpaque),
        OBJ_IsSprite = (1<<19),
        OBJ_Mosaic = (1<<20),
        // Low red, green and blue bits for a retained RGB6 bitmap.
        OBJ_CaptureColorMask = (0x7<<21),
    };

    alignas(8) u32 BGOBJLine[256*2];

    alignas(8) u8 WindowMask[256];

    struct SpriteScanline
    {
        alignas(8) u32 Pixels[256];
        alignas(8) u8 Window[256];
        u32 Count;
    };

    SpriteScanline PrimarySprites {};
    SpriteScanline CenteredSprites {};
    SpriteScanline* ActiveSprites = &PrimarySprites;
    std::array<u32, 256> SpriteCaptureAddresses[2];
    std::array<u32, 16> SpriteCaptureMapping;
    u32* ActiveSpriteCaptureAddresses = nullptr;
    bool RecordSpriteCaptureAddresses = false;
    u32 SpriteCaptureLine = ~0u;
    const u32* GetSpriteCaptureAddresses(u32 line) const;
    struct CaptureBitmapPages
    {
        static constexpr u32 PageBytes = 0x4000;
        std::array<const u32*, 32> Pixels {};
        bool Any = false;

        const u32* Find(u32 address) const
        {
            const auto* page = Pixels[address / PageBytes];
            return page ? page + (address % PageBytes) / sizeof(u16) : nullptr;
        }
    };

    CaptureBitmapPages SpriteCapture;
    CaptureBitmapPages FindCaptureBitmapPages(bool obj, u32 width) const;
    bool CenteredSpritesReady = false;
    bool RasterizeAtPixelCenters = false;
    bool CheckForAffineSprites = false;
    bool CenterAffineBackgrounds = false;
    bool CheckForAffineBackgrounds = false;
    bool CenteredBackgroundNeeded = false;

    u8* CurBGXMosaicTable;
    array2d<u8, 16, 256> MosaicTable = []() constexpr
    {
        array2d<u8, 16, 256> table {};
        // initialize mosaic table
        for (int m = 0; m < 16; m++)
        {
            for (int x = 0; x < 256; x++)
            {
                int offset = HorizontalMosaicPhase(x, m);
                table[m][x] = offset;
            }
        }

        return table;
    }();

    using ColorEffect = LayerColorEffectIntent;

    ColorEffect ResolveColorEffect(int i, u32 val1, u32 val2) const;
    ColorEffect ResolveColorEffect(u32 val1, u32 val2, bool windowEffects) const;
    void PrepareEngineALayerOperands(u32 y, EngineAPresentationLine& line, DisplayCaptureLayerPixel* pixels);
    u32 ResolveSpriteColor(u32 pixel, const u16* pal, const u16* extpal) const;
    u32 ColorComposite(int i, u32 val1, u32 val2) const;
    void RecordCapture3DComposition(const u32* nativeColor);
    DisplayCaptureLayerPixel* CaptureLayers = nullptr;
    bool CaptureUnwindowedLayers = false;
    std::array<const AffineTileBounds*, 2> AffineBounds {};
    bool Capture3DCompositionReady = false;
    std::array<u32, 512> Under3D;
    std::array<DisplayCaptureCompositionPixel, 256> Capture3DComposition;

    bool PrepareScanlineLayers();
    struct TextRowCache;
    struct OperandRowCache;
    std::unique_ptr<OperandRowCache> OperandRows;
    const DisplayCaptureLayerPixel* PrepareDisplayOperands(u32 y);
    std::unique_ptr<TextRowCache> TextRows;
    void DrawCachedTextRow(u32 line, u32* dst);
    template<u32 bgmode, bool operandsOnly = false> void DrawScanlineBGMode(u32 line);
    template<bool operandsOnly> void DrawBackgroundLayers(u32 line);
    bool UsesExtendedTextPalette() const;
    void DrawScanlineBGMode6(u32 line);
    void DrawScanlineBGMode7(u32 line);
    void DrawScanline_BGOBJ(u32 line, u32* dst);
    void RecordSpriteLayer();
    void RasterizeSprites(u32 line);

    void DrawPixel(u32* dst, u16 color, u32 flag);
    template<bool operandsOnly = false> void DrawBackgroundColor(u32 x, u32 color, u32 background);
    template<bool operandsOnly> void DrawBackgroundPixel(u32 x, u16 color, u32 background);

    void DrawBG_3D();
    template<bool mosaic, bool operandsOnly = false> void DrawBG_Text(u32 line, u32 bgnum);
    std::pair<s32, s32> AffineBGOrigin(u32 rotation, bool mosaic);
    template<bool mosaic, bool operandsOnly> void DrawBG_Affine(u32 line, u32 bgnum);
    template<bool mosaic, bool operandsOnly> void DrawBG_Extended(u32 line, u32 bgnum);
    template<bool mosaic> void DrawBG_Large(u32 line);

    void ApplySpriteMosaicX();
    void InterleaveSprites(u32 prio);
    u32 ObservedOBJPriorityMask = 0;
    int ReadBitmapSpritePixel(const u8* vram, u32 address) const;
    template<bool window> void DrawSpritePixel(int color, u32 pixelattr, s32 xpos, u32 captureAddress = 0);
    template<bool window> void DrawSprite_Rotscale(u32 num, u32 boundwidth, u32 boundheight, u32 width, u32 height, s32 xpos, s32 ypos);
    template<bool window> void DrawSprite_Normal(u32 num, u32 width, u32 height, s32 xpos, s32 ypos);
};

}
