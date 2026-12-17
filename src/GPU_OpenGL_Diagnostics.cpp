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

#include <algorithm>
#include <cstring>
#include <utility>
#include "GPU_OpenGL.h"
#include "WideMelon.h"

namespace melonDS
{

int GLRenderer::FinalDebugCaptureWidth() const
{
    return WideMelon::Enabled() ? WideMelon::Width() * ScaleFactor : ScreenW;
}

int GLRenderer::FinalDebugCaptureHeight() const
{
    return WideMelon::Height() * ScaleFactor;
}

void GLRenderer::SetWholeScene2DTimingFrame(u64 frame, bool valid)
{
    WholeSceneTimingFrame = frame;
    WholeSceneTimingFrameValid = valid;
}

WholeScene2DFinalDebugFrame GLRenderer::CaptureRollingFinalDebugMetadata(u64 serial) const
{
    auto fillEngine = [](const GLRenderer2D* renderer) -> WholeScene2DEngineDebugIdentity
    {
        WholeScene2DEngineDebugIdentity identity;
        if (!renderer)
            return identity;

        const auto& trace = renderer->WholeSceneTrace;
        identity.Path = static_cast<int>(renderer->PreparedPresentation.Path);
        identity.ChosenProductKind = static_cast<int>(trace.SourceAChosenProductKind);
        identity.ChosenProductRenderAction = static_cast<int>(trace.SourceAChosenProductRenderAction);
        identity.ChosenProductTex = trace.SourceAChosenProductTex;
        identity.ChosenProductCaptureBank = trace.SourceAChosenProductCaptureBank;
        identity.ChosenProductBackgroundEpochSerial = trace.SourceAChosenProductBackgroundEpochSerial;
        identity.ChosenProductSource3DSerial = trace.SourceAChosenProductSource3DSerial;
        identity.ChosenProductCaptureEventSerial = trace.SourceAChosenProductCaptureEventSerial;
        identity.ChosenProductCapturePresentationHash = trace.SourceAChosenProductCapturePresentationHash;
        identity.ChosenProductCurrentPresentationHash = trace.SourceAChosenProductCurrentPresentationHash;
        identity.RequestCapturePresentationHash = trace.SourceACapturePresentationHash;
        identity.RequestCurrentPresentationHash = trace.SourceACurrentPresentationHash;
        return identity;
    };

    WholeScene2DFinalDebugFrame frame;
    frame.Serial = serial;
    frame.TimingFrameValid = WholeSceneTimingFrameValid;
    frame.TimingFrame = WholeSceneTimingFrame;

    const int finalDispModeA = (DispCntA >> 16) & 0x3;
    const int finalDispModeB = (DispCntB >> 16) & 0x1;
    const int finalScreenSwap = FinalPassConfig.uScreenSwap[0] ? 1 : 0;
    const int finalMainVRAMBank = finalDispModeA == 2 ? static_cast<int>((DispCntA >> 18) & 0x3) : -1;
    bool finalVRAMDisplayUsedEpoch = false;
    const bool finalVRAMDisplayReplacementEligible =
        finalDispModeA == 2 &&
        finalMainVRAMBank >= 0 &&
        CanUseMainVRAMDisplayHighResCaptureReplacement(static_cast<u32>(finalMainVRAMBank),
                                                       nullptr,
                                                       nullptr,
                                                       &finalVRAMDisplayUsedEpoch);
    (void)finalVRAMDisplayUsedEpoch;

    const int finalMainSource =
        FinalPassInvalidCaptureReseed ? 6 :
        (finalDispModeA == 0) ? 0 :
        (finalDispModeA == 1) ? 1 :
        (finalDispModeA == 2 && (Aux0VRAMCap != -1 || finalVRAMDisplayReplacementEligible)) ? 3 :
        (finalDispModeA == 2) ? 4 :
        (finalDispModeA == 3) ? 5 : -1;
    const int finalSubSource = finalDispModeB == 0 ? 0 : 2;
    frame.FinalTopSource = finalScreenSwap ? finalMainSource : finalSubSource;
    frame.FinalBottomSource = finalScreenSwap ? finalSubSource : finalMainSource;

    const auto* rendererA = dynamic_cast<const GLRenderer2D*>(Rend2D_A.get());
    const auto* rendererB = dynamic_cast<const GLRenderer2D*>(Rend2D_B.get());
    frame.EngineA = fillEngine(rendererA);
    frame.EngineB = fillEngine(rendererB);
    if (rendererA)
        rendererA->CaptureAffineOBJDebugEvidence(frame.EngineAAffineOBJ);
    if (rendererB)
        rendererB->CaptureAffineOBJDebugEvidence(frame.EngineBAffineOBJ);
    return frame;
}

void GLRenderer::CaptureRollingFinalDebugFrame(int backbuf)
{
    if (!RollingFinalCapture.IsEnabled() ||
        !RollingFinalCapture.Resize(FinalDebugCaptureWidth(), FinalDebugCaptureHeight()))
        return;

    const GLuint framebuffer = WideMelon::Enabled() ? WideOutputFB[backbuf] : FPOutputFB[backbuf];
    RollingFinalCapture.Capture(framebuffer, CaptureRollingFinalDebugMetadata(0));
}

void GLRenderer::MeasureCaptureNativeLumaDebug(u32 capcnt, u32 dstblock, u32 dstoffset,
                                               int dstwidth, int dstheight, u32 capsize,
                                               GLuint captureFB)
{
    ++CaptureLumaProbeReadbacks;
    const int bufferwidth = (capsize == 0) ? 128 : 256;
    const int bufferheight = (capsize == 0) ? 128 : 256;

    glBindFramebuffer(GL_READ_FRAMEBUFFER, captureFB);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, CaptureLumaProbeFB);
    glBlitFramebuffer(0, 0, bufferwidth * ScaleFactor, bufferheight * ScaleFactor,
                      0, 0, bufferwidth, bufferheight,
                      GL_COLOR_BUFFER_BIT, GL_LINEAR);

    std::vector<u8> pixels((size_t)bufferwidth * bufferheight * 4);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, CaptureLumaProbeFB);
    glReadPixels(0, 0, bufferwidth, bufferheight, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());

    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, captureFB);

    // 128-size captures use a dedicated per-offset buffer starting at row 0;
    // 256-size captures land at dstoffset*64 in the shared bank buffer and can
    // wrap, matching the destination math in DoCapture.
    const int y0 = (capsize == 0) ? 0 : (int)((dstoffset & 3) * 64);
    u64 sum = 0;
    u64 count = 0;
    for (int row = 0; row < dstheight; row++)
    {
        const int y = (y0 + row) & (bufferheight - 1);
        const u8* line = &pixels[(size_t)y * bufferwidth * 4];
        for (int x = 0; x < dstwidth; x++)
        {
            sum += line[x * 4 + 0];
            sum += line[x * 4 + 1];
            sum += line[x * 4 + 2];
        }
        count += (u64)dstwidth * 3;
    }

    LastCaptureNativeLumaDebug.Valid = true;
    LastCaptureNativeLumaDebug.CaptureCnt = capcnt;
    LastCaptureNativeLumaDebug.DstBlock = dstblock;
    LastCaptureNativeLumaDebug.DstOffset = dstoffset;
    LastCaptureNativeLumaDebug.LumaX1000 = count ? (int)((sum * 1000) / count) : 0;
}

bool GLRenderer::ReadFinalDebugFrameFromFramebuffer(int framebuffer,
                                                    u64 serial,
                                                    WholeScene2DFinalDebugFrame& frame,
                                                    std::string* status)
{
    frame = {};

    if (framebuffer < 0 || framebuffer >= 2 || FPOutputFB[framebuffer] == 0)
    {
        if (status)
            *status = "Final output framebuffer is unavailable.";
        return false;
    }

    GLint prevReadFB = 0;
    GLint prevReadBuffer = GL_COLOR_ATTACHMENT0;
    GLint prevPackAlignment = 4;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevReadFB);
    glGetIntegerv(GL_READ_BUFFER, &prevReadBuffer);
    glGetIntegerv(GL_PACK_ALIGNMENT, &prevPackAlignment);

    frame = CaptureRollingFinalDebugMetadata(serial);
    frame.Width = FinalDebugCaptureWidth();
    frame.Height = FinalDebugCaptureHeight();
    const size_t pixelCount = static_cast<size_t>(frame.Width) *
                              static_cast<size_t>(frame.Height);
    frame.TopRGBA.resize(pixelCount);
    frame.BottomRGBA.resize(pixelCount);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, WideMelon::Enabled() ? WideOutputFB[framebuffer] : FPOutputFB[framebuffer]);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);

    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glReadPixels(0,
                 0,
                 frame.Width,
                 frame.Height,
                 GL_RGBA,
                 GL_UNSIGNED_BYTE,
                 frame.TopRGBA.data());

    glReadBuffer(GL_COLOR_ATTACHMENT1);
    glReadPixels(0,
                 0,
                 frame.Width,
                 frame.Height,
                 GL_RGBA,
                 GL_UNSIGNED_BYTE,
                 frame.BottomRGBA.data());

    glPixelStorei(GL_PACK_ALIGNMENT, prevPackAlignment);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, prevReadFB);
    glReadBuffer(prevReadBuffer);

    if (status)
    {
        *status = "Read current final output frame from buffer ";
        *status += std::to_string(framebuffer);
        *status += ".";
    }
    return true;
}

bool GLRenderer::SetWholeScene2DRollingDebugCapture(bool enabled,
                                                    int frameCount,
                                                    std::string* status)
{
    return RollingFinalCapture.SetEnabled(enabled, frameCount, FinalDebugCaptureWidth(),
                                         FinalDebugCaptureHeight(), ScreenH, status);
}

bool GLRenderer::ReadWholeScene2DCurrentFinalDebugFrame(WholeScene2DFinalDebugFrame& frame,
                                                        std::string* status)
{
    return ReadFinalDebugFrameFromFramebuffer(BackBuffer ^ 1, 0, frame, status);
}

bool GLRenderer::ReadWholeScene2DRollingDebugFrames(std::vector<WholeScene2DFinalDebugFrame>& frames,
                                                    std::string* status)
{
    return RollingFinalCapture.Read(frames, status);
}

std::string GLRenderer::DescribeFinalScreenSource(int layer) const
{
    int engineALines = 0;
    int engineBLines = 0;

    for (int line = 0; line < 192; line++)
    {
        const bool swapped = FinalPassConfig.uScreenSwap[line] != 0;
        const bool sourceIsEngineA = (layer == 0) ? swapped : !swapped;
        if (sourceIsEngineA)
            engineALines++;
        else
            engineBLines++;
    }

    if (engineALines == 192)
        return "engine A/main";
    if (engineBLines == 192)
        return "engine B/sub";

    return "mixed: engine A/main " + std::to_string(engineALines) +
           " lines, engine B/sub " + std::to_string(engineBLines) + " lines";
}

std::string GLRenderer::DescribeMainDisplayRoute() const
{
    const u32 modeA = (DispCntA >> 16) & 0x3;
    if (modeA == 0)
        return "engine A display disabled";
    if (modeA == 1)
        return "engine A BG/OBJ compositor output";
    if (modeA == 3)
        return "engine A display FIFO";

    const u32 vrambank = (DispCntA >> 18) & 0x3;
    std::string route = "engine A VRAM display: bank ";
    route += static_cast<char>('A' + vrambank);
    route += " / LCDC ";
    route += (GPU.VRAMMap_LCDC & (1u << vrambank)) ? "mapped" : "not mapped";

    if (Aux0VRAMCap >= 0)
    {
        route += ", tracked capture layer ";
        route += std::to_string(Aux0VRAMCap);
    }
    else
        route += ", no tracked capture layer";

    return route;
}

std::string GLRenderer::DescribeLastDisplayCapture() const
{
    if (!LastDisplayCaptureDebug.Valid)
        return "none since renderer reset";

    auto dstModeName = [](u32 mode) -> const char*
    {
        switch (mode)
        {
        case 0: return "source A only";
        case 1: return "source B only";
        case 2: return "source A+B blend";
        case 3: return "source A+B blend";
        default: return "unknown";
        }
    };

    const auto& cap = LastDisplayCaptureDebug;
    char capcntText[9];
    snprintf(capcntText, sizeof(capcntText), "%08X", cap.CaptureCnt);

    std::string text;
    text += "DISPCAPCNT: 0x";
    text += capcntText;
    text += "\n  destination: bank ";
    text += static_cast<char>('A' + cap.DstBlock);
    text += ", offset ";
    text += std::to_string(cap.DstOffset);
    text += ", size ";
    text += std::to_string(cap.DstWidth) + "x" + std::to_string(cap.DstHeight);
    text += ", captured lines ";
    text += std::to_string(cap.YStart) + "-" + std::to_string(cap.YEnd);

    text += "\n  mode: ";
    text += dstModeName(cap.DstMode);
    text += ", EVA ";
    text += std::to_string(cap.EVA);
    text += ", EVB ";
    text += std::to_string(cap.EVB);

    text += "\n  source A: ";
    text += cap.SrcA ? "3D renderer output" : "engine A 2D output";

    text += "\n  source B: ";
    if (cap.SrcB)
        text += "display FIFO";
    else
    {
        text += "VRAM bank ";
        text += static_cast<char>('A' + cap.SrcBBlock);
        text += ", offset ";
        text += std::to_string(cap.SrcBOffset);
    }

    text += "\n  source B used by mode: ";
    text += cap.UsesSrcB ? "yes" : "no";
    text += ", tracked capture input: ";
    if (cap.SrcBUsesTrackedCapture)
    {
        text += "yes, layer ";
        text += std::to_string(cap.SrcBTrackedLayer);
        text += cap.SrcBSameDstBank ? " (same destination bank blit)" : " (different bank)";
    }
    else
        text += "no";

    return text;
}

bool GLRenderer::ReadWholeScene2DDebugView(int screen,
                                           WholeScene2DDebugView view,
                                           int& width,
                                           int& height,
                                           std::vector<u32>& rgba,
                                           std::string* status,
                                           WholeScene2DDebugReadContext* context)
{
    auto fixedBankIndex = [](WholeScene2DDebugView view,
                             WholeScene2DDebugView first) -> int
    {
        const int index = static_cast<int>(view) - static_cast<int>(first);
        return (index >= 0 && index < 4) ? index : -1;
    };
    auto readTexture2D = [&](GLuint tex,
                             int texWidth,
                             int texHeight) -> bool
    {
        if (!tex || texWidth <= 0 || texHeight <= 0)
            return false;

        GLint prevActiveTexture = GL_TEXTURE0;
        GLint prevBinding = 0;
        GLint prevPackAlignment = 4;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTexture);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevBinding);
        glGetIntegerv(GL_PACK_ALIGNMENT, &prevPackAlignment);

        width = texWidth;
        height = texHeight;
        rgba.resize(static_cast<size_t>(width) * height);
        glBindTexture(GL_TEXTURE_2D, tex);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());

        glPixelStorei(GL_PACK_ALIGNMENT, prevPackAlignment);
        glBindTexture(GL_TEXTURE_2D, prevBinding);
        glActiveTexture(prevActiveTexture);
        return true;
    };
    auto readFramebuffer = [&](GLuint fb,
                               int fbWidth,
                               int fbHeight) -> bool
    {
        if (!fb || fbWidth <= 0 || fbHeight <= 0)
            return false;

        GLint prevReadFB = 0;
        GLint prevReadBuffer = GL_COLOR_ATTACHMENT0;
        GLint prevPackAlignment = 4;
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevReadFB);
        glGetIntegerv(GL_READ_BUFFER, &prevReadBuffer);
        glGetIntegerv(GL_PACK_ALIGNMENT, &prevPackAlignment);

        width = fbWidth;
        height = fbHeight;
        rgba.resize(static_cast<size_t>(width) * height);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());

        glPixelStorei(GL_PACK_ALIGNMENT, prevPackAlignment);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, prevReadFB);
        glReadBuffer(prevReadBuffer);
        return true;
    };
    auto appendEventStatus = [](std::string& text,
                                const sHighResDisplayCaptureEvent& event)
    {
        text += "\n  event valid: ";
        text += event.Valid ? "yes" : "no";
        text += "\n  event serial: ";
        text += std::to_string(event.Serial);
        text += "\n  source 3D serial: ";
        text += std::to_string(event.Source3DSerial);
        text += "\n  source 3D scene hash: ";
        text += std::to_string(event.Source3DSceneHash);
        text += "\n  source presentation hash: ";
        text += std::to_string(event.SourcePresentationHash);
        text += "\n  source kind: ";
        text += std::to_string(static_cast<u32>(event.SourceKind));
        text += "\n  product mask: ";
        text += std::to_string(event.ProductMask);
        text += "\n  reject reason: ";
        text += std::to_string(static_cast<u32>(event.RejectReason));
        text += "\n  destination: bank ";
        text += static_cast<char>('A' + event.DstBlock);
        text += ", offset ";
        text += std::to_string(event.DstOffset);
        text += "\n  route bottom: ";
        text += event.MainEngineFinalBottom ? "yes" : "no";
    };

    if(view==WholeScene2DDebugView::Expanded3D)
    {
        const bool read=WideMelon::Enabled()&&readTexture2D(WideOutputTex3D,WideMelon::Width()*WideSourceScale,WideMelon::Height()*WideSourceScale);
        if(status)*status=read?"Expanded 3D raster before 2D composition.":"No expanded 3D raster is available.";
        return read;
    }
    if(view==WholeScene2DDebugView::FinalUpscaleInputTop||view==WholeScene2DDebugView::FinalUpscaleInputBottom)
    {
        const u32 physical=view==WholeScene2DDebugView::FinalUpscaleInputTop?0u:1u;
        const bool read=PhysicalFinalPostprocessApplied&&readTexture2D(PhysicalFinalNativeTex[physical],256,192);
        if(status)*status=read?"Physical native input to final-screen filtering; screen selector ignored.":
            "No completed physical final-screen filter input is available.";
        return read;
    }
    const int rawBank = fixedBankIndex(view, WholeScene2DDebugView::MainVRAMDisplayRawBank0);
    if (rawBank >= 0)
    {
        width = 256;
        height = 192;
        rgba.assign(static_cast<size_t>(width) * height, 0xFF000000u);

        const u16* vram = reinterpret_cast<const u16*>(GPU.VRAM[rawBank]);
        auto expand5 = [](u16 value) -> u32
        {
            return (value << 3) | (value >> 2);
        };

        for (int y = 0; y < height; y++)
        {
            for (int x = 0; x < width; x++)
            {
                const u16 pixel = vram[y * width + x];
                const u32 r = expand5(pixel & 0x1Fu);
                const u32 g = expand5((pixel >> 5) & 0x1Fu);
                const u32 b = expand5((pixel >> 10) & 0x1Fu);
                rgba[static_cast<size_t>(y) * width + x] =
                    r | (g << 8) | (b << 16) | 0xFF000000u;
            }
        }

        if (status)
        {
            const bool mapped = (GPU.VRAMMap_LCDC & (1u << rawBank)) != 0;
            *status = "Raw native-resolution CPU VRAM interpreted as a 256x192 display image.";
            *status += "\n  screen selector: ignored";
            *status += "\n  bank: ";
            *status += static_cast<char>('A' + rawBank);
            *status += mapped ? " mapped to LCDC" : " not mapped to LCDC";
            *status += "\n  main display route: ";
            *status += DescribeMainDisplayRoute();
        }
        return true;
    }

    const int captureOutputBank =
        fixedBankIndex(view, WholeScene2DDebugView::CaptureOutput256Bank0);
    if (captureOutputBank >= 0)
    {
        if (!CaptureOutput256Valid[captureOutputBank])
        {
            if (status)
            {
                *status = "No valid high-resolution 256x256 capture output for bank ";
                *status += static_cast<char>('A' + captureOutputBank);
                *status += ".";
            }
            return false;
        }

        if (!readFramebuffer(CaptureOutput256FB[captureOutputBank],
                             256 * ScaleFactor,
                             256 * ScaleFactor))
        {
            if (status)
                *status = "Capture output framebuffer is unavailable.";
            return false;
        }

        if (status)
        {
            *status = "High-resolution 256x256 display-capture output layer.";
            *status += "\n  screen selector: ignored";
            *status += "\n  bank: ";
            *status += static_cast<char>('A' + captureOutputBank);
            *status += "\n  size: ";
            *status += std::to_string(width) + "x" + std::to_string(height);
            appendEventStatus(*status, HighResDisplayCapture256Event[captureOutputBank]);
        }
        return true;
    }

    const int fullProductBank =
        fixedBankIndex(view, WholeScene2DDebugView::HighResDisplayCaptureFullBank0);
    if (fullProductBank >= 0)
    {
        const auto& event = HighResDisplayCapture256Event[fullProductBank];
        if (!event.Valid || !(event.ProductMask & HighResCaptureProductFullEquivalent))
        {
            if (status)
            {
                *status = "No valid full-equivalent high-resolution capture product for bank ";
                *status += static_cast<char>('A' + fullProductBank);
                *status += ".";
                appendEventStatus(*status, event);
            }
            return false;
        }
        if (!readTexture2D(HighResDisplayCaptureFullTex[fullProductBank], ScreenW, ScreenH))
        {
            if (status)
                *status = "Full-equivalent capture product texture is unavailable.";
            return false;
        }

        if (status)
        {
            *status = "High-resolution full-equivalent display-capture product.";
            *status += "\n  screen selector: ignored";
            *status += "\n  bank: ";
            *status += static_cast<char>('A' + fullProductBank);
            *status += "\n  size: ";
            *status += std::to_string(width) + "x" + std::to_string(height);
            appendEventStatus(*status, event);
        }
        return true;
    }

    const int backgroundProductBank =
        fixedBankIndex(view, WholeScene2DDebugView::HighResDisplayCaptureBackgroundBank0);
    if (backgroundProductBank >= 0)
    {
        const auto& event = HighResDisplayCapture256Event[backgroundProductBank];
        if (!event.Valid || !(event.ProductMask & HighResCaptureProductBackground3DUnderlay))
        {
            if (status)
            {
                *status = "No valid background/3D-underlay capture product for bank ";
                *status += static_cast<char>('A' + backgroundProductBank);
                *status += ".";
                appendEventStatus(*status, event);
            }
            return false;
        }
        if (!readTexture2D(HighResDisplayCaptureBackgroundTex[backgroundProductBank], ScreenW, ScreenH))
        {
            if (status)
                *status = "Background/3D-underlay capture product texture is unavailable.";
            return false;
        }

        if (status)
        {
            *status = "High-resolution background/3D-underlay display-capture product.";
            *status += "\n  screen selector: ignored";
            *status += "\n  bank: ";
            *status += static_cast<char>('A' + backgroundProductBank);
            *status += "\n  size: ";
            *status += std::to_string(width) + "x" + std::to_string(height);
            appendEventStatus(*status, event);
        }
        return true;
    }

    const int fixedEpochBank =
        fixedBankIndex(view, WholeScene2DDebugView::MainVRAMDisplayEpochBank0);
    if (fixedEpochBank >= 0)
    {
        const auto& epoch = MainVRAMDisplayEpoch[fixedEpochBank];
        if (!epoch.Valid || !MainVRAMDisplayEpochTex[fixedEpochBank])
        {
            if (status)
            {
                *status = "No valid main VRAM display epoch texture for bank ";
                *status += static_cast<char>('A' + fixedEpochBank);
                *status += ".";
            }
            return false;
        }
        if (!readTexture2D(MainVRAMDisplayEpochTex[fixedEpochBank], ScreenW, ScreenH))
        {
            if (status)
                *status = "Main VRAM display epoch texture is unavailable.";
            return false;
        }

        if (status)
        {
            *status = "Main VRAM display epoch texture before dirty-row native overlay.";
            *status += "\n  screen selector: ignored";
            *status += "\n  bank: ";
            *status += static_cast<char>('A' + fixedEpochBank);
            *status += "\n  size: ";
            *status += std::to_string(width) + "x" + std::to_string(height);
            *status += "\n  serial: ";
            *status += std::to_string(epoch.Serial);
            *status += "\n  source 3D serial: ";
            *status += std::to_string(epoch.Source3DSerial);
            *status += "\n  source 3D scene hash: ";
            *status += std::to_string(epoch.Source3DSceneHash);
            *status += "\n  source presentation hash: ";
            *status += std::to_string(epoch.SourcePresentationHash);
            *status += "\n  source kind: ";
            *status += std::to_string(static_cast<u32>(epoch.SourceKind));
            *status += "\n  product mask: ";
            *status += std::to_string(epoch.ProductMask);
            *status += "\n  dirty rows: ";
            if (epoch.HasDirtyRows)
                *status += std::to_string(epoch.DirtyYStart) + "-" + std::to_string(epoch.DirtyYEnd);
            else
                *status += "none";
        }
        return true;
    }

    if (view == WholeScene2DDebugView::MainVRAMDisplayRaw)
    {
        width = 256;
        height = 192;
        rgba.clear();

        const u32 finalDispModeA = (DispCntA >> 16) & 0x3u;
        if (finalDispModeA != 2)
        {
            if (status)
                *status = "Main engine is not currently using VRAM display mode.";
            return false;
        }

        const u32 displayBank = (DispCntA >> 18) & 0x3u;
        if (displayBank >= 4)
        {
            if (status)
                *status = "Main VRAM display bank is invalid.";
            return false;
        }

        rgba.assign(static_cast<size_t>(width) * height, 0xFF000000u);
        const bool mapped = (GPU.VRAMMap_LCDC & (1u << displayBank)) != 0;
        if (mapped)
        {
            const u16* vram = reinterpret_cast<const u16*>(GPU.VRAM[displayBank]);
            auto expand5 = [](u16 value) -> u32
            {
                return (value << 3) | (value >> 2);
            };

            for (int y = 0; y < height; y++)
            {
                for (int x = 0; x < width; x++)
                {
                    const u16 pixel = vram[y * width + x];
                    const u32 r = expand5(pixel & 0x1Fu);
                    const u32 g = expand5((pixel >> 5) & 0x1Fu);
                    const u32 b = expand5((pixel >> 10) & 0x1Fu);
                    rgba[static_cast<size_t>(y) * width + x] =
                        r | (g << 8) | (b << 16) | 0xFF000000u;
                }
            }
        }

        if (status)
        {
            *status = "Raw native-resolution CPU VRAM selected by main engine VRAM display.";
            *status += "\n  screen selector: ignored";
            *status += "\n  bank: ";
            *status += static_cast<char>('A' + displayBank);
            *status += mapped ? " mapped" : " not mapped";
            *status += "\n  size: 256x192";
            *status += "\n  output 3D serial: ";
            *status += std::to_string(Output3DSerial);
            if (WholeSceneDebugViewsActive.load(std::memory_order_relaxed))
            {
                const auto& debug = VRAMDisplayWriteDebug;
                *status += "\n  VRAM writes this frame: ";
                *status += std::to_string(debug.WriteCount);
                *status += " total, ";
                *status += std::to_string(debug.ChangedWriteCount);
                *status += " changed";
                *status += "\n  visible display-bank writes: ";
                *status += std::to_string(debug.DisplayWriteCount);
                *status += " total, ";
                *status += std::to_string(debug.DisplayChangedWriteCount);
                *status += " changed";
                *status += "\n  visible changed rows: ";
                if (debug.DisplayDirtyYStart < debug.DisplayDirtyYEnd)
                    *status += std::to_string(debug.DisplayDirtyYStart) + "-" +
                               std::to_string(debug.DisplayDirtyYEnd);
                else
                    *status += "none";
            }
            else
            {
                *status += "\n  VRAM write coverage: inactive because whole-scene debug views are disabled";
            }
            *status += "\n  main display route: ";
            *status += DescribeMainDisplayRoute();
        }
        return true;
    }

    if (view == WholeScene2DDebugView::FinalTop || view == WholeScene2DDebugView::FinalBottom)
    {
        const int layer = (view == WholeScene2DDebugView::FinalTop) ? 0 : 1;
        width = WideMelon::DisplayWidth(layer) * ScaleFactor;
        height = WideMelon::DisplayHeight(layer) * ScaleFactor;
        rgba.clear();

        if (width <= 0 || height <= 0)
        {
            if (status)
                *status = "Final physical screen output is not currently available.";
            return false;
        }

        const int frontbuf = BackBuffer ^ 1;
        const int storageWidth = WideMelon::Width() * ScaleFactor;
        const int storageHeight = WideMelon::Height() * ScaleFactor;
        std::vector<u32> layers(storageWidth * storageHeight * 2);

        GLint prevActiveTexture = GL_TEXTURE0;
        GLint prevArrayBinding = 0;
        GLint prevPackAlignment = 4;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTexture);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &prevArrayBinding);
        glGetIntegerv(GL_PACK_ALIGNMENT, &prevPackAlignment);

        glBindTexture(GL_TEXTURE_2D_ARRAY,
                      WideMelon::Enabled() ? WideOutputTex[frontbuf] : FPOutputTex[frontbuf]);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glGetTexImage(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, GL_UNSIGNED_BYTE, layers.data());

        glPixelStorei(GL_PACK_ALIGNMENT, prevPackAlignment);
        glBindTexture(GL_TEXTURE_2D_ARRAY, prevArrayBinding);
        glActiveTexture(prevActiveTexture);

        const size_t pixelsPerLayer = static_cast<size_t>(storageWidth) * storageHeight;
        const int left = (storageWidth - width) / 2;
        rgba.resize(static_cast<size_t>(width) * height);
        for (int y = 0; y < height; y++)
            std::copy_n(layers.data() + pixelsPerLayer * layer + (y + (storageHeight - height) / 2) * storageWidth + left,
                        width, rgba.data() + y * width);

        if (status)
        {
            *status = (layer == 0)
                ? "Renderer top output after widescreen composition, with side padding cropped."
                : "Renderer bottom output after widescreen composition, with side padding cropped.";

            *status += "\nFinal output";
            *status += (layer == 0) ? "\n  top source: " : "\n  bottom source: ";
            *status += DescribeFinalScreenSource(layer);
            *status += "\n  screen selector: ignored for final physical views";
            *status += "\n  main display route: ";
            *status += DescribeMainDisplayRoute();

            auto* rendA = dynamic_cast<GLRenderer2D*>(Rend2D_A.get());
            auto* rendB = dynamic_cast<GLRenderer2D*>(Rend2D_B.get());
            if (rendA || rendB)
            {
                *status += "\n\nEngine states";
                *status += "\n  A/main: ";
                *status += rendA ? rendA->DescribeWholeSceneScaleState(context) : "unavailable";
                *status += "\n  B/sub: ";
                *status += rendB ? rendB->DescribeWholeSceneScaleState(context) : "unavailable";
            }

            *status += "\n\nLast display capture\n  ";
            *status += DescribeLastDisplayCapture();
        }
        return true;
    }

    auto* rend2d = dynamic_cast<GLRenderer2D*>((screen == 0) ? Rend2D_A.get() : Rend2D_B.get());
    if (!rend2d)
    {
        width = 0;
        height = 0;
        rgba.clear();
        if (status)
            *status = "The selected screen does not use the OpenGL 2D renderer.";
        return false;
    }

    return rend2d->ReadWholeSceneDebugView(view, width, height, rgba, status, context);
}

bool GLRenderer::SetWholeScene2DDebugPoison(bool source3D,
                                            bool native3DResolve,
                                            bool native3DResolveAlpha,
                                            std::string* status)
{
    auto* rendA = dynamic_cast<GLRenderer2D*>(Rend2D_A.get());
    auto* rendB = dynamic_cast<GLRenderer2D*>(Rend2D_B.get());
    if (!rendA && !rendB)
    {
        if (status)
            *status = "The active OpenGL renderer does not provide whole-scene 2D debug poison controls.";
        return false;
    }

    if (rendA)
        rendA->SetWholeSceneDebugPoison(source3D, native3DResolve, native3DResolveAlpha);
    if (rendB)
        rendB->SetWholeSceneDebugPoison(source3D, native3DResolve, native3DResolveAlpha);

    if (status)
    {
        *status = "Whole-scene 2D debug poison updated. Source 3D poison: ";
        *status += source3D ? "on" : "off";
        *status += ". Native 3D resolve poison: ";
        *status += native3DResolve ? "on" : "off";
        *status += ". Native 3D resolve alpha force: ";
        *status += native3DResolveAlpha ? "on." : "off.";
    }
    return true;
}

bool GLRenderer::SetWholeScene2DDebugViewsActive(bool active,
                                                 std::string* status)
{
    WholeSceneDebugViewsActive.store(active, std::memory_order_relaxed);

    auto* rendA = dynamic_cast<GLRenderer2D*>(Rend2D_A.get());
    auto* rendB = dynamic_cast<GLRenderer2D*>(Rend2D_B.get());
    if (!rendA && !rendB)
    {
        if (status)
            *status = "The active OpenGL renderer does not provide whole-scene 2D debug view controls.";
        return false;
    }

    if (rendA)
        rendA->SetWholeSceneDebugViewsActive(active);
    if (rendB)
        rendB->SetWholeSceneDebugViewsActive(active);

    if (status)
    {
        *status = "Whole-scene 2D debug views ";
        *status += active ? "enabled." : "disabled.";
    }
    return true;
}

void GLRenderer::AppendWholeSceneFrameTimingCSVHeader(std::string& header)
{
    auto add = [&header](const char* name)
    {
        if (!header.empty())
            header += ",";
        header += name;
    };
    auto addName = [&header](const std::string& name)
    {
        if (!header.empty())
            header += ",";
        header += name;
    };
    auto addPhase = [&header](const char* name)
    {
        if (!header.empty())
            header += ",";
        header += name;
        header += "_us";
        header += ",";
        header += name;
        header += "_max_us";
        header += ",";
        header += name;
        header += "_count";
    };

    addPhase("phase_draw_scanline");
    addPhase("phase_draw_sprites");
    addPhase("phase_render_screen");
    addPhase("phase_do_capture");
    addPhase("phase_start_3d");
    addPhase("phase_finish_3d");
    addPhase("phase_restart_3d");
    addPhase("phase_vblank");
    addPhase("phase_vblank_end");
    add("renderer_capture_cnt");
    add("gpu_capture_cnt");
    add("gpu_capture_enable");
    add("last_capture_valid");
    add("last_capture_cnt");
    add("last_capture_ystart");
    add("last_capture_yend");
    add("last_capture_dst_width");
    add("last_capture_dst_height");
    add("last_capture_src_a");
    add("last_capture_src_b");
    add("last_capture_dst_block");
    add("last_capture_dst_offset");
    add("last_capture_cap_size");
    add("last_capture_dst_mode");
    add("last_capture_eva");
    add("last_capture_evb");
    add("last_capture_native_luma_valid");
    add("capture_luma_probe_enabled");
    add("capture_luma_probe_readbacks");
    add("last_capture_native_luma_x1000");
    add("last_capture_native_luma_dst_block");
    add("capture256_valid_mask");
    add("capture256_full_source_a_mask");
    add("output_3d_serial");
    add("output_3d_scene_hash");
    add("capture_event_serial");
    add("capture_event_source_3d_serial");
    add("capture_event_source_3d_scene_hash");
    add("capture_event_valid_mask");
    add("capture_event_clean3d_mask");
    add("capture_event_clean_2d_output_mask");
    add("capture_event_background_product_mask");
    add("capture_event_full_product_mask");
    add("capture_event_source_kind");
    add("capture_event_product_mask");
    add("capture_event_reject_reason");
    add("capture_event_dst_block");
    add("capture_event_dst_offset");
    add("capture_event_screen_swap");
    add("capture_event_route_bottom");
    add("capture_event_source_layer_enable");
    add("capture_event_source_bitmap_mask");
    add("capture_event_source_direct3d");
    add("capture_event_source_obj");
    add("capture_event_source_path");
    add("capture_event_source_y_start");
    add("capture_event_source_y_end");
    add("capture_event_source_visible_bg_layers");
    add("capture_event_source_bg_layer_types");
    add("capture_event_source_full_whole_scene");
    add("capture_event_source_direct3d_only_background");
    add("capture_event_source_text_bg_shape_full_equivalent");
    add("capture_event_source_text_bg_full_equivalent");
    add("capture_event_source_obj_only_dirty_or_partial");
    add("capture_event_source_presentation_hash");
    add("capture_event_final_native_source");
    add("capture_event_hybrid_product_suppressed");
    add("final_disp_mode_a");
    add("final_disp_mode_b");
    add("final_screen_swap");
    add("final_master_brightness_a");
    add("final_master_brightness_b");
    add("final_physical_presentation_brightness_mask");
    add("final_physical_presentation_brightness_next_mask");
    add("final_bright_mode_a");
    add("final_bright_mode_b");
    add("final_bright_factor_a");
    add("final_bright_factor_b");
    add("final_main_input_brightness_applied");
    add("final_main_input_effect_owner");
    add("final_main_input_effect_state");
    add("final_main_input_tex");
    add("final_sub_input_brightness_applied");
    add("final_sub_input_effect_owner");
    add("final_sub_input_effect_state");
    add("final_sub_input_tex");
    add("final_main_vram_bank");
    add("final_aux0_vramcap");
    add("final_aux_layer");
    add("final_invalid_capture_reseed");
    add("final_main_source");
    add("final_top_source");
    add("final_bottom_source");
    add("final_vram_display_capture_bank");
    add("final_vram_display_capture_offset");
    add("final_vram_display_capture_match");
    add("final_vram_display_capture_serial");
    add("final_vram_display_capture_product_mask");
    add("final_vram_display_capture_source_kind");
    add("final_vram_display_capture_reject_reason");
    add("final_vram_display_replacement_eligible");
    add("final_vram_display_replacement_reject_reason");
    add("final_vram_display_chosen_bank");
    add("final_vram_display_chosen_serial");
    add("final_vram_display_chosen_source_3d_serial");
    add("final_vram_display_chosen_source_3d_scene_hash");
    add("final_vram_display_chosen_source_presentation_hash");
    add("final_vram_display_chosen_source_kind");
    add("final_vram_display_chosen_product_mask");
    add("final_vram_display_chosen_tex");
    add("final_vram_display_chosen_epoch");
    add("final_vram_display_render_time_bank");
    add("final_vram_display_render_time_eligible");
    add("final_vram_display_render_time_reject_reason");
    add("final_vram_display_render_time_used_epoch");
    add("final_vram_display_render_time_chosen_bank");
    add("final_vram_display_render_time_chosen_serial");
    add("final_vram_display_render_time_chosen_source_3d_serial");
    add("final_vram_display_render_time_chosen_source_3d_scene_hash");
    add("final_vram_display_render_time_chosen_source_presentation_hash");
    add("final_vram_display_render_time_chosen_source_kind");
    add("final_vram_display_render_time_chosen_product_mask");
    add("final_vram_display_render_time_chosen_tex");
    add("final_vram_display_render_time_event_valid");
    add("final_vram_display_render_time_event_serial");
    add("final_vram_display_render_time_event_dst_block");
    add("final_vram_display_render_time_event_dst_offset");
    add("final_vram_display_render_time_event_screen_swap");
    add("final_vram_display_render_time_event_main_final_bottom");
    add("final_vram_display_render_time_event_source_obj");
    add("final_vram_display_render_time_event_source_full_whole_scene");
    add("final_vram_display_render_time_event_source_kind");
    add("final_vram_display_render_time_event_product_mask");
    add("final_vram_display_render_time_event_reject_reason");
    add("final_vram_display_render_time_event_full_tex");
    add("final_vram_display_render_time_event_matches_native_capture");
    add("final_vram_display_render_time_exact_event_route_matches");
    add("final_vram_display_render_time_exact_event_product_available");
    add("final_vram_display_render_time_exact_event_product_usable");
    add("final_vram_display_epoch_valid");
    add("final_vram_display_epoch_used");
    add("final_vram_display_epoch_serial");
    add("final_vram_display_epoch_source_3d_serial");
    add("final_vram_display_epoch_source_3d_scene_hash");
    add("final_vram_display_epoch_source_kind");
    add("final_vram_display_epoch_product_mask");
    add("final_vram_display_epoch_dirty_rows");
    add("final_vram_display_epoch_dirty_y_start");
    add("final_vram_display_epoch_dirty_y_end");
    add("final_vram_display_epoch_invalidation_reason");
    add("final_vram_display_epoch_invalidation_bank");
    add("final_vram_display_epoch_invalidation_start");
    add("final_vram_display_epoch_invalidation_len");
    add("final_vram_display_epoch_invalidation_complete");
    for (int bank = 0; bank < 4; bank++)
    {
        const std::string prefix = "capture_bank" + std::to_string(bank) + "_";
        addName(prefix + "native_valid");
        addName(prefix + "native_capture_cnt");
        addName(prefix + "native_dst_block");
        addName(prefix + "native_dst_offset");
        addName(prefix + "native_cap_size");
        addName(prefix + "native_dst_mode");
        addName(prefix + "native_src_a");
        addName(prefix + "native_src_b");
        addName(prefix + "native_uses_src_b");
        addName(prefix + "native_src_b_block");
        addName(prefix + "native_src_b_offset");
        addName(prefix + "native_src_b_tracked_layer");
        addName(prefix + "native_src_b_same_dst");
        addName(prefix + "native_final_native_source_a");
        addName(prefix + "output256_valid");
        addName(prefix + "event_valid");
        addName(prefix + "event_serial");
        addName(prefix + "event_source_3d_serial");
        addName(prefix + "event_source_3d_scene_hash");
        addName(prefix + "event_source_presentation_hash");
        addName(prefix + "event_source_kind");
        addName(prefix + "event_product_mask");
        addName(prefix + "event_reject_reason");
        addName(prefix + "event_dst_block");
        addName(prefix + "event_dst_offset");
        addName(prefix + "event_screen_swap");
        addName(prefix + "event_main_final_bottom");
        addName(prefix + "event_source_layer_enable");
        addName(prefix + "event_source_bitmap_mask");
        addName(prefix + "event_source_direct3d");
        addName(prefix + "event_source_obj");
        addName(prefix + "event_source_path");
        addName(prefix + "event_source_y_start");
        addName(prefix + "event_source_y_end");
        addName(prefix + "event_source_visible_bg_layers");
        addName(prefix + "event_source_bg_layer_types");
        addName(prefix + "event_source_full_whole_scene");
        addName(prefix + "event_source_direct3d_only_background");
        addName(prefix + "event_source_text_bg_shape_full_equivalent");
        addName(prefix + "event_source_text_bg_full_equivalent");
        addName(prefix + "event_source_obj_only_dirty_or_partial");
        addName(prefix + "full_tex_id");
        addName(prefix + "background_tex_id");
        addName(prefix + "epoch_valid");
        addName(prefix + "epoch_serial");
        addName(prefix + "epoch_source_3d_serial");
        addName(prefix + "epoch_source_3d_scene_hash");
        addName(prefix + "epoch_source_presentation_hash");
        addName(prefix + "epoch_source_kind");
        addName(prefix + "epoch_product_mask");
        addName(prefix + "epoch_screen_swap");
        addName(prefix + "epoch_main_final_bottom");
        addName(prefix + "epoch_dirty_rows");
        addName(prefix + "epoch_dirty_y_start");
        addName(prefix + "epoch_dirty_y_end");
        addName(prefix + "epoch_tex_id");
    }
    add("vram_write_count");
    add("vram_write_changed_count");
    add("vram_write_bank_mask");
    add("vram_write_bytes");
    add("vram_write_changed_bytes");
    add("vram_display_write_bank");
    add("vram_display_write_count");
    add("vram_display_write_changed_count");
    add("vram_display_write_bytes");
    add("vram_display_write_changed_bytes");
    add("vram_display_write_first_offset");
    add("vram_display_write_last_end");
    add("vram_display_write_dirty_y_start");
    add("vram_display_write_dirty_y_end");
    add("physical_final_postprocess_enabled");
    add("physical_final_postprocess_applied");
    add("physical_final_postprocess_reject_reason");
    add("physical_final_native_rows");
    add("physical_final_a_native_input_valid");
    add("physical_final_b_native_input_valid");
    add("physical_final_a_input_path");
    add("physical_final_b_input_path");
    add("final_capture_source_a_kind");
    add("final_capture_source_a_native_sized");
    add("final_capture_source_a_range_valid");
    add("final_capture_source_a_used");
    add("physical_history_unknown_target_count");
    add("physical_history_mixed_target_count");
    AppendWholeScenePhysicalPresentationCSVHeader(header, "physical_top");
    AppendWholeScenePhysicalPresentationCSVHeader(header, "physical_bottom");
}

void GLRenderer::AppendWholeSceneFrameTimingCSVRow(std::string& row) const
{
    auto addInt = [&row](auto value)
    {
        if (!row.empty())
        row += ",";
        row += std::to_string(static_cast<int>(value));
    };
    auto addU64 = [&row](u64 value)
    {
        if (!row.empty())
            row += ",";
        row += std::to_string(value);
    };
    auto addPhase = [&row](const sPhaseTiming& phase)
    {
        if (!row.empty())
            row += ",";
        row += std::to_string(phase.TotalUS);
        row += ",";
        row += std::to_string(phase.MaxUS);
        row += ",";
        row += std::to_string(phase.Count);
    };

    addPhase(WholeSceneFrameTiming.DrawScanline);
    addPhase(WholeSceneFrameTiming.DrawSprites);
    addPhase(WholeSceneFrameTiming.RenderScreen);
    addPhase(WholeSceneFrameTiming.DoCapture);
    addPhase(WholeSceneFrameTiming.Start3D);
    addPhase(WholeSceneFrameTiming.Finish3D);
    addPhase(WholeSceneFrameTiming.Restart3D);
    addPhase(WholeSceneFrameTiming.VBlank);
    addPhase(WholeSceneFrameTiming.VBlankEnd);
    addInt(CaptureCnt);
    addInt(GPU.CaptureCnt);
    addInt(GPU.CaptureEnable);
    addInt(LastDisplayCaptureDebug.Valid);
    addInt(LastDisplayCaptureDebug.CaptureCnt);
    addInt(LastDisplayCaptureDebug.YStart);
    addInt(LastDisplayCaptureDebug.YEnd);
    addInt(LastDisplayCaptureDebug.DstWidth);
    addInt(LastDisplayCaptureDebug.DstHeight);
    addInt(LastDisplayCaptureDebug.SrcA);
    addInt(LastDisplayCaptureDebug.SrcB);
    addInt(LastDisplayCaptureDebug.DstBlock);
    addInt(LastDisplayCaptureDebug.DstOffset);
    addInt(LastDisplayCaptureDebug.CapSize);
    addInt(LastDisplayCaptureDebug.DstMode);
    addInt(LastDisplayCaptureDebug.EVA);
    addInt(LastDisplayCaptureDebug.EVB);
    addInt(LastCaptureNativeLumaDebug.Valid);
    addInt(CaptureLumaProbeEnabled);
    addU64(CaptureLumaProbeReadbacks);
    addInt(LastCaptureNativeLumaDebug.LumaX1000);
    addInt(LastCaptureNativeLumaDebug.DstBlock);
    addInt(DisplayCapture256ValidMask());
    addInt(DisplayCapture256FullSourceAMask());
    addU64(Output3DSerial);
    addU64(Output3DSceneHash);
    addU64(LastHighResDisplayCaptureEvent.Serial);
    addU64(LastHighResDisplayCaptureEvent.Source3DSerial);
    addU64(LastHighResDisplayCaptureEvent.Source3DSceneHash);
    addInt(HighResDisplayCapture256ValidMask());
    addInt(HighResDisplayCapture256SourceKindMask(HighResCaptureSourceKind::CleanOutput3D));
    addInt(HighResDisplayCapture256SourceKindMask(HighResCaptureSourceKind::CleanEngineA2DOutput));
    addInt(HighResDisplayCapture256ProductMask(HighResCaptureProductBackground3DUnderlay));
    addInt(HighResDisplayCapture256ProductMask(HighResCaptureProductFullEquivalent));
    addInt(LastHighResDisplayCaptureEvent.SourceKind);
    addInt(LastHighResDisplayCaptureEvent.ProductMask);
    addInt(LastHighResDisplayCaptureEvent.RejectReason);
    addInt(LastHighResDisplayCaptureEvent.DstBlock);
    addInt(LastHighResDisplayCaptureEvent.DstOffset);
    addInt(LastHighResDisplayCaptureEvent.ScreenSwap);
    addInt(LastHighResDisplayCaptureEvent.MainEngineFinalBottom);
    addInt(LastHighResDisplayCaptureEvent.SourceLayerEnable);
    addInt(LastHighResDisplayCaptureEvent.SourceVisibleBitmapMask);
    addInt(LastHighResDisplayCaptureEvent.SourceDirect3DVisible);
    addInt(LastHighResDisplayCaptureEvent.SourceOBJVisible);
    addInt(LastHighResDisplayCaptureEvent.SourceWholeScenePath);
    addInt(LastHighResDisplayCaptureEvent.SourceWholeSceneYStart);
    addInt(LastHighResDisplayCaptureEvent.SourceWholeSceneYEnd);
    addInt(LastHighResDisplayCaptureEvent.SourceVisibleBGLayers);
    addInt(LastHighResDisplayCaptureEvent.SourceBGLayerTypes);
    addInt(LastHighResDisplayCaptureEvent.SourceRenderedFullWholeScene);
    addInt(LastHighResDisplayCaptureEvent.SourceDirect3DOnlyBackground);
    addInt(LastHighResDisplayCaptureEvent.SourceTextBGShapeFullEquivalent);
    addInt(LastHighResDisplayCaptureEvent.SourceTextBGFullEquivalent);
    addInt(LastHighResDisplayCaptureEvent.SourceOBJOnlyDirtyOrPartial);
    addU64(LastHighResDisplayCaptureEvent.SourcePresentationHash);
    addInt(LastDisplayCaptureDebug.FinalNativeSourceA);
    addInt(LastHighResDisplayCaptureEvent.RejectReason ==
           HighResCaptureRejectReason::FinalNativePostprocessSource);

    const int finalDispModeA = (DispCntA >> 16) & 0x3;
    const int finalDispModeB = (DispCntB >> 16) & 0x1;
    const int finalScreenSwap = FinalPassConfig.uScreenSwap[0] ? 1 : 0;
    const int finalMainVRAMBank = finalDispModeA == 2 ? static_cast<int>((DispCntA >> 18) & 0x3) : -1;
    const int finalAuxLayer =
        (finalDispModeA == 2 && Aux0VRAMCap != -1) ? (Aux0VRAMCap >> 2) :
        (finalDispModeA == 3) ? 1 :
        (finalDispModeA == 2) ? 0 : -1;

    // Final VRAM-display replacement reject reasons:
    // 0 eligible, 1 not main VRAM display, 2 no tracked capture source,
    // 3 invalid tracked bank, 4 no matching full-display event,
    // 5 capture event itself rejected, 6 missing full-equivalent product,
    // 7 unsupported product source kind, 8 mixed/OBJ full-frame capture,
    // 9 no valid main VRAM display epoch, 10 full native dirty-row coverage,
    // 11 guaranteed full-screen black brightness endpoint.
    int finalVRAMDisplayCaptureBank = -1;
    int finalVRAMDisplayCaptureOffset = -1;
    int finalVRAMDisplayCaptureMatch = 0;
    u64 finalVRAMDisplayCaptureSerial = 0;
    u32 finalVRAMDisplayCaptureProductMask = 0;
    u32 finalVRAMDisplayCaptureSourceKind = static_cast<u32>(HighResCaptureSourceKind::None);
    u32 finalVRAMDisplayCaptureRejectReason = static_cast<u32>(HighResCaptureRejectReason::None);
    int finalVRAMDisplayReplacementEligible = 0;
    int finalVRAMDisplayReplacementRejectReason = 0;
    int finalVRAMDisplayChosenBank = -1;
    u64 finalVRAMDisplayChosenSerial = 0;
    u64 finalVRAMDisplayChosenSource3DSerial = 0;
    u32 finalVRAMDisplayChosenSource3DSceneHash = 0;
    u32 finalVRAMDisplayChosenSourcePresentationHash = 0;
    u32 finalVRAMDisplayChosenSourceKind = static_cast<u32>(HighResCaptureSourceKind::None);
    u32 finalVRAMDisplayChosenProductMask = 0;
    int finalVRAMDisplayChosenTex = 0;
    int finalVRAMDisplayChosenEpoch = 0;
    int finalVRAMDisplayEpochValid = 0;
    int finalVRAMDisplayEpochUsed = 0;
    u64 finalVRAMDisplayEpochSerial = 0;
    u64 finalVRAMDisplayEpochSource3DSerial = 0;
    u32 finalVRAMDisplayEpochSource3DSceneHash = 0;
    u32 finalVRAMDisplayEpochSourceKind = static_cast<u32>(HighResCaptureSourceKind::None);
    u32 finalVRAMDisplayEpochProductMask = 0;
    int finalVRAMDisplayEpochDirtyRows = 0;
    int finalVRAMDisplayEpochDirtyYStart = -1;
    int finalVRAMDisplayEpochDirtyYEnd = -1;
    bool finalVRAMDisplayUsedEpoch = false;

    if (finalMainVRAMBank >= 0 && finalMainVRAMBank < 4)
    {
        const auto& epoch = MainVRAMDisplayEpoch[finalMainVRAMBank];
        finalVRAMDisplayEpochValid = epoch.Valid ? 1 : 0;
        finalVRAMDisplayEpochSerial = epoch.Serial;
        finalVRAMDisplayEpochSource3DSerial = epoch.Source3DSerial;
        finalVRAMDisplayEpochSource3DSceneHash = epoch.Source3DSceneHash;
        finalVRAMDisplayEpochSourceKind = static_cast<u32>(epoch.SourceKind);
        finalVRAMDisplayEpochProductMask = epoch.ProductMask;
        finalVRAMDisplayEpochDirtyRows = epoch.HasDirtyRows ? 1 : 0;
        finalVRAMDisplayEpochDirtyYStart = epoch.HasDirtyRows ? static_cast<int>(epoch.DirtyYStart) : -1;
        finalVRAMDisplayEpochDirtyYEnd = epoch.HasDirtyRows ? static_cast<int>(epoch.DirtyYEnd) : -1;
    }

    const bool finalVRAMDisplayPersistentReplacement =
        finalDispModeA == 2 &&
        finalMainVRAMBank >= 0 &&
        CanUseMainVRAMDisplayHighResCaptureReplacement(static_cast<u32>(finalMainVRAMBank),
                                                       nullptr,
                                                       &finalVRAMDisplayReplacementRejectReason,
                                                       &finalVRAMDisplayUsedEpoch);
    if (finalDispModeA != 2)
    {
        finalVRAMDisplayReplacementRejectReason = 1;
    }
    else
    {
        finalVRAMDisplayCaptureBank =
            Aux0VRAMCap != -1 ? (Aux0VRAMCap >> 2) : finalMainVRAMBank;
        finalVRAMDisplayCaptureOffset =
            Aux0VRAMCap != -1 ? (Aux0VRAMCap & 0x3) : 0;

        if (finalVRAMDisplayCaptureBank < 0 || finalVRAMDisplayCaptureBank >= 4)
        {
            finalVRAMDisplayReplacementRejectReason = 3;
        }
        else
        {
            const auto& event = HighResDisplayCapture256Event[finalVRAMDisplayCaptureBank];
            finalVRAMDisplayCaptureSerial = event.Serial;
            finalVRAMDisplayCaptureProductMask = event.ProductMask;
            finalVRAMDisplayCaptureSourceKind = static_cast<u32>(event.SourceKind);
            finalVRAMDisplayCaptureRejectReason = static_cast<u32>(event.RejectReason);
            finalVRAMDisplayCaptureMatch =
                IsFullDisplayHighResCaptureExactReplacementRecord(event, static_cast<u32>(finalVRAMDisplayCaptureBank)) &&
                event.DstOffset == static_cast<u32>(finalVRAMDisplayCaptureOffset);

            if (finalVRAMDisplayPersistentReplacement)
            {
                finalVRAMDisplayReplacementEligible = 1;
                finalVRAMDisplayEpochUsed = finalVRAMDisplayUsedEpoch ? 1 : 0;
                finalVRAMDisplayReplacementRejectReason = 0;

                if (finalVRAMDisplayUsedEpoch &&
                    finalMainVRAMBank >= 0 &&
                    finalMainVRAMBank < 4)
                {
                    const auto& chosen = MainVRAMDisplayEpoch[finalMainVRAMBank];
                    finalVRAMDisplayChosenBank = finalMainVRAMBank;
                    finalVRAMDisplayChosenSerial = chosen.Serial;
                    finalVRAMDisplayChosenSource3DSerial = chosen.Source3DSerial;
                    finalVRAMDisplayChosenSource3DSceneHash = chosen.Source3DSceneHash;
                    finalVRAMDisplayChosenSourcePresentationHash = chosen.SourcePresentationHash;
                    finalVRAMDisplayChosenSourceKind = static_cast<u32>(chosen.SourceKind);
                    finalVRAMDisplayChosenProductMask = chosen.ProductMask;
                    finalVRAMDisplayChosenTex = static_cast<int>(MainVRAMDisplayEpochTex[finalMainVRAMBank]);
                    finalVRAMDisplayChosenEpoch = 1;
                }
                else
                {
                    finalVRAMDisplayChosenBank = finalVRAMDisplayCaptureBank;
                    finalVRAMDisplayChosenSerial = event.Serial;
                    finalVRAMDisplayChosenSource3DSerial = event.Source3DSerial;
                    finalVRAMDisplayChosenSource3DSceneHash = event.Source3DSceneHash;
                    finalVRAMDisplayChosenSourcePresentationHash = event.SourcePresentationHash;
                    finalVRAMDisplayChosenSourceKind = static_cast<u32>(event.SourceKind);
                    finalVRAMDisplayChosenProductMask = event.ProductMask;
                    finalVRAMDisplayChosenTex =
                        static_cast<int>(HighResDisplayCaptureFullTex[finalVRAMDisplayCaptureBank]);
                }
            }
        }
    }

    // Source kind values: 0 disabled/white, 1 A output, 2 B output,
    // 3 A VRAM tracked capture, 4 A VRAM raw aux copy, 5 A display FIFO,
    // 6 A output used to reseed an invalid tracked feedback capture.
    const int finalMainSource =
        FinalPassInvalidCaptureReseed ? 6 :
        (finalDispModeA == 0) ? 0 :
        (finalDispModeA == 1) ? 1 :
        (finalDispModeA == 2 && (Aux0VRAMCap != -1 || finalVRAMDisplayReplacementEligible)) ? 3 :
        (finalDispModeA == 2) ? 4 :
        (finalDispModeA == 3) ? 5 : -1;
    const int finalSubSource = finalDispModeB == 0 ? 0 : 2;
    const int finalTopSource = finalScreenSwap ? finalMainSource : finalSubSource;
    const int finalBottomSource = finalScreenSwap ? finalSubSource : finalMainSource;
    const auto* rendA = dynamic_cast<const GLRenderer2D*>(Rend2D_A.get());
    const auto* rendB = dynamic_cast<const GLRenderer2D*>(Rend2D_B.get());
    const u32 physicalPresentationBrightnessMask =
        (rendA && rendA->WholeScenePhysicalPresentationBrightnessActive ? 1u : 0u) |
        (rendB && rendB->WholeScenePhysicalPresentationBrightnessActive ? 2u : 0u);
    const u32 physicalPresentationBrightnessNextMask =
        (rendA && rendA->WholeScenePhysicalPresentationBrightnessNextActive ? 1u : 0u) |
        (rendB && rendB->WholeScenePhysicalPresentationBrightnessNextActive ? 2u : 0u);

    addInt(finalDispModeA);
    addInt(finalDispModeB);
    addInt(finalScreenSwap);
    addInt(MasterBrightnessA);
    addInt(MasterBrightnessB);
    addInt(physicalPresentationBrightnessMask);
    addInt(physicalPresentationBrightnessNextMask);
    addInt(FinalPassConfig.uBrightModeA);
    addInt(FinalPassConfig.uBrightModeB);
    addInt(FinalPassConfig.uBrightFactorA);
    addInt(FinalPassConfig.uBrightFactorB);
    addInt(rendA ? rendA->WholeSceneTrace.OutputPresentationMasterBrightnessApplied : 0);
    addInt(rendA ? rendA->WholeSceneTrace.OutputPresentationEffectOwner : 0);
    addInt(rendA ? rendA->WholeSceneTrace.OutputPresentationEffectState : 0);
    addInt(rendA ? rendA->WholeSceneTrace.OutputPresentationTex : 0);
    addInt(rendB ? rendB->WholeSceneTrace.OutputPresentationMasterBrightnessApplied : 0);
    addInt(rendB ? rendB->WholeSceneTrace.OutputPresentationEffectOwner : 0);
    addInt(rendB ? rendB->WholeSceneTrace.OutputPresentationEffectState : 0);
    addInt(rendB ? rendB->WholeSceneTrace.OutputPresentationTex : 0);
    addInt(finalMainVRAMBank);
    addInt(Aux0VRAMCap);
    addInt(finalAuxLayer);
    addInt(FinalPassInvalidCaptureReseed);
    addInt(finalMainSource);
    addInt(finalTopSource);
    addInt(finalBottomSource);
    addInt(finalVRAMDisplayCaptureBank);
    addInt(finalVRAMDisplayCaptureOffset);
    addInt(finalVRAMDisplayCaptureMatch);
    addU64(finalVRAMDisplayCaptureSerial);
    addInt(finalVRAMDisplayCaptureProductMask);
    addInt(finalVRAMDisplayCaptureSourceKind);
    addInt(finalVRAMDisplayCaptureRejectReason);
    addInt(finalVRAMDisplayReplacementEligible);
    addInt(finalVRAMDisplayReplacementRejectReason);
    addInt(finalVRAMDisplayChosenBank);
    addU64(finalVRAMDisplayChosenSerial);
    addU64(finalVRAMDisplayChosenSource3DSerial);
    addU64(finalVRAMDisplayChosenSource3DSceneHash);
    addU64(finalVRAMDisplayChosenSourcePresentationHash);
    addInt(finalVRAMDisplayChosenSourceKind);
    addInt(finalVRAMDisplayChosenProductMask);
    addInt(finalVRAMDisplayChosenTex);
    addInt(finalVRAMDisplayChosenEpoch);
    addInt(FinalVRAMDisplayRenderTrace.DisplayBank);
    addInt(FinalVRAMDisplayRenderTrace.ReplacementEligible);
    addInt(FinalVRAMDisplayRenderTrace.RejectReason);
    addInt(FinalVRAMDisplayRenderTrace.UsedEpoch);
    addInt(FinalVRAMDisplayRenderTrace.ChosenBank);
    addU64(FinalVRAMDisplayRenderTrace.ChosenSerial);
    addU64(FinalVRAMDisplayRenderTrace.ChosenSource3DSerial);
    addU64(FinalVRAMDisplayRenderTrace.ChosenSource3DSceneHash);
    addU64(FinalVRAMDisplayRenderTrace.ChosenSourcePresentationHash);
    addInt(FinalVRAMDisplayRenderTrace.ChosenSourceKind);
    addInt(FinalVRAMDisplayRenderTrace.ChosenProductMask);
    addInt(FinalVRAMDisplayRenderTrace.ChosenTex);
    addInt(FinalVRAMDisplayRenderTrace.EventValid);
    addU64(FinalVRAMDisplayRenderTrace.EventSerial);
    addInt(FinalVRAMDisplayRenderTrace.EventDstBlock);
    addInt(FinalVRAMDisplayRenderTrace.EventDstOffset);
    addInt(FinalVRAMDisplayRenderTrace.EventScreenSwap);
    addInt(FinalVRAMDisplayRenderTrace.EventMainFinalBottom);
    addInt(FinalVRAMDisplayRenderTrace.EventSourceOBJ);
    addInt(FinalVRAMDisplayRenderTrace.EventSourceRenderedFullWholeScene);
    addInt(FinalVRAMDisplayRenderTrace.EventSourceKind);
    addInt(FinalVRAMDisplayRenderTrace.EventProductMask);
    addInt(FinalVRAMDisplayRenderTrace.EventRejectReason);
    addInt(FinalVRAMDisplayRenderTrace.EventFullTex);
    addInt(FinalVRAMDisplayRenderTrace.EventMatchesNativeCapture);
    addInt(FinalVRAMDisplayRenderTrace.ExactEventRouteMatches);
    addInt(FinalVRAMDisplayRenderTrace.ExactEventProductAvailable);
    addInt(FinalVRAMDisplayRenderTrace.ExactEventProductUsable);
    addInt(finalVRAMDisplayEpochValid);
    addInt(finalVRAMDisplayEpochUsed);
    addU64(finalVRAMDisplayEpochSerial);
    addU64(finalVRAMDisplayEpochSource3DSerial);
    addU64(finalVRAMDisplayEpochSource3DSceneHash);
    addInt(finalVRAMDisplayEpochSourceKind);
    addInt(finalVRAMDisplayEpochProductMask);
    addInt(finalVRAMDisplayEpochDirtyRows);
    addInt(finalVRAMDisplayEpochDirtyYStart);
    addInt(finalVRAMDisplayEpochDirtyYEnd);
    addInt(MainVRAMDisplayEpochInvalidationDebug.Reason);
    addInt(MainVRAMDisplayEpochInvalidationDebug.Bank);
    addInt(MainVRAMDisplayEpochInvalidationDebug.Start);
    addInt(MainVRAMDisplayEpochInvalidationDebug.Len);
    addInt(MainVRAMDisplayEpochInvalidationDebug.Complete);

    for (int bank = 0; bank < 4; bank++)
    {
        const auto& native = LastDisplayCapture256Debug[bank];
        const auto& event = HighResDisplayCapture256Event[bank];
        const auto& epoch = MainVRAMDisplayEpoch[bank];

        addInt(native.Valid);
        addInt(native.CaptureCnt);
        addInt(native.DstBlock);
        addInt(native.DstOffset);
        addInt(native.CapSize);
        addInt(native.DstMode);
        addInt(native.SrcA);
        addInt(native.SrcB);
        addInt(native.UsesSrcB);
        addInt(native.SrcBBlock);
        addInt(native.SrcBOffset);
        addInt(native.SrcBTrackedLayer);
        addInt(native.SrcBSameDstBank);
        addInt(native.FinalNativeSourceA);
        addInt(CaptureOutput256Valid[bank]);
        addInt(event.Valid);
        addU64(event.Serial);
        addU64(event.Source3DSerial);
        addU64(event.Source3DSceneHash);
        addU64(event.SourcePresentationHash);
        addInt(event.SourceKind);
        addInt(event.ProductMask);
        addInt(event.RejectReason);
        addInt(event.DstBlock);
        addInt(event.DstOffset);
        addInt(event.ScreenSwap);
        addInt(event.MainEngineFinalBottom);
        addInt(event.SourceLayerEnable);
        addInt(event.SourceVisibleBitmapMask);
        addInt(event.SourceDirect3DVisible);
        addInt(event.SourceOBJVisible);
        addInt(event.SourceWholeScenePath);
        addInt(event.SourceWholeSceneYStart);
        addInt(event.SourceWholeSceneYEnd);
        addInt(event.SourceVisibleBGLayers);
        addInt(event.SourceBGLayerTypes);
        addInt(event.SourceRenderedFullWholeScene);
        addInt(event.SourceDirect3DOnlyBackground);
        addInt(event.SourceTextBGShapeFullEquivalent);
        addInt(event.SourceTextBGFullEquivalent);
        addInt(event.SourceOBJOnlyDirtyOrPartial);
        addInt(HighResDisplayCaptureFullTex[bank]);
        addInt(HighResDisplayCaptureBackgroundTex[bank]);
        addInt(epoch.Valid);
        addU64(epoch.Serial);
        addU64(epoch.Source3DSerial);
        addU64(epoch.Source3DSceneHash);
        addU64(epoch.SourcePresentationHash);
        addInt(epoch.SourceKind);
        addInt(epoch.ProductMask);
        addInt(epoch.ScreenSwap);
        addInt(epoch.MainEngineFinalBottom);
        addInt(epoch.HasDirtyRows);
        addInt(epoch.HasDirtyRows ? static_cast<int>(epoch.DirtyYStart) : -1);
        addInt(epoch.HasDirtyRows ? static_cast<int>(epoch.DirtyYEnd) : -1);
        addInt(MainVRAMDisplayEpochTex[bank]);
    }

    const int vramDisplayWriteBank =
        VRAMDisplayWriteDebug.DisplayBank == 0xFFFFFFFFu
            ? -1
            : static_cast<int>(VRAMDisplayWriteDebug.DisplayBank);
    const int vramDisplayWriteFirstOffset =
        VRAMDisplayWriteDebug.DisplayFirstOffset == 0xFFFFFFFFu
            ? -1
            : static_cast<int>(VRAMDisplayWriteDebug.DisplayFirstOffset);
    const int vramDisplayWriteLastEnd =
        VRAMDisplayWriteDebug.DisplayWriteCount == 0
            ? -1
            : static_cast<int>(VRAMDisplayWriteDebug.DisplayLastEnd);
    const int vramDisplayWriteDirtyYStart =
        VRAMDisplayWriteDebug.DisplayDirtyYStart < VRAMDisplayWriteDebug.DisplayDirtyYEnd
            ? static_cast<int>(VRAMDisplayWriteDebug.DisplayDirtyYStart)
            : -1;
    const int vramDisplayWriteDirtyYEnd =
        VRAMDisplayWriteDebug.DisplayDirtyYStart < VRAMDisplayWriteDebug.DisplayDirtyYEnd
            ? static_cast<int>(VRAMDisplayWriteDebug.DisplayDirtyYEnd)
            : -1;
    addInt(VRAMDisplayWriteDebug.WriteCount);
    addInt(VRAMDisplayWriteDebug.ChangedWriteCount);
    addInt(VRAMDisplayWriteDebug.BankMask);
    addU64(VRAMDisplayWriteDebug.WriteBytes);
    addU64(VRAMDisplayWriteDebug.ChangedWriteBytes);
    addInt(vramDisplayWriteBank);
    addInt(VRAMDisplayWriteDebug.DisplayWriteCount);
    addInt(VRAMDisplayWriteDebug.DisplayChangedWriteCount);
    addU64(VRAMDisplayWriteDebug.DisplayWriteBytes);
    addU64(VRAMDisplayWriteDebug.DisplayChangedWriteBytes);
    addInt(vramDisplayWriteFirstOffset);
    addInt(vramDisplayWriteLastEnd);
    addInt(vramDisplayWriteDirtyYStart);
    addInt(vramDisplayWriteDirtyYEnd);

    addInt(PhysicalFinalUpscale);
    addInt(PhysicalFinalPostprocessApplied);
    addInt(PhysicalFinalPostprocessRejectReason);
    addInt(PhysicalFinalNativeValidRows);
    addInt(PhysicalFinalNativeInputValid[0]);
    addInt(PhysicalFinalNativeInputValid[1]);
    addInt(PhysicalFinalNativeInputPath[0]);
    addInt(PhysicalFinalNativeInputPath[1]);
    addInt(FinalCaptureSourceDebug.SourceAKind);
    addInt(FinalCaptureSourceDebug.SourceANativeSized);
    addInt(FinalCaptureSourceDebug.SourceARangeValid);
    addInt(FinalCaptureSourceDebug.SourceAUsed);
    addU64(PhysicalPresentationLedger.UnknownTargetCount);
    addU64(PhysicalPresentationLedger.MixedTargetCount);
    AppendWholeScenePhysicalPresentationCSVRow(row,
                                               PhysicalPresentationLedger.Top);
    AppendWholeScenePhysicalPresentationCSVRow(row,
                                               PhysicalPresentationLedger.Bottom);
}

bool GLRenderer::ReadWholeScene2DTimingCSV(std::string& header,
                                           std::string& row)
{
    auto* rendA = dynamic_cast<GLRenderer2D*>(Rend2D_A.get());
    auto* rendB = dynamic_cast<GLRenderer2D*>(Rend2D_B.get());
    if (!rendA && !rendB)
    {
        header.clear();
        row.clear();
        return false;
    }

    header.clear();
    row.clear();
    AppendWholeSceneFrameTimingCSVHeader(header);
    AppendWholeSceneFrameTimingCSVRow(row);

    if (auto* rend3d = dynamic_cast<GLRenderer3D*>(Rend3D.get()))
    {
        rend3d->AppendRenderFrameTimingCSVHeader(header, "gl3d");
        rend3d->AppendRenderFrameTimingCSVRow(row);
    }

    if (rendA)
    {
        rendA->AppendWholeSceneTimingCSVHeader(header, "a");
        rendA->AppendWholeSceneTimingCSVRow(row);
    }
    if (rendB)
    {
        rendB->AppendWholeSceneTimingCSVHeader(header, "b");
        rendB->AppendWholeSceneTimingCSVRow(row);
    }

    return true;
}

bool GLRenderer::ReadTextureScalingDebugStats(TextureScalingDebugStats& stats,
                                              std::string* status)
{
    if (auto* rend3d = dynamic_cast<GLRenderer3D*>(Rend3D.get()))
        return rend3d->GetTextureScalingDebugStats(stats, status);
    if (auto* rend3d = dynamic_cast<ComputeRenderer3D*>(Rend3D.get()))
        return rend3d->GetTextureScalingDebugStats(stats, status);

    stats = {};
    if (status)
        *status = "The selected renderer does not provide 3D texture scaling diagnostics.";
    return false;
}

bool GLRenderer::ResetTextureScalingDebugStats(std::string* status)
{
    if (auto* rend3d = dynamic_cast<GLRenderer3D*>(Rend3D.get()))
        return rend3d->ResetTextureScalingDebugStats(status);
    if (auto* rend3d = dynamic_cast<ComputeRenderer3D*>(Rend3D.get()))
        return rend3d->ResetTextureScalingDebugStats(status);

    if (status)
        *status = "The selected renderer does not provide 3D texture scaling diagnostics.";
    return false;
}

bool GLRenderer::ReadTextureScalingDebugLastMiss(TextureScalingDebugLastMiss& miss,
                                                 std::string* status)
{
    if (auto* rend3d = dynamic_cast<GLRenderer3D*>(Rend3D.get()))
        return rend3d->GetTextureScalingDebugLastMiss(miss, status);
    if (auto* rend3d = dynamic_cast<ComputeRenderer3D*>(Rend3D.get()))
        return rend3d->GetTextureScalingDebugLastMiss(miss, status);

    miss = {};
    if (status)
        *status = "The selected renderer does not provide 3D texture scaling last-miss data.";
    return false;
}

bool GLRenderer::SetTextureScalingDebugCaptureEnabled(bool enabled,
                                                      std::string* status)
{
    if (auto* rend3d = dynamic_cast<GLRenderer3D*>(Rend3D.get()))
        return rend3d->SetTextureScalingDebugCaptureEnabled(enabled, status);
    if (auto* rend3d = dynamic_cast<ComputeRenderer3D*>(Rend3D.get()))
        return rend3d->SetTextureScalingDebugCaptureEnabled(enabled, status);

    if (status)
        *status = "The selected renderer does not provide 3D texture scaling miss capture control.";
    return false;
}

bool GLRenderer::ReadTextureScalingDebugFrameTextures(TextureScalingDebugFrameTextures& frame,
                                                      std::string* status)
{
    if (auto* rend3d = dynamic_cast<GLRenderer3D*>(Rend3D.get()))
        return rend3d->GetTextureScalingDebugFrameTextures(frame, status);
    if (auto* rend3d = dynamic_cast<ComputeRenderer3D*>(Rend3D.get()))
        return rend3d->GetTextureScalingDebugFrameTextures(frame, status);

    frame = {};
    if (status)
        *status = "The selected renderer does not provide 3D texture frame browsing.";
    return false;
}

bool GLRenderer::SetTextureScalingDebugFrameCaptureEnabled(bool enabled,
                                                           std::string* status)
{
    if (auto* rend3d = dynamic_cast<GLRenderer3D*>(Rend3D.get()))
        return rend3d->SetTextureScalingDebugFrameCaptureEnabled(enabled, status);
    if (auto* rend3d = dynamic_cast<ComputeRenderer3D*>(Rend3D.get()))
        return rend3d->SetTextureScalingDebugFrameCaptureEnabled(enabled, status);

    if (status)
        *status = "The selected renderer does not provide 3D texture frame capture control.";
    return false;
}

}
