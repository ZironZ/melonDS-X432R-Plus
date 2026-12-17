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

#ifndef GPU_SOFT_H
#define GPU_SOFT_H

#include "GPU.h"
#include "GPU2D_Soft.h"
#include "GPU3D_Soft.h"

namespace melonDS
{

class NativeCapturePresentation;

class SoftRenderer : public Renderer
{
public:
    explicit SoftRenderer(melonDS::NDS& nds);
    ~SoftRenderer() override;
    bool Init() override { return true; }
    void Reset() override;
    void Stop() override;

    void PreSavestate() override;
    void PostSavestate(SavestateBoundary boundary) override;

    void SetRenderSettings(RendererSettings& settings) override;

    void DrawScanline(u32 line) override;
    void DrawSprites(u32 line) override;

    void VBlank() override;
    void VBlankEnd() override {};

    void AllocCapture(u32 bank, u32 start, u32 len) override;
    void SyncVRAMCapture(u32 bank, u32 start, u32 len, bool complete, bool invalidate,
                                 CaptureSync reason = CaptureSync::Read) override;
    void NotifyVRAMWrite(u32 bank, u32 offset, u32 bytes, bool changed) override;
    void NotifyCaptureBankMapping(u32 bank, u8 cnt) override;
    void NotifyDMA9Copy(u32 source, u32 destination, u32 bytes) override;

    bool GetFramebuffers(void** top, void** bottom) override;

protected:
    SoftRenderer(melonDS::NDS& nds, bool matchOpenGLAffineSampling);
    const u32* FindCapturePrecisionB(u32 sourceBank, u32 address, bool feedback) const;
    void ResetCapturePresentation();
    void PrepareEngineALayerOperands(u32 y, EngineAPresentationLine& line, DisplayCaptureLayerPixel* pixels);
    bool CapturePresentationFullPrecision = false;

    struct CaptureLine
    {
        u32 Control;
        u32 Line;
        const u32* SourceA;
        const u16* SourceB;
        const DisplayCaptureCompositionPixel* Composition;
        u32 SourceBAddress; // Byte address relative to the start of LCDC VRAM, or NoCaptureAddress.
    };
    static constexpr u32 NoCaptureAddress = ~0u;
    bool ObserveCaptureLines = false;
    // Capture observers with complete independent layer operands can omit the
    // legacy 3D replacement recipe. Native LCD/capture colors are unaffected.
    bool ObserveCapture3DComposition = true;
    const DisplayCaptureCompositionPixel* GetEngineACompositionLine() const;
    void SetCaptureLayers(u32 engine, DisplayCaptureLayerPixel* pixels, bool unwindowed = false,
                          std::array<const AffineTileBounds*, 2> affineBounds = {});
    virtual void ObserveCaptureLine(const CaptureLine&) {}

private:
    friend class SoftRenderer2D;
    friend class SoftRenderer3D;

    u32* Framebuffer[2][2];

    u32* Output3D;
    alignas(8) u32 Output2D[2][256];
    alignas(8) u32 MainPresentationLine[256];
    const u32* MainDisplayLine = Output2D[0];
    std::unique_ptr<NativeCapturePresentation> CapturePresentation;

    const u32* FindSubCapturePresentationLine(u32 line, bool fullPrecision);

    void DrawScanlineA(u32 line, u32* dst);
    void DrawScanlineB(u32 line, u32* dst);

    void DoCapture(u32 line);

    void ApplyMasterBrightness(u16 regval, u32* dst);
    void ExpandColor(u32* dst);
};

}

#endif // GPU_SOFT_H
