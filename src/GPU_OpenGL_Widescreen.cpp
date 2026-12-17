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
#include "GPU_OpenGL.h"
#include "WideCaptureLayout.h"
#include "WideCapturePolicy.h"
#include "WideDisplayPolicy.h"
#include "WideMelon.h"
#include "WideWindowPolicy.h"

namespace melonDS
{

static u8 HorizontalRepairWidth(u32 policy, bool live, bool narrowBorder)
{
    if (live && (policy & WideCoverEdgePixel)) return 1;
    return narrowBorder ? WideMelon::CaptureOverlap() : 0;
}

void GLRenderer::BindWidePatterns(GLuint shader, const WidePatternRows& patterns, int ystart, int yend)
{
    const bool enabled = std::any_of(patterns.begin()+ystart, patterns.begin()+yend,
        [](const auto& row) { return row.Policy[0] || row.Policy[1]; });
    glUniform1i(glGetUniformLocation(shader, "uUsePatterns"), enabled);
    glBindBufferBase(GL_UNIFORM_BUFFER, 28, WidePatternUBO);
    if (enabled)
        glBufferSubData(GL_UNIFORM_BUFFER, ystart*sizeof(WidePatternRow),
                        (yend-ystart)*sizeof(WidePatternRow), patterns.data()+ystart);
}

void GLRenderer::BuildRectangularWindows(const GLRenderer2D& renderer, int layer, int engine,
                                         bool raw, int ystart, int yend, WideWindowRow (&windows)[448],
                                         WidePatternRows* patterns)
{
    const auto* rows = renderer.ScanlineConfig.uScanline;
    const bool expandVertical = ystart == 0 && yend == 192 && CanExpandVerticalNarrowBorder(rows);
    u32 covers[192][2] = {}, verticalCovers[256][2] = {};
    if (!raw && layer == 0 && WideMelon::ExtendWindows)
        renderer.BuildWideCoverPolicies(ystart, yend, covers, verticalCovers, patterns);
    if (patterns)
        for (int y=ystart; y<yend; ++y)
            if (rows[y].BGOffset[0][0] || rows[y].BGOffset[0][1]!=y || rows[y].BGMosaicEnable[0])
                (*patterns)[y]={};
    auto set = [&](int index, int side, int x, int y, u32 cover)
    {
        const auto& row = rows[y];
        // A translated/mosaic live BG0 has no rectangular identity proof.
        // Captured BG/OBJ consumers already pass FindWideCapture's proof.
        if (!raw && layer == 0 && row.Enable3D &&
            (row.BGOffset[0][0] != 0 || row.BGOffset[0][1] != y || row.BGMosaicEnable[0])) return;
        const int slot = engine * 2 + side;
        windows[index].Current[slot] = raw ? WideEdgeVisible : cover ? cover :
            MakeRectangularWindowPolicy(rows, layer, x, y, expandVertical);
        if (patterns && index<192 && !cover && ((*patterns)[y].Policy[side]&3)==3)
            windows[index].Current[slot]=(*patterns)[y].Policy[side];
        windows[index].Captured[slot] = MakeRectangularWindowPolicy(rows, layer, x, y, expandVertical, true);
    };
    for (int y = ystart; y < yend; ++y)
        for (int side = 0; side < 2; ++side)
            set(y, side, side ? 255 : 0, y, covers[y][side]);
    for (int side = 0; side < 2; ++side)
    {
        const int y = side ? 191 : 0;
        if (y < ystart || y >= yend) continue;
        for (int x = 0; x < 256; ++x)
            set(192 + x, side, x, y, verticalCovers[x][side]);
    }
}

void GLRenderer::StoreRectangularCapture(const sLastDisplayCaptureDebug& capture,
                                         const sHighResDisplayCaptureEvent& event)
{
    const u32 bank = capture.DstBlock;
    const auto previous = WideCapture[bank];
    const u64 feedbackSerial = WideFeedbackSerial[bank];
    WideFeedbackSerial[bank] = 0;
    WideCapture[bank] = {};
    if (!WideRectangularShader || !WideOutputTex3D || !event.Valid || !event.Serial ||
        capture.CapSize != 3 || capture.DstOffset || capture.YStart != 0 || capture.YEnd < 192 ||
        capture.FinalNativeSourceA) return;
    for (int y = 0; y < 192; ++y)
        if (CaptureConfig.uSrcAOffset[y] != 0) return;
    int mode = CaptureConfig.uDstMode;
    GLuint sourceB = 0;
    bool restartFeedback = false;
    if (mode != 0 && capture.UsesSrcB)
    {
        if (capture.SrcB || capture.SrcBOffset || capture.SrcBBlock >= 4) return;
        const bool self = capture.SrcBBlock == bank;
        const u64 previous = self ? feedbackSerial : WideCapture[capture.SrcBBlock].Serial;
        if (capture.SrcBUsesTrackedCapture && previous &&
            (self || previous == HighResDisplayCapture256Event[capture.SrcBBlock].Serial))
            sourceB = WideCaptureTex[capture.SrcBBlock];
        if (!sourceB)
        {
            restartFeedback = CanRestartWideFeedback(mode,self,capture.SrcA!=0,capture.EVA);
            if (!restartFeedback) return;
        }
    }
    WideWindowRow windows[448] = {};
    const auto& renderer = *static_cast<GLRenderer2D*>(Rend2D_A.get());
    BuildRectangularWindows(renderer, 0, 0, capture.SrcA != 0, 0, 192, windows);
    for (const auto& row : windows)
        for (int side = 0; side < 2; ++side)
        {
            if (mode != 1 && !row.Current[side]) return;
            if (restartFeedback && (!IsWidePolicyFullyDark(row.Current[side]) ||
                !IsWidePolicyFullyDark(row.Captured[side]))) return;
        }
    if (restartFeedback) mode = 0;

    // The full auxiliary canvas retains real scene pixels beneath relaxed
    // native borders. Propagate that provenance through A/B feedback too.
    const auto& sourceBState = sourceB ? (capture.SrcBBlock == bank ? previous : WideCapture[capture.SrcBBlock]) : previous;
    for (int index = 0; index < 448; ++index)
        for (int side = 0; side < 2; ++side)
        {
            const u32 previousBorder=sourceB&&((index<192?sourceBState.HorizontalBorders[index]:
                sourceBState.VerticalBorders[index-192])&(1u<<side))?WideNarrowBorder:0;
            const u8 bits=WideCaptureRepairBits(mode,capture.EVA,capture.EVB,
                windows[index].Current[side],previousBorder)?1u<<side:0;
            if (index < 192) WideCapture[bank].HorizontalBorders[index] |= bits;
            else WideCapture[bank].VerticalBorders[index - 192] |= bits;
        }

    GLint oldRead, oldDraw, oldProgram, oldViewport[4];
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &oldRead);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &oldDraw);
    glGetIntegerv(GL_CURRENT_PROGRAM, &oldProgram);
    glGetIntegerv(GL_VIEWPORT, oldViewport);
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    if (!WideScratchTex)
    {
        glGenTextures(1, &WideScratchTex);
        glBindTexture(GL_TEXTURE_2D, WideScratchTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, WideMelon::Width() * WideSourceScale,
            WideMelon::Height() * WideSourceScale, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
    if (!WideScratchFB) glGenFramebuffers(1, &WideScratchFB);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, WideScratchFB);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, WideScratchTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glViewport(0, 0, WideMelon::Width() * WideSourceScale, WideMelon::Height() * WideSourceScale);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(WideRectangularShader);
    glUniform1i(glGetUniformLocation(WideRectangularShader, "uOperation"), mode + 1);
    glUniform1i(glGetUniformLocation(WideRectangularShader, "uRaw3D"), capture.SrcA != 0);
    glUniform2i(glGetUniformLocation(WideRectangularShader, "uBlend"), capture.EVA, capture.EVB);
    glUniform2i(glGetUniformLocation(WideRectangularShader, "uSize"), WideMelon::Width(), WideMelon::Height());
    glUniform2i(glGetUniformLocation(WideRectangularShader, "uOverlap"), WideMelon::CaptureOverlap(), WideMelon::VerticalCaptureOverlap());
    glUniform1i(glGetUniformLocation(WideRectangularShader, "InputA"), 0);
    glUniform1i(glGetUniformLocation(WideRectangularShader, "InputB"), 1);
    glBindBuffer(GL_UNIFORM_BUFFER, WideWindowUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(windows), windows);
    glBindBufferBase(GL_UNIFORM_BUFFER, 29, WideWindowUBO);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, sourceB);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, WideOutputTex3D);
    glBindVertexArray(FPVertexArrayID);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    std::swap(WideScratchTex, WideCaptureTex[bank]);
    WideCapture[bank].Serial = event.Serial;
    WideCapture[bank].FullWidth = true;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, oldRead);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, oldDraw);
    glUseProgram(oldProgram);
    glViewport(oldViewport[0], oldViewport[1], oldViewport[2], oldViewport[3]);
    if (scissor) glEnable(GL_SCISSOR_TEST);
}

void GLRenderer::RenderRectangularWings(int ystart, int yend)
{
    WidePatternRows patterns{};
    GLuint textures[2] = {};
    int modes[2] = {};
    const WideCaptureState* captureStates[2] = {};
    WideWindowRow windows[448] = {};
    for (int engine = 0; engine < 2; ++engine)
    {
        const auto& renderer = *static_cast<GLRenderer2D*>(engine ? Rend2D_B.get() : Rend2D_A.get());
        const u32 disp = engine ? DispCntB : DispCntA;
        if (!GPU.ScreensEnabled || !renderer.GPU2D.Enabled || renderer.GPU2D.ForcedBlank) continue;
        int layer = 0, bank = -1;
        if (engine == 0 && ((disp >> 16) & 3) == 2)
        {
            bank = FindWideVRAMDisplay(disp);
            if (bank < 0) continue;
            modes[engine] = 3;
        }
        else if (((disp >> 16) & 3) == 1)
        {
            if (engine == 0 && (disp & 0x108) == 0x108)
            {
                textures[engine] = WideOutputTex3D;
                modes[engine] = 1;
            }
            else
            {
                captureStates[engine] = ResolveWideCapture(renderer, ystart, yend, layer, textures[engine]);
                if (!captureStates[engine]) continue;
                modes[engine] = 2;
            }
        }
        if (bank >= 0)
        {
            textures[engine] = WideCaptureTex[bank];
            captureStates[engine] = &WideCapture[bank];
        }
        if (modes[engine]) BuildRectangularWindows(renderer, layer, engine, modes[engine] == 3,
                                                  ystart, yend, windows, modes[engine] == 1 ? &patterns : nullptr);
    }
    const auto& mainRenderer=*static_cast<GLRenderer2D*>(Rend2D_A.get());
    const auto* mainRows=mainRenderer.ScanlineConfig.uScanline;
    const auto letterbox=modes[0]==1 && ystart==0 && yend==192 ?
        FindWideLetterbox(mainRows,mainRenderer.LetterboxEdgeOBJ.data()) : WideLetterbox{};
    for (int engine = 0; engine < 2; ++engine)
    {
        const auto* capturedState = captureStates[engine];
        auto fill = [&](int index, int side, u8 capturedBorders) {
            const u32 captured = !capturedState ? 0 : WideEdgeVisible |
                ((capturedBorders & (1u << side)) ? WideNarrowBorder : 0);
            return modes[engine] && ShouldFillWideNarrowBorder(windows[index].Current[engine*2+side],
                captured, capturedState != nullptr);
        };
        for (int y = ystart; y < yend; ++y)
        {
            const int screen = FinalPassConfig.uScreenSwap[y] ? engine : 1-engine;
            auto& repair=WideHorizontalRepair[y][screen];
            repair={};
            if (!engine && WideMelon::WidenDisplay(screen) && !mainRows[y].BGOffset[0][0] &&
                mainRows[y].BGOffset[0][1]==y && !mainRows[y].BGMosaicEnable[0])
            {
                const int inset=letterbox.ExtendRow(y,mainRows[y],windows[y]);
                if (inset) { repair.fill(inset); continue; }
            }
            if (WideMelon::WidenDisplay(screen))
                for (int side = 0; side < 2; ++side)
                    repair[side] = HorizontalRepairWidth(
                        windows[y].Current[engine*2+side], modes[engine] == 1,
                        fill(y, side, !capturedState ? 0 : capturedState->HorizontalBorders[y]));
        }
        for (int side = 0; side < 2; ++side)
        {
            const int y = side ? 191 : 0;
            if (y < ystart || y >= yend) continue;
            const int screen = FinalPassConfig.uScreenSwap[y] ? engine : 1-engine;
            for (int x = 0; x < 256; ++x)
            {
                WideNarrowBorderColumns[x][screen] &= ~(1u << side);
                if (WideMelon::WidenDisplay(screen) &&
                    fill(192+x, side, !capturedState ? 0 : capturedState->VerticalBorders[x]))
                    WideNarrowBorderColumns[x][screen] |= 1u << side;
            }
        }
    }
    const int margin = (WideMelon::Height() - 192) / 2;
    const int y0 = ystart == 0 ? 0 : ystart + margin;
    const int y1 = yend == 192 ? WideMelon::Height() : yend + margin;
    const GLenum outputs[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, WideOutputFB[BackBuffer]);
    glDrawBuffers(2, outputs);
    glViewport(0, 0, WideMelon::Width() * ScaleFactor, WideMelon::Height() * ScaleFactor);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, y0 * ScaleFactor, WideMelon::Width() * ScaleFactor, (y1 - y0) * ScaleFactor);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(WideRectangularShader);
    BindWidePatterns(WideRectangularShader, patterns, ystart, yend);
    glUniform1i(glGetUniformLocation(WideRectangularShader, "uOperation"), 0);
    glUniform2i(glGetUniformLocation(WideRectangularShader, "uSize"), WideMelon::Width(), WideMelon::Height());
    glUniform2i(glGetUniformLocation(WideRectangularShader, "uOverlap"), WideMelon::CaptureOverlap(), WideMelon::VerticalCaptureOverlap());
    glUniform2iv(glGetUniformLocation(WideRectangularShader, "uModes"), 1, modes);
    glUniform2i(glGetUniformLocation(WideRectangularShader, "uDisplays"), WideMelon::WidenDisplay(0), WideMelon::WidenDisplay(1));
    for (int engine = 0; engine < 2; ++engine)
    {
        const auto& renderer = *static_cast<GLRenderer2D*>(engine ? Rend2D_B.get() : Rend2D_A.get());
        const auto presentation = WideDisplayPresentation(GPU.ScreensEnabled,
            renderer.GPU2D.Enabled, renderer.GPU2D.ForcedBlank, engine,
            engine ? DispCntB : DispCntA, engine ? MasterBrightnessB : MasterBrightnessA);
        glUniform3iv(glGetUniformLocation(WideRectangularShader,
            engine ? "uPresentation[1]" : "uPresentation[0]"), 1, presentation.data());
    }
    glUniform1i(glGetUniformLocation(WideRectangularShader, "InputA"), 0);
    glUniform1i(glGetUniformLocation(WideRectangularShader, "InputB"), 1);
    glBindBuffer(GL_UNIFORM_BUFFER, WideWindowUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(windows), windows);
    glBindBufferBase(GL_UNIFORM_BUFFER, 29, WideWindowUBO);
    glBindBuffer(GL_UNIFORM_BUFFER, FPConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(FinalPassConfig), &FinalPassConfig);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, textures[1]);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, textures[0]);
    glBindVertexArray(FPVertexArrayID);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

void GLRenderer::StoreVerticalCapture(const sLastDisplayCaptureDebug& capture,
                                      const sHighResDisplayCaptureEvent& event)
{
    const u32 bank = capture.DstBlock;
    // Keep the old bank alive until its feedback read has completed. The scratch
    // target is swapped into place only after the draw, including same-bank B.
    const u64 feedbackSerial = WideFeedbackSerial[bank];
    const auto previousBorders = WideCapture[bank].VerticalBorders;
    WideFeedbackSerial[bank] = 0;
    WideCapture[bank] = {};
    if (!WideVerticalShader || !WideOutputTex3D ||
        !event.Valid || !event.Serial || capture.CapSize != 3 ||
        capture.DstOffset || capture.YStart != 0 || capture.YEnd < 192 ||
        capture.FinalNativeSourceA) return;

    int mode = CaptureConfig.uDstMode;
    for (int y = 0; y < 192; ++y)
        if (CaptureConfig.uSrcAOffset[y] != 0) return;
    GLuint sourceB = 0;
    bool restartFeedback = false;
    if (mode != 0 && capture.UsesSrcB)
    {
        if (capture.SrcB || capture.SrcBOffset || capture.SrcBBlock >= 4) return;
        const bool self = capture.SrcBBlock == bank;
        const u64 previous = self ? feedbackSerial : WideCapture[capture.SrcBBlock].Serial;
        if (capture.SrcBUsesTrackedCapture && previous &&
            (self || previous == HighResDisplayCapture256Event[capture.SrcBBlock].Serial))
            sourceB = WideCaptureTex[capture.SrcBBlock];
        if (!sourceB)
        {
            // CPU-written images have no extended history. A same-bank feedback
            // chain would otherwise remain unavailable forever. Restart only at
            // a fully black composed-A boundary (proved below), leaving native
            // capture pixels and ordinary feedback blending unchanged.
            restartFeedback = CanRestartWideFeedback(mode,self,capture.SrcA!=0,capture.EVA);
            if (!restartFeedback) return;
        }
    }
    WideWindowRow windows[256] = {};
    const auto& renderer = *static_cast<GLRenderer2D*>(Rend2D_A.get());
    const auto* rows = renderer.ScanlineConfig.uScanline;
    const bool expandBorder = CanExpandVerticalNarrowBorder(rows);
    std::array<u8, 256> borders = {};
    for (int x = 0; x < 256; ++x)
        for (int side = 0; side < 2; ++side)
        {
            const int y = side ? 191 : 0;
            const auto& row = renderer.ScanlineConfig.uScanline[y];
            if (!capture.SrcA && (row.BGOffset[0][0] != 0 || row.BGOffset[0][1] != y || row.BGMosaicEnable[0]))
                return;
            windows[x].Current[side] = capture.SrcA ? WideEdgeVisible :
                MakeVerticalWindowPolicy(rows, 0, x, side, expandBorder);
            windows[x].Captured[side] = MakeVerticalWindowPolicy(rows, 0, x, side, expandBorder, true);
            if (mode != 1 && !windows[x].Current[side]) return;
            if (restartFeedback && (!IsWidePolicyFullyDark(windows[x].Current[side]) ||
                !IsWidePolicyFullyDark(windows[x].Captured[side]))) return;
            const u32 previousBorder=sourceB&&((capture.SrcBBlock==bank?previousBorders:
                WideCapture[capture.SrcBBlock].VerticalBorders)[x]&(1u<<side))?WideNarrowBorder:0;
            if(WideCaptureRepairBits(mode,capture.EVA,capture.EVB,windows[x].Current[side],previousBorder))
                borders[x]|=1u<<side;
        }

    if (restartFeedback) mode = 0;

    GLint oldRead, oldDraw, oldProgram, oldViewport[4];
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &oldRead);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &oldDraw);
    glGetIntegerv(GL_CURRENT_PROGRAM, &oldProgram);
    glGetIntegerv(GL_VIEWPORT, oldViewport);
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    if (!WideScratchTex)
    {
        glGenTextures(1, &WideScratchTex);
        glBindTexture(GL_TEXTURE_2D, WideScratchTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256 * ScaleFactor,
            (WideMelon::Height() - 192 + 2 * WideMelon::VerticalCaptureOverlap()) * ScaleFactor, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
    if (!WideScratchFB) glGenFramebuffers(1, &WideScratchFB);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, WideScratchFB);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, WideScratchTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glViewport(0, 0, 256 * ScaleFactor, (WideMelon::Height() - 192 + 2 * WideMelon::VerticalCaptureOverlap()) * ScaleFactor);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glUseProgram(WideVerticalShader);
    glUniform1i(glGetUniformLocation(WideVerticalShader, "uOperation"), mode + 1);
    glUniform1i(glGetUniformLocation(WideVerticalShader, "uRaw3D"), capture.SrcA != 0);
    glUniform2i(glGetUniformLocation(WideVerticalShader, "uBlend"), capture.EVA, capture.EVB);
    glUniform1i(glGetUniformLocation(WideVerticalShader, "uHeight"), WideMelon::Height());
    glUniform1i(glGetUniformLocation(WideVerticalShader, "uOverlap"), WideMelon::VerticalCaptureOverlap());
    glUniform1i(glGetUniformLocation(WideVerticalShader, "InputA"), 0);
    glUniform1i(glGetUniformLocation(WideVerticalShader, "InputB"), 1);
    glBindBuffer(GL_UNIFORM_BUFFER, WideWindowUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(windows), windows);
    glBindBufferBase(GL_UNIFORM_BUFFER, 29, WideWindowUBO);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, sourceB);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, WideOutputTex3D);
    glBindVertexArray(FPVertexArrayID);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    std::swap(WideScratchTex, WideCaptureTex[bank]);
    WideCapture[bank].Serial = event.Serial;
    WideCapture[bank].FullWidth = true;
    WideCapture[bank].VerticalBorders = borders;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, oldRead);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, oldDraw);
    glUseProgram(oldProgram);
    glViewport(oldViewport[0], oldViewport[1], oldViewport[2], oldViewport[3]);
    if (scissor) glEnable(GL_SCISSOR_TEST);
}

void GLRenderer::RenderVerticalWings(int ystart, int yend)
{
    GLuint textures[2] = {};
    int modes[2] = {};
    const WideCaptureState* captureStates[2] = {};
    WideWindowRow windows[256] = {};
    for (int engine = 0; engine < 2; ++engine)
    {
        const auto& renderer = *static_cast<GLRenderer2D*>(engine ? Rend2D_B.get() : Rend2D_A.get());
        const u32 disp = engine ? DispCntB : DispCntA;
        if (!GPU.ScreensEnabled || !renderer.GPU2D.Enabled || renderer.GPU2D.ForcedBlank) continue;
        int layer = 0, bank = -1;
        if (engine == 0 && ((disp >> 16) & 3) == 2)
        {
            bank = FindWideVRAMDisplay(disp);
            if (bank < 0) continue;
            modes[engine] = 3;
        }
        else if (((disp >> 16) & 3) == 1)
        {
            if (engine == 0 && (disp & 0x108) == 0x108)
            {
                textures[engine] = WideOutputTex3D;
                modes[engine] = 1;
            }
            else
            {
                captureStates[engine] = ResolveWideCapture(renderer, ystart, yend, layer, textures[engine]);
                if (!captureStates[engine]) continue;
                modes[engine] = 2;
            }
        }
        if (bank >= 0)
        {
            textures[engine] = WideCaptureTex[bank];
            captureStates[engine] = &WideCapture[bank];
        }
        const auto* rows = renderer.ScanlineConfig.uScanline;
        const bool expandBorder = ystart == 0 && yend == 192 && CanExpandVerticalNarrowBorder(rows);
        for (int x = 0; x < 256; ++x)
            for (int side = 0; side < 2; ++side)
            {
                windows[x].Current[engine * 2 + side] = modes[engine] == 3 ? WideEdgeVisible :
                    MakeVerticalWindowPolicy(rows, layer, x, side, expandBorder);
                windows[x].Captured[engine * 2 + side] = MakeVerticalWindowPolicy(rows, layer, x, side, expandBorder, true);
            }
    }
    if (WideMelon::VerticalCaptureOverlap())
        for (int x = 0; x < 256; ++x)
            for (int side = 0; side < 2; ++side)
            {
                if (side ? yend != 192 : ystart != 0) continue;
                const int y = side ? 191 : 0;
                for (int engine = 0; engine < 2; ++engine)
                {
                    const int screen = FinalPassConfig.uScreenSwap[y] ? engine : 1 - engine;
                    const auto* capturedState = captureStates[engine];
                    const u32 capturedPolicy = !capturedState ? 0 : WideEdgeVisible |
                        ((capturedState->VerticalBorders[x] & (1u << side)) ? WideNarrowBorder : 0);
                    WideNarrowBorderColumns[x][screen] &= ~(1u << side);
                    if (WideMelon::WidenDisplay(screen) && modes[engine] &&
                        ShouldFillWideNarrowBorder(windows[x].Current[engine * 2 + side],
                            capturedPolicy, modes[engine] >= 2))
                        WideNarrowBorderColumns[x][screen] |= 1u << side;
                }
            }
    const int margin = (WideMelon::Height() - 192) / 2;
    const int y0 = ystart == 0 ? 0 : ystart + margin;
    const int y1 = yend == 192 ? WideMelon::Height() : yend + margin;
    const GLenum outputs[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, WideOutputFB[BackBuffer]);
    glDrawBuffers(2, outputs);
    glViewport(0, 0, 256 * ScaleFactor, WideMelon::Height() * ScaleFactor);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, y0 * ScaleFactor, 256 * ScaleFactor, (y1 - y0) * ScaleFactor);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(WideVerticalShader);
    glUniform1i(glGetUniformLocation(WideVerticalShader, "uOperation"), 0);
    glUniform1i(glGetUniformLocation(WideVerticalShader, "uHeight"), WideMelon::Height());
    glUniform1i(glGetUniformLocation(WideVerticalShader, "uOverlap"), WideMelon::VerticalCaptureOverlap());
    glUniform2iv(glGetUniformLocation(WideVerticalShader, "uModes"), 1, modes);
    glUniform2i(glGetUniformLocation(WideVerticalShader, "uDisplays"), WideMelon::WidenDisplay(0), WideMelon::WidenDisplay(1));
    for (int engine = 0; engine < 2; ++engine)
    {
        const auto& renderer = *static_cast<GLRenderer2D*>(engine ? Rend2D_B.get() : Rend2D_A.get());
        const auto presentation = WideDisplayPresentation(GPU.ScreensEnabled,
            renderer.GPU2D.Enabled, renderer.GPU2D.ForcedBlank, engine,
            engine ? DispCntB : DispCntA, engine ? MasterBrightnessB : MasterBrightnessA);
        glUniform3iv(glGetUniformLocation(WideVerticalShader,
            engine ? "uPresentation[1]" : "uPresentation[0]"), 1, presentation.data());
    }
    glUniform1i(glGetUniformLocation(WideVerticalShader, "InputA"), 0);
    glUniform1i(glGetUniformLocation(WideVerticalShader, "InputB"), 1);
    glBindBuffer(GL_UNIFORM_BUFFER, WideWindowUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(windows), windows);
    glBindBufferBase(GL_UNIFORM_BUFFER, 29, WideWindowUBO);
    glBindBuffer(GL_UNIFORM_BUFFER, FPConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(FinalPassConfig), &FinalPassConfig);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, textures[1]);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, textures[0]);
    glBindVertexArray(FPVertexArrayID);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

void GLRenderer::StoreWideFeedbackCapture(const sLastDisplayCaptureDebug& capture,
                                         const sHighResDisplayCaptureEvent& event)
{
    const u32 bank = capture.DstBlock;
    const auto previous = WideCapture[bank];
    const u64 feedbackSerial = WideFeedbackSerial[bank];
    WideFeedbackSerial[bank] = 0;
    WideCapture[bank] = {};
    if (!WideCaptureShader || !WideOutputTex3D || !event.Valid || !event.Serial ||
        !IsFullDisplayHighResCaptureExactReplacementRecord(event, bank) || capture.DstOffset ||
        capture.FinalNativeSourceA || capture.SrcBBlock >= 4) return;
    const bool self = capture.SrcBBlock == bank;
    const auto& sourceBState = self ? previous : WideCapture[capture.SrcBBlock];
    const u64 sourceBSerial = self ? feedbackSerial : sourceBState.Serial;
    const GLuint sourceB = WideCaptureTex[capture.SrcBBlock];
    if (!CanUseWideFeedbackSource(capture.SrcB != 0, capture.SrcBUsesTrackedCapture,
        capture.SrcBOffset, sourceB != 0, self, sourceBSerial,
        HighResDisplayCapture256Event[capture.SrcBBlock].Serial)) return;

    const int mode = CaptureConfig.uDstMode;
    const bool usesA = mode != 1 && capture.EVA != 0;
    const auto& renderer = *static_cast<GLRenderer2D*>(Rend2D_A.get());
    if (usesA && !capture.SrcA && (renderer.GPU2D.ForcedBlank ||
        !event.SourceDirect3DVisible || event.SourceKind != HighResCaptureSourceKind::CleanEngineA2DOutput ||
        event.RejectReason != HighResCaptureRejectReason::None)) return;
    WideWindowRow windows[192] = {};
    for (int y = 0; y < 192; ++y)
    {
        const auto& row = renderer.ScanlineConfig.uScanline[y];
        if (usesA && (CaptureConfig.uSrcAOffset[y] != 0 || (!capture.SrcA &&
            (row.BGOffset[0][0] != 0 || row.BGOffset[0][1] != y || row.BGMosaicEnable[0])))) return;
        for (int side = 0; side < 2; ++side)
        {
            const int x = side ? 255 : 0;
            windows[y].Current[side] = MakeWideWindowPolicy(row, 0, x, row.OBJWindowEnabled != 0);
            windows[y].Captured[side] = MakeWideWindowPolicy(row, 0, x, row.OBJWindowEnabled != 0, true);
            windows[y].Current[2+side] = sourceBState.EdgePolicy[y][side];
            windows[y].Captured[2+side] = sourceBState.BackdropPolicy[y][side];
            if (usesA && !capture.SrcA && (!windows[y].Current[side] || !windows[y].Captured[side])) return;
            if (sourceBState.NeedsComposition && (!windows[y].Current[2+side] || !windows[y].Captured[2+side])) return;
        }
    }
    // Use a separate target even for same-bank feedback. The old image must
    // remain readable until the complete blend has finished.
    const bool fullWidth = WideSourceScale != ScaleFactor;
    const WideCaptureStrips strips {WideMelon::Width(), WideMelon::CaptureOverlap()};
    const int width = (fullWidth ? WideMelon::Width() : strips.PackedWidth()) * WideSourceScale;
    const int height = 192 * WideSourceScale;
    GLint oldRead, oldDraw, oldProgram, oldViewport[4];
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &oldRead);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &oldDraw);
    glGetIntegerv(GL_CURRENT_PROGRAM, &oldProgram);
    glGetIntegerv(GL_VIEWPORT, oldViewport);
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    if (!WideScratchTex)
    {
        GLint minFilter = GL_NEAREST, magFilter = GL_NEAREST;
        if (fullWidth)
        {
            glBindTexture(GL_TEXTURE_2D, WideOutputTex3D);
            glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &minFilter);
            glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &magFilter);
        }
        glGenTextures(1, &WideScratchTex);
        glBindTexture(GL_TEXTURE_2D, WideScratchTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minFilter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, magFilter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
    if (!WideScratchFB) glGenFramebuffers(1, &WideScratchFB);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, WideScratchFB);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, WideScratchTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glViewport(0, 0, width, height);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glUseProgram(WideCaptureShader);
    glUniform1i(glGetUniformLocation(WideCaptureShader, "uWidth"), WideMelon::Width());
    glUniform1i(glGetUniformLocation(WideCaptureShader, "uOverlap"), WideMelon::CaptureOverlap());
    glUniform1i(glGetUniformLocation(WideCaptureShader, "uFullWidth"), fullWidth);
    glUniform1i(glGetUniformLocation(WideCaptureShader, "uSourceBFullWidth"), sourceBState.FullWidth);
    glUniform2i(glGetUniformLocation(WideCaptureShader, "uCompose"), !capture.SrcA, sourceBState.NeedsComposition);
    glUniform1i(glGetUniformLocation(WideCaptureShader, "uMode"), mode);
    glUniform2i(glGetUniformLocation(WideCaptureShader, "uBlend"), capture.EVA, capture.EVB);
    glUniform1i(glGetUniformLocation(WideCaptureShader, "InputA"), 0);
    glUniform1i(glGetUniformLocation(WideCaptureShader, "InputB"), 1);
    glBindBuffer(GL_UNIFORM_BUFFER, WideWindowUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(windows), windows);
    glBindBufferBase(GL_UNIFORM_BUFFER, 29, WideWindowUBO);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, sourceB);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, WideOutputTex3D);
    glBindVertexArray(FPVertexArrayID);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    std::swap(WideScratchTex, WideCaptureTex[bank]);
    WideCapture[bank].Serial = event.Serial;
    WideCapture[bank].FullWidth = fullWidth;
    for (int y = 0; y < 192; ++y)
        for (int side = 0; side < 2; ++side)
        {
            // Feedback already contains its effects, but its native copy can
            // still contain the original framing columns.
            const u32 border = WideCaptureRepairBits(mode,capture.EVA,capture.EVB,
                !capture.SrcA ? windows[y].Current[side] : 0,windows[y].Current[2 + side]);
            WideCapture[bank].EdgePolicy[y][side] = WideEdgeVisible | border;
        }
    if (WideCaptureFB[bank])
    {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, WideCaptureFB[bank]);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, WideCaptureTex[bank], 0);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, oldRead);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, oldDraw);
    glUseProgram(oldProgram);
    glViewport(oldViewport[0], oldViewport[1], oldViewport[2], oldViewport[3]);
    if (scissor) glEnable(GL_SCISSOR_TEST);
}

void GLRenderer::StoreWideCapture(const sLastDisplayCaptureDebug& capture,
                                 const sHighResDisplayCaptureEvent& event)
{
    if (!WideMelon::Enabled() || capture.DstBlock >= 4) return;
    const u32 bank = capture.DstBlock;
    if (WideMelon::Rectangular()) { StoreRectangularCapture(capture, event); return; }
    if (WideMelon::Vertical()) { StoreVerticalCapture(capture, event); return; }
    if (capture.UsesSrcB) { StoreWideFeedbackCapture(capture, event); return; }
    WideFeedbackSerial[bank] = 0;
    WideCapture[bank] = {};
    // The side strips are presentation data belonging to this exact capture,
    // never additional emulated VRAM. Keep the source-A-only copy path cheap;
    // tracked source-B feedback is composed separately above.
    const auto nativeSourceKind = static_cast<FinalCaptureSourceKind>(capture.FinalNativeSourceAKind);
    const bool nativePostprocessSource = capture.FinalNativeSourceA &&
        event.RejectReason == HighResCaptureRejectReason::FinalNativePostprocessSource &&
        nativeSourceKind == (capture.SrcA ? FinalCaptureSourceKind::FinalNativeResolved3D
                                         : FinalCaptureSourceKind::FinalNativeEngineOutput);
    // Native Stack's OBJ layers prevent a full high-resolution center product,
    // but do not invalidate the separately rendered direct-3D margins.
    const bool nativeStackSource = !capture.FinalNativeSourceA && !capture.SrcA &&
        event.RejectReason == HighResCaptureRejectReason::DirtyOrPartialSource &&
        event.SourceKind == HighResCaptureSourceKind::NativeOnlyOutput2D &&
        event.SourceOBJOnlyDirtyOrPartial &&
        event.SourceWholeScenePath == static_cast<u32>(GLRenderer2D::WholeSceneRenderPath::LegacyNativeUpscale);
    const bool nativeWideSource = (nativePostprocessSource || nativeStackSource) &&
        CanRetainNativeCompositionWideSource(
            event.SourceWholeSceneYStart <= 0 && event.SourceWholeSceneYEnd >= 192,
            capture.SrcA != 0, event.SourceDirect3DVisible,
            event.SourceVisibleBGLayers, event.SourceBGLayerTypes, event.SourceVisibleBitmapMask);
    const bool highResWideSource = !capture.FinalNativeSourceA &&
        event.RejectReason == HighResCaptureRejectReason::None &&
        (event.ProductMask & HighResCaptureProductFullEquivalent) &&
        (capture.SrcA || (event.SourceDirect3DVisible &&
          event.SourceKind == HighResCaptureSourceKind::CleanEngineA2DOutput));
    if (!WideOutputTex3D || !event.Valid || !event.Serial ||
        !IsFullDisplayHighResCaptureEventRecord(event, bank) ||
        event.DstOffset != 0 || capture.UsesSrcB ||
        (!highResWideSource && !nativeWideSource))
        return;

    std::array<std::array<u32, 2>, 192> edgePolicy;
    std::array<std::array<u32, 2>, 192> backdropPolicy = {};
    for (auto& row : edgePolicy) row = {WideEdgeVisible, WideEdgeVisible};
    for (int y = 0; y < 192; ++y)
        if (CaptureConfig.uSrcAOffset[y] != 0) return;
    if (!capture.SrcA)
    {
        const auto& renderer = *static_cast<GLRenderer2D*>(Rend2D_A.get());
        if (renderer.GPU2D.ForcedBlank) return;
        for (int y = 0; y < 192; ++y)
        {
            const auto& row = renderer.ScanlineConfig.uScanline[y];
            if (row.BGOffset[0][0] != 0 || row.BGOffset[0][1] != y || row.BGMosaicEnable[0]) return;
            for (int side = 0; side < 2; ++side)
            {
                edgePolicy[y][side] = MakeWideWindowEdgePolicy(row, 0, side != 0,
                    row.OBJWindowEnabled != 0);
                backdropPolicy[y][side] = MakeWideWindowPolicy(row, 0, side ? 255 : 0,
                    row.OBJWindowEnabled != 0, true);
                // Unproven rows stay black in both live and captured presentation.
            }
        }
    }

    const WideCaptureStrips strips {WideMelon::Width(), WideMelon::CaptureOverlap()};
    const int stripWidth = strips.StripWidth() * ScaleFactor;
    const int sourceStripWidth = strips.StripWidth() * WideSourceScale;
    const int sourceRight = strips.RightSource() * WideSourceScale;
    const int sourceHeight = 192 * WideSourceScale;
    // At native 3D resolution, retain the small source image and its sampler.
    // Resampling into packed strips would change the live renderer's filtering
    // and boundary taps. A native full viewport is smaller than 4x side strips.
    const bool fullWidth = WideSourceScale != ScaleFactor;
    // This auxiliary copy must leave the native capture pipeline's state intact.
    GLint previousReadFB, previousDrawFB;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previousReadFB);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &previousDrawFB);
    const GLboolean scissorEnabled = glIsEnabled(GL_SCISSOR_TEST);
    const bool attachCaptureTexture = !WideCaptureTex[bank] || !WideCaptureFB[bank];
    if (!WideCaptureTex[bank])
    {
        GLint previousTexture;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &previousTexture);
        GLint minFilter = GL_NEAREST, magFilter = GL_NEAREST;
        GLint wrapS = GL_CLAMP_TO_EDGE, wrapT = GL_CLAMP_TO_EDGE;
        if (fullWidth)
        {
            glBindTexture(GL_TEXTURE_2D, WideOutputTex3D);
            glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &minFilter);
            glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &magFilter);
            glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, &wrapS);
            glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, &wrapT);
        }
        glGenTextures(1, &WideCaptureTex[bank]);
        glBindTexture(GL_TEXTURE_2D, WideCaptureTex[bank]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minFilter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, magFilter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrapS);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrapT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
                     fullWidth ? WideMelon::Width() * WideSourceScale : stripWidth * 2,
                     fullWidth ? sourceHeight : ScreenH, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindTexture(GL_TEXTURE_2D, previousTexture);
    }
    if (!WideCaptureFB[bank]) glGenFramebuffers(1, &WideCaptureFB[bank]);
    if (!WideCaptureReadFB) glGenFramebuffers(1, &WideCaptureReadFB);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, WideCaptureReadFB);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, WideOutputTex3D, 0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, WideCaptureFB[bank]);
    // Feedback swaps update their attachment once, rather than forcing an
    // attachment change on every ordinary source-A copy.
    if (attachCaptureTexture)
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, WideCaptureTex[bank], 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glDisable(GL_SCISSOR_TEST);
    // Compute publishes image writes for texture sampling; this consumer reads
    // the image through a framebuffer attachment instead.
    if (IsCompute) glMemoryBarrier(GL_FRAMEBUFFER_BARRIER_BIT);
    if (fullWidth)
    {
        const int width = WideMelon::Width() * WideSourceScale;
        glBlitFramebuffer(0, 0, width, sourceHeight, 0, 0, width, sourceHeight,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
    else
    {
        glBlitFramebuffer(0, 0, sourceStripWidth, sourceHeight, 0, 0, stripWidth, ScreenH,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBlitFramebuffer(sourceRight, 0,
                          sourceRight + sourceStripWidth, sourceHeight,
                          stripWidth, 0, stripWidth * 2, ScreenH, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, previousReadFB);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, previousDrawFB);
    if (scissorEnabled) glEnable(GL_SCISSOR_TEST);
    // Capture excludes master brightness. Apply the captured engine effect
    // first, then the consuming layer's effect and physical display brightness.
    WideCapture[bank] = {event.Serial, fullWidth, edgePolicy, backdropPolicy, !capture.SrcA};
}

int GLRenderer::FindWideVRAMDisplay(u32 dispCnt) const
{
    if (((dispCnt >> 16) & 3) != 2) return -1;
    const int bank = (dispCnt >> 18) & 3;
    return CanPresentWideVRAMCapture(GPU.VRAMMap_LCDC & (1u << bank),
        CaptureOutput256Valid[bank], WideCaptureTex[bank] != 0,
        WideCapture[bank].Serial, HighResDisplayCapture256Event[bank].Serial,
        WideFeedbackSerial[bank]) ? bank : -1;
}

int GLRenderer::FindWideCapture(const GLRenderer2D& renderer,
                              int ystart, int yend, int& layer) const
{
    layer = -1;
    if (ystart < 0 || yend > 192 || ystart >= yend) return -1;
    int bank = -1;
    for (int bg = 0; bg < 4; ++bg)
    {
        if (!(renderer.LayerEnable & (1u << bg))) continue;
        const auto& cfg = renderer.LayerConfig.uBGConfig[bg];
        if (cfg.Type != 8) continue;
        // A translated, rotated or scaled capture cannot borrow untransformed
        // side strips. Ordinary overlays remain confined to the native center.
        if (bg < 2 || bank >= 0 || cfg.Size[0] != 256 || cfg.Size[1] < 192) return -1;
        for (int y = ystart; y < yend; ++y)
        {
            const auto& row = renderer.ScanlineConfig.uScanline[y];
            const auto& matrix = row.BGRotscale[bg - 2];
            if (matrix[0] != 256 || matrix[1] != 0 || matrix[2] != 0 || matrix[3] != 256 ||
                row.BGOffset[bg][0] != 0 || row.BGOffset[bg][1] != y * 256 ||
                row.BGMosaicEnable[bg]) return -1;
        }
        bank = cfg.TileOffset & 3;
        layer = bg;
    }
    if (bank < 0)
    {
        if (!(renderer.LayerEnable & 0x10) || !renderer.OBJEnable) return -1;
        // An enabled direct-color bitmap with no mapped VRAM contributes no
        // pixels. Do not let it hide an otherwise exact OBJ capture copy.
        for (int bg = 0; bg < 4; ++bg)
        {
            if (!(renderer.LayerEnable & (1u << bg))) continue;
            const u32* mapping = renderer.GPU2D.Num ? GPU.VRAMMap_BBG : GPU.VRAMMap_ABG;
            const int count = renderer.GPU2D.Num ? 8 : 32;
            if (!IsUnmappedWideBitmap(renderer.LayerConfig.uBGConfig[bg].Type, mapping, count)) return -1;
        }
        WideCaptureLayout layout;
        int capturePriority = -1, otherPriority = 512;
        for (int i = 0; i < renderer.NumSprites; ++i)
        {
            const auto& s = renderer.SpriteConfig.uOAM[i];
            const int priority = s.BGPrio * 128 + i;
            if (s.Type < 3)
            {
                otherPriority = std::min(otherPriority, priority);
                continue;
            }
            // 256-wide bitmap OBJ, opaque and placed at its source coordinate.
            // DS OBJ Y wraps at 256: stored -128 also draws at screen row 128.
            if (s.Type != 4 || s.OBJMode != 3 || s.PalOffset != 16 || s.Mosaic ||
                s.Rotscale != static_cast<u32>(-1) || s.Flip[0] || s.Flip[1] ||
                s.Size[0] != s.BoundSize[0] || s.Size[1] != s.BoundSize[1] ||
                !layout.Add(s.Position[0], s.Position[1] & 255, s.Size[0], s.Size[1],
                            (s.TileOffset >> 1) & 255, (s.TileOffset >> 9) & 255)) return -1;
            const int spriteBank = s.TileStride & 3;
            if (bank >= 0 && bank != spriteBank) return -1;
            bank = spriteBank;
            capturePriority = std::max(capturePriority, priority);
        }
        if (bank < 0 || !layout.Complete() || otherPriority < capturePriority) return -1;
        layer = 4;
    }
    const auto& event = HighResDisplayCapture256Event[bank];
    if (WideMelon::Vertical())
    {
        if (!WideCaptureTex[bank] || !(WideFeedbackSerial[bank] ||
            (WideCapture[bank].Serial && WideCapture[bank].Serial == event.Serial &&
             IsFullDisplayHighResCaptureExactReplacementRecord(event, bank)))) return -1;
        return bank;
    }
    if (!WideCaptureTex[bank] || !WideCapture[bank].Serial ||
        WideCapture[bank].Serial != event.Serial ||
        !IsFullDisplayHighResCaptureExactReplacementRecord(event, bank)) return -1;
    return bank;
}

const GLRenderer::WideCaptureState* GLRenderer::ResolveWideCapture(const GLRenderer2D& renderer,
    int ystart, int yend, int& layer, GLuint& texture) const
{
    // The center overlay has already verified every consumed row and the
    // presentation state. Never infer a copied source from a similar image.
    if (ystart == 0 && yend == 192 && renderer.CopiedBitmapAppliedGeneration)
    {
        const auto slot = renderer.CopiedBitmapProof.Slot;
        const auto& record = CopiedCaptures.Get(slot);
        const auto& product = CopiedCaptureProducts[slot];
        if (record.Generation == renderer.CopiedBitmapAppliedGeneration &&
            product.EventSerial == renderer.CopiedBitmapAppliedEvent &&
            product.WideTexture && product.WideState.Serial &&
            product.WideState.Serial == product.EventSerial)
        {
            layer = renderer.CopiedBitmapLayer;
            texture = product.WideTexture;
            return &product.WideState;
        }
    }
    const int bank = FindWideCapture(renderer, ystart, yend, layer);
    if (bank < 0) return nullptr;
    texture = WideCaptureTex[bank];
    return &WideCapture[bank];
}

void GLRenderer::RenderWideWings(int ystart, int yend)
{
    if (WideMelon::Rectangular()) { RenderRectangularWings(ystart, yend); return; }
    if (WideMelon::Vertical()) { RenderVerticalWings(ystart, yend); return; }
    if (!WideMelon::Enabled()) return;
    WidePatternRows patterns{};
    GLuint textures[2] = {0, 0};
    int modes[2] = {0, 0};
    WideWindowRow windows[192] = {};
    for (int engine = 0; engine < 2; ++engine)
    {
        auto& renderer = *static_cast<GLRenderer2D*>(engine ? Rend2D_B.get() : Rend2D_A.get());
        const u32 dispCnt = engine ? DispCntB : DispCntA;
        if (!GPU.ScreensEnabled || !renderer.GPU2D.Enabled || renderer.GPU2D.ForcedBlank) continue;
        int layer = 0;
        const WideCaptureState* capturedState = nullptr;
        const bool directVRAM = engine == 0 && ((dispCnt >> 16) & 3) == 2;
        if (directVRAM)
        {
            const int captureBank = FindWideVRAMDisplay(dispCnt);
            if (captureBank < 0) continue;
            textures[engine] = WideCaptureTex[captureBank];
            capturedState = &WideCapture[captureBank];
            modes[engine] = capturedState->FullWidth ? 3 : 2;
        }
        else if (((dispCnt >> 16) & 3) != 1) continue;
        else if (engine == 0 && WideOutputTex3D && (dispCnt & 0x108) == 0x108)
        {
            textures[engine] = WideOutputTex3D;
            modes[engine] = 1;
        }
        else
        {
            capturedState = ResolveWideCapture(renderer, ystart, yend, layer, textures[engine]);
            if (!capturedState) continue;
            modes[engine] = capturedState->FullWidth ? 3 : 2;
        }
        for (int y = ystart; y < yend; ++y)
            for (int side = 0; side < 2; ++side)
            {
                windows[y].Current[engine * 2 + side] = directVRAM ? WideEdgeVisible : MakeWideWindowEdgePolicy(
                    renderer.ScanlineConfig.uScanline[y], layer, side != 0,
                    renderer.ScanlineConfig.uScanline[y].OBJWindowEnabled != 0);
                if (capturedState)
                    windows[y].Captured[engine * 2 + side] = capturedState->EdgePolicy[y][side];
            }
        if (modes[engine] == 1 && WideMelon::ExtendWindows)
        {
            u32 covers[192][2] = {};
            renderer.BuildWideCoverPolicies(ystart, yend, covers, nullptr, &patterns);
            for (int y = ystart; y < yend; ++y)
                for (int side = 0; side < 2; ++side)
                    if (covers[y][side]) windows[y].Current[engine * 2 + side] = covers[y][side];
                    else if ((patterns[y].Policy[side]&3)==3)
                        windows[y].Current[side]=patterns[y].Policy[side];
        }
    }
    const auto& mainRenderer=*static_cast<GLRenderer2D*>(Rend2D_A.get());
    const auto* mainRows=mainRenderer.ScanlineConfig.uScanline;
    const auto letterbox=modes[0]==1 && ystart==0 && yend==192 ?
        FindWideLetterbox(mainRows,mainRenderer.LetterboxEdgeOBJ.data()) : WideLetterbox{};
    for (int y = ystart; y < yend; ++y)
        for (int engine = 0; engine < 2; ++engine)
        {
            const int screen = FinalPassConfig.uScreenSwap[y] ? engine : 1 - engine;
            auto& repair=WideHorizontalRepair[y][screen];
            repair={};
            if (!WideMelon::WidenDisplay(screen) || !modes[engine]) continue;
            if (!engine)
            {
                const int inset=letterbox.ExtendRow(y,mainRows[y],windows[y]);
                if (inset) { repair.fill(inset); continue; }
            }
            for (int side = 0; side < 2; ++side)
            {
                const int slot = engine * 2 + side;
                const u32 policy = windows[y].Current[slot];
                repair[side] = HorizontalRepairWidth(policy, modes[engine] == 1,
                    ShouldFillWideNarrowBorder(policy, windows[y].Captured[slot], modes[engine] >= 2));
            }
        }
    const GLenum outputs[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, WideOutputFB[BackBuffer]);
    glDrawBuffers(2, outputs);
    glViewport(0, 0, WideMelon::Width() * ScaleFactor, ScreenH);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, ystart * ScaleFactor, WideMelon::Width() * ScaleFactor, (yend - ystart) * ScaleFactor);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(WideShader);
    BindWidePatterns(WideShader, patterns, ystart, yend);
    glUniform2i(glGetUniformLocation(WideShader, "uWideDisplays"),
        WideMelon::WidenDisplay(0), WideMelon::WidenDisplay(1));
    glUniform2iv(glGetUniformLocation(WideShader, "uWideModes"), 1, modes);
    glBindBuffer(GL_UNIFORM_BUFFER, WideWindowUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, ystart * sizeof(WideWindowRow),
                    (yend - ystart) * sizeof(WideWindowRow), windows + ystart);
    glBindBufferBase(GL_UNIFORM_BUFFER, 29, WideWindowUBO);
    for (int engine = 0; engine < 2; ++engine)
    {
        const auto& renderer = *static_cast<GLRenderer2D*>(engine ? Rend2D_B.get() : Rend2D_A.get());
        const auto presentation = WideDisplayPresentation(GPU.ScreensEnabled,
            renderer.GPU2D.Enabled, renderer.GPU2D.ForcedBlank, engine,
            engine ? DispCntB : DispCntA, engine ? MasterBrightnessB : MasterBrightnessA);
        glUniform3iv(glGetUniformLocation(WideShader,
            engine ? "uPresentation[1]" : "uPresentation[0]"), 1, presentation.data());
    }
    glUniform1i(glGetUniformLocation(WideShader, "uWideWidth"), WideMelon::Width());
    glUniform1i(glGetUniformLocation(WideShader, "uWideOverlap"), WideMelon::CaptureOverlap());
    glUniform1i(glGetUniformLocation(WideShader, "WideInputA"), 0);
    glUniform1i(glGetUniformLocation(WideShader, "WideInputB"), 1);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, textures[1]);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, textures[0]);
    glBindBuffer(GL_UNIFORM_BUFFER, FPConfigUBO);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(FinalPassConfig), &FinalPassConfig);
    glBindVertexArray(FPVertexArrayID);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

void GLRenderer::CopyWideCenter()
{
    if (!WideMelon::Enabled()) return;
    const int left = (WideMelon::Width() - 256) * ScaleFactor / 2;
    const int top = (WideMelon::Height() - 192) * ScaleFactor / 2;
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, FPOutputFB[BackBuffer]);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, WideOutputFB[BackBuffer]);
    for (int i = 0; i < 2; ++i)
    {
        glReadBuffer(GL_COLOR_ATTACHMENT0 + i);
        glDrawBuffer(GL_COLOR_ATTACHMENT0 + i);
        if (WideMelon::Rectangular())
        {
            const int overlapY = WideMelon::VerticalCaptureOverlap();
            auto band = [&](int y) { return y < overlapY ? 1 : y >= 192-overlapY ? 2 : 0; };
            for (int y = 0; y < 192; )
            {
                const int first = y++;
                const auto widths = WideHorizontalRepair[first][i];
                const int verticalSide = band(first);
                while (y < 192 && WideHorizontalRepair[y][i] == widths && band(y) == verticalSide) ++y;
                const int firstX = widths[0];
                const int lastX = 256 - widths[1];
                for (int x = firstX; x < lastX; )
                {
                    const int start = x++;
                    const bool preserve = (WideNarrowBorderColumns[start][i] & verticalSide) != 0;
                    while (x < lastX && ((WideNarrowBorderColumns[x][i] & verticalSide) != 0) == preserve) ++x;
                    if (preserve) continue;
                    const int x0 = start*ScaleFactor, x1 = x*ScaleFactor;
                    const int y0 = first*ScaleFactor, y1 = y*ScaleFactor;
                    glBlitFramebuffer(x0,y0,x1,y1,left+x0,top+y0,left+x1,top+y1,
                        GL_COLOR_BUFFER_BIT,GL_NEAREST);
                }
            }
            continue;
        }
        const int verticalOverlap = WideMelon::VerticalCaptureOverlap() * ScaleFactor;
        if (verticalOverlap)
        {
            // Preserve real top/bottom scene pixels only in columns where the
            // rotated mask was relaxed; ordinary native artwork remains intact.
            for (int x = 0; x < 256; )
            {
                const int first = x++;
                const u8 sides = WideNarrowBorderColumns[first][i];
                while (x < 256 && WideNarrowBorderColumns[x][i] == sides) ++x;
                const int y0 = (sides & 1) ? verticalOverlap : 0;
                const int y1 = ScreenH - ((sides & 2) ? verticalOverlap : 0);
                const int x0 = first * ScaleFactor, x1 = x * ScaleFactor;
                glBlitFramebuffer(x0, y0, x1, y1, left + x0, top + y0, left + x1, top + y1,
                                  GL_COLOR_BUFFER_BIT, GL_NEAREST);
            }
            continue;
        }
        if (WideMelon::Width() == 256 || !WideMelon::ExtendWindows)
        {
            glBlitFramebuffer(0, 0, ScreenW, ScreenH, left, top, left + ScreenW, top + ScreenH,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
            continue;
        }
        // The wings pass already rendered the actual scene across the overlap,
        // with the captured and consuming effects. Keep those pixels only where
        // a proven narrow border was relaxed. Never change emulated capture VRAM.
        // Batch equal row policies; a full-height border needs just one blit.
        for (int y = 0; y < 192; )
        {
            const int first = y++;
            const auto widths = WideHorizontalRepair[first][i];
            while (y < 192 && WideHorizontalRepair[y][i] == widths) ++y;
            const int x0 = widths[0] * ScaleFactor;
            const int x1 = ScreenW - widths[1] * ScaleFactor;
            const int y0 = first * ScaleFactor, y1 = y * ScaleFactor;
            glBlitFramebuffer(x0, y0, x1, y1, left + x0, top + y0, left + x1, top + y1,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
    }
}

}
