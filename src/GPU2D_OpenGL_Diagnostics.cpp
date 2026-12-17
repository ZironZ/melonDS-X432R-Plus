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
#include <cmath>
#include <cstdio>
#include <cstring>
#include <type_traits>
#include "GPU_OpenGL.h"
#include "GPU2D_OpenGL.h"
#include "WideMelon.h"
#include "NativeLayerDebug.h"

namespace melonDS
{

void GLRenderer2D::SetWholeSceneDebugPoison(bool source3D, bool native3DResolve, bool native3DResolveAlpha)
{
    if (WholeSceneDebugPoison.Source3D != source3D ||
        WholeSceneDebugPoison.Native3DResolve != native3DResolve ||
        WholeSceneDebugPoison.Native3DResolveAlpha != native3DResolveAlpha)
        WholeSceneDebugProducts = {};
    WholeSceneDebugPoison.Source3D = source3D;
    WholeSceneDebugPoison.Native3DResolve = native3DResolve;
    WholeSceneDebugPoison.Native3DResolveAlpha = native3DResolveAlpha;
}

void GLRenderer2D::SetWholeSceneDebugViewsActive(bool active)
{
    if (WholeSceneDebugViewsActive.exchange(active, std::memory_order_relaxed) != active)
        WholeSceneDebugProducts = {};
}

namespace
{
enum class CaptureRepresentationEffectOwner : u8
{
    None = 0,
    CurrentEngine = 1,
    SourceA = 2,
    FinalDisplay = 3,
    Unknown = 4,
};

enum class CaptureRepresentationEffectCompatibility : u8
{
    IncompatibleOrNoProduct = 0,
    Compatible = 1,
    UnknownNeedsProof = 2,
};

enum class CaptureRepresentationFallbackClass : u8
{
    None = 0,
    NativeCurrent = 1,
    PostprocessFinal = 2,
    Overlay = 3,
    ExactFullCapture = 4,
    MissingProduct = 5,
    NormalHybrid = 6,
};

bool CaptureRepresentationHasContentProof(const WholeSceneRenderTrace& trace)
{
    if (trace.CaptureProductKind == WholeSceneCaptureProductKind::None ||
        trace.CaptureRenderAction == WholeSceneCaptureRenderAction::None ||
        trace.CaptureRenderAction == WholeSceneCaptureRenderAction::RenderNormalHybridFallback)
    {
        return false;
    }

    if (trace.CaptureProofKind != WholeSceneCaptureProofKind::None)
        return true;

    return trace.CaptureProductKind == WholeSceneCaptureProductKind::FullCaptureProduct &&
           trace.SourceAFullProductEventValid;
}

bool CaptureRepresentationHasRouteProof(const WholeSceneRenderTrace& trace)
{
    switch (trace.CaptureProofKind)
    {
    case WholeSceneCaptureProofKind::ExactCaptureEvent:
    case WholeSceneCaptureProofKind::RouteStateIdentity:
    case WholeSceneCaptureProofKind::ActiveBackgroundEpoch:
    case WholeSceneCaptureProofKind::HandoffRouteKey:
    case WholeSceneCaptureProofKind::DirectFinalPresentationMatch:
    case WholeSceneCaptureProofKind::CurrentOverlayEligibility:
    case WholeSceneCaptureProofKind::Source3DSceneIdentity:
        return true;
    case WholeSceneCaptureProofKind::None:
    default:
        return false;
    }
}

CaptureRepresentationEffectOwner CaptureRepresentationEffectOwnerForTrace(
    const WholeSceneRenderTrace& trace, WholeSceneRenderPath path)
{
    switch (trace.CaptureRequestKind)
    {
    case WholeSceneCaptureRequestKind::CapturedLayerConsumer:
        return CaptureRepresentationEffectOwner::SourceA;
    case WholeSceneCaptureRequestKind::DirectFinalConsumer:
    case WholeSceneCaptureRequestKind::MainVRAMDisplayConsumer:
        return CaptureRepresentationEffectOwner::FinalDisplay;
    case WholeSceneCaptureRequestKind::LiveOverlayProducer:
    case WholeSceneCaptureRequestKind::HandoffConsumer:
        return CaptureRepresentationEffectOwner::CurrentEngine;
    case WholeSceneCaptureRequestKind::None:
    default:
        break;
    }

    if (path == WholeSceneRenderPath::SourceACaptureReplacement)
        return CaptureRepresentationEffectOwner::SourceA;
    if (path == WholeSceneRenderPath::PhysicalFinalPostprocessInput)
        return CaptureRepresentationEffectOwner::FinalDisplay;
    if (path == WholeSceneRenderPath::CaptureBackedHandoff ||
        path == WholeSceneRenderPath::CaptureEpochOverlay)
        return CaptureRepresentationEffectOwner::CurrentEngine;

    return CaptureRepresentationEffectOwner::None;
}

CaptureRepresentationFallbackClass CaptureRepresentationFallbackForTrace(
    const WholeSceneRenderTrace& trace, WholeSceneRenderPath path)
{
    if (path == WholeSceneRenderPath::Current)
        return CaptureRepresentationFallbackClass::NativeCurrent;
    if (path == WholeSceneRenderPath::PhysicalFinalPostprocessInput)
        return CaptureRepresentationFallbackClass::PostprocessFinal;
    if (path == WholeSceneRenderPath::OverlayOperatorUpscale)
        return CaptureRepresentationFallbackClass::Overlay;
    if (trace.CaptureProductKind == WholeSceneCaptureProductKind::FullCaptureProduct)
        return CaptureRepresentationFallbackClass::ExactFullCapture;
    if (trace.CaptureRenderAction == WholeSceneCaptureRenderAction::RenderNormalHybridFallback)
        return CaptureRepresentationFallbackClass::NormalHybrid;
    if (trace.CaptureProductKind == WholeSceneCaptureProductKind::None &&
        (path == WholeSceneRenderPath::SourceACaptureReplacement ||
         path == WholeSceneRenderPath::CaptureBackedHandoff ||
         path == WholeSceneRenderPath::CaptureEpochOverlay))
        return CaptureRepresentationFallbackClass::MissingProduct;

    return CaptureRepresentationFallbackClass::None;
}

WholeSceneCaptureProductPresentationClass CaptureRepresentationProductClassForTrace(
    const WholeSceneRenderTrace& trace)
{
    return static_cast<WholeSceneCaptureProductPresentationClass>(
        trace.SourceAChosenProductPresentationClass);
}

std::string FormatHex(u32 value, int digits)
{
    char text[16];
    snprintf(text, sizeof(text), "0x%0*X", digits, value);
    return text;
}

std::string StrictAffineUnderlayProofSummary(bool candidate, u32 reasons)
{
    if (!candidate)
        return "not-candidate";
    if (reasons == StrictAffineUnderlayRejectNone)
        return "proven";

    std::string summary;
    auto add = [&summary](const char* reason)
    {
        if (!summary.empty())
            summary += ",";
        summary += reason;
    };
    if (reasons & StrictAffineUnderlayRejectInvalidRange)
        add("invalid-range");
    if (reasons & StrictAffineUnderlayRejectLowerBG)
        add("lower-bg");
    if (reasons & StrictAffineUnderlayRejectLowerOBJ)
        add("lower-obj");
    if (reasons & StrictAffineUnderlayRejectBackdropVaries)
        add("varying-backdrop");
    if (reasons & StrictAffineUnderlayRejectTarget1Mismatch)
        add("target1-mismatch");
    if (reasons & StrictAffineUnderlayRejectTarget2Mismatch)
        add("target2-mismatch");
    return summary;
}

const char* DisplayModeName(bool subEngine, u32 mode)
{
    if (subEngine)
    {
        switch (mode & 0x1)
        {
        case 0: return "off";
        case 1: return "BG/OBJ";
        }
    }

    switch (mode & 0x3)
    {
    case 0: return "off";
    case 1: return "BG/OBJ";
    case 2: return "VRAM display";
    case 3: return "display FIFO";
    default: return "unknown";
    }
}

const char* BlendEffectName(u32 effect)
{
    switch (effect & 0x3)
    {
    case 0: return "none";
    case 1: return "alpha";
    case 2: return "brightness up";
    case 3: return "brightness down";
    default: return "unknown";
    }
}

std::string LayerEnableSummary(u32 bits)
{
    std::string text;
    const char* names[5] = {"BG0", "BG1", "BG2", "BG3", "OBJ"};
    for (int i = 0; i < 5; i++)
    {
        if (i)
            text += " ";
        text += names[i];
        text += "=";
        text += (bits & (1u << i)) ? "1" : "0";
    }
    return text;
}

const char* BGLayerTypeName(u32 type)
{
    switch (type)
    {
    case 0: return "text 16-color";
    case 1: return "text 256-color";
    case 2: return "affine";
    case 3: return "affine 256-color";
    case 4: return "bitmap";
    case 5: return "direct-color bitmap";
    case 6: return "Direct3D";
    case 7: return "capture-backed 128-wide bitmap";
    case 8: return "capture-backed 256-wide bitmap";
    default: return "unknown";
    }
}

using DebugRGB = NativeLayerDebugRGB;

// Slow diagnostic readback used only by the whole-scene debug/status UI.
std::string FormatTextureContentStats(const char* label, GLuint texture);

int SourceRankCPU(int mask)
{
    if (mask == (1 << 3)) return 0;
    if (mask == (1 << 2)) return 1;
    if (mask == (1 << 1)) return 2;
    if (mask == (1 << 0)) return 3;
    if (mask == (1 << 4)) return 4;
    if (mask == 0x20) return -1;
    if (mask == 0) return -2;
    return -2;
}

bool IsInFrontCPU(int prioA, int maskA, int prioB, int maskB)
{
    if (maskA == 0)
        return false;
    if (maskB == 0)
        return true;

    if (prioA != prioB)
        return prioA < prioB;

    return SourceRankCPU(maskA) > SourceRankCPU(maskB);
}

enum class DebugStackEffectClass
{
    None,
    Native2D,
    Direct3D,
};

struct DebugQuantizedColor
{
    int r;
    int g;
    int b;
    int a;
};

struct DebugStackEffectInfo
{
    int effect = 0;
    int eva = 0;
    int evb = 0;
    int evy = 0;
};

DebugQuantizedColor QuantizeDebugColorCPU(u32 color)
{
    const u8* chan = reinterpret_cast<const u8*>(&color);
    return {
        chan[0] >> 2,
        chan[1] >> 2,
        chan[2] >> 2,
        chan[3] >> 3,
    };
}

DebugStackEffectInfo ResolveStackEffectInfoCPU(int blendCnt,
                                               int blendEffect,
                                               bool blendAllowed,
                                               int specialType,
                                               int sourceMask1,
                                               int sourceMask2,
                                               const DebugQuantizedColor& topColor,
                                               int eva,
                                               int evb,
                                               int evy)
{
    DebugStackEffectInfo info;
    info.evy = evy;

    if ((specialType != 0) && ((blendCnt & (sourceMask2 << 8)) != 0))
    {
        if (specialType == 1)
        {
            info.effect = 4;
            info.eva = (topColor.a & 0x1F) + 1;
            info.evb = 32 - info.eva;
        }
        else if (specialType == 2)
        {
            info.effect = 1;
            info.eva = eva;
            info.evb = evb;
        }
        else
        {
            info.effect = 1;
            info.eva = topColor.a;
            info.evb = 16 - info.eva;
        }
    }
    else if (((blendCnt & sourceMask1) != 0) && blendAllowed)
    {
        info.effect = blendEffect;
        if (info.effect == 1)
        {
            if ((blendCnt & (sourceMask2 << 8)) != 0)
            {
                info.eva = eva;
                info.evb = evb;
            }
            else
            {
                info.effect = 0;
            }
        }
        else if (info.effect != 2 && info.effect != 3)
        {
            info.effect = 0;
        }
    }

    if ((info.effect == 2 || info.effect == 3) && info.evy == 0)
        info.effect = 0;

    return info;
}

DebugQuantizedColor ApplyStackEffectCPU(const DebugQuantizedColor& topColor,
                                        const DebugQuantizedColor& secondColor,
                                        const DebugStackEffectInfo& effect)
{
    DebugQuantizedColor out = topColor;

    auto clamp6 = [](int value) -> int { return std::min<int>(0x3F, std::max<int>(0, value)); };
    auto alphaBlend16 = [&](int top, int second) -> int {
        return clamp6(((top * effect.eva) + (second * effect.evb) + 0x8) >> 4);
    };
    auto alphaBlend32 = [&](int top, int second) -> int {
        return clamp6(((top * effect.eva) + (second * effect.evb) + 0x10) >> 5);
    };
    auto brightnessUp = [&](int top) -> int {
        return clamp6(top + ((((0x3F - top) * effect.evy) + 0x8) >> 4));
    };
    auto brightnessDown = [&](int top) -> int {
        return clamp6(top - (((top * effect.evy) + 0x7) >> 4));
    };

    if (effect.effect == 1)
    {
        out.r = alphaBlend16(topColor.r, secondColor.r);
        out.g = alphaBlend16(topColor.g, secondColor.g);
        out.b = alphaBlend16(topColor.b, secondColor.b);
    }
    else if (effect.effect == 2)
    {
        out.r = brightnessUp(topColor.r);
        out.g = brightnessUp(topColor.g);
        out.b = brightnessUp(topColor.b);
    }
    else if (effect.effect == 3)
    {
        out.r = brightnessDown(topColor.r);
        out.g = brightnessDown(topColor.g);
        out.b = brightnessDown(topColor.b);
    }
    else if (effect.effect == 4)
    {
        out.r = alphaBlend32(topColor.r, secondColor.r);
        out.g = alphaBlend32(topColor.g, secondColor.g);
        out.b = alphaBlend32(topColor.b, secondColor.b);
    }

    return out;
}

int MaxDebugRGBDeltaCPU(const DebugQuantizedColor& a, const DebugQuantizedColor& b)
{
    return std::max({
        std::abs(a.r - b.r),
        std::abs(a.g - b.g),
        std::abs(a.b - b.b),
    });
}

DebugStackEffectClass ClassifyStackEffectCPU(int blendCnt,
                                             int blendEffect,
                                             bool blendAllowed,
                                             int specialType,
                                             int sourceMask1,
                                             int sourceMask2,
                                             int evy)
{
    constexpr int direct3DMask = 1 << 0;
    int effect = 0;
    bool usesDirect3D = false;

    if ((specialType != 0) && ((blendCnt & (sourceMask2 << 8)) != 0))
    {
        effect = (specialType == 1) ? 4 : 1;
        usesDirect3D = sourceMask1 == direct3DMask || sourceMask2 == direct3DMask;
    }
    else if (((blendCnt & sourceMask1) != 0) && blendAllowed)
    {
        effect = blendEffect;
        if (effect == 1)
        {
            if ((blendCnt & (sourceMask2 << 8)) != 0)
                usesDirect3D = sourceMask1 == direct3DMask || sourceMask2 == direct3DMask;
            else
                effect = 0;
        }
        else if (effect == 2 || effect == 3)
        {
            if (evy != 0)
                usesDirect3D = sourceMask1 == direct3DMask;
            else
                effect = 0;
        }
        else
        {
            effect = 0;
        }
    }

    if (effect == 0)
        return DebugStackEffectClass::None;
    return usesDirect3D ? DebugStackEffectClass::Direct3D : DebugStackEffectClass::Native2D;
}

u32 HashDebugColor(u32 value)
{
    value ^= value >> 16;
    value *= 0x7feb352dU;
    value ^= value >> 15;
    value *= 0x846ca68bU;
    value ^= value >> 16;
    return value;
}

DebugRGB BGMetaDebugColorCPU(int sourceType, int sourceID)
{
    if (sourceType == 0)
        return {32, 32, 32};

    const u32 hash = HashDebugColor((static_cast<u32>(sourceType) << 24) ^ static_cast<u32>(sourceID));
    return {
        static_cast<u8>(64 + (hash & 0xBF)),
        static_cast<u8>(64 + ((hash >> 8) & 0xBF)),
        static_cast<u8>(64 + ((hash >> 16) & 0xBF)),
    };
}

const char* FinalUpscale3DFilterName(RendererSettings::FinalUpscale3DDownsampleFilter filter)
{
    switch (filter)
    {
    case RendererSettings::FinalUpscale3DDownsampleFilter::Linear:
        return "linear";
    case RendererSettings::FinalUpscale3DDownsampleFilter::Tent:
        return "tent";
    case RendererSettings::FinalUpscale3DDownsampleFilter::Area:
    default:
        return "area/box";
    }
}

bool IsHighResDebugView(WholeScene2DDebugView view)
{
    using DebugView = WholeScene2DDebugView;
    return view == DebugView::HighResBG0Color ||
           view == DebugView::HighResBG1Color ||
           view == DebugView::HighResBG2Color ||
           view == DebugView::HighResBG3Color ||
           view == DebugView::HighResBG0Meta ||
           view == DebugView::HighResBG1Meta ||
           view == DebugView::HighResBG2Meta ||
           view == DebugView::HighResBG3Meta ||
           view == DebugView::HighResOBJColor ||
           view == DebugView::HighResOBJFlags ||
           view == DebugView::HighResOBJCoverage;
}

bool IsOverlayDebugView(WholeScene2DDebugView view)
{
    using DebugView = WholeScene2DDebugView;
    return view == DebugView::OverlayOperatorColor ||
           view == DebugView::OverlayUnderlayWeight ||
           view == DebugView::OverlayReconstructedNative ||
           view == DebugView::OverlayReconstructionError ||
           view == DebugView::OverlayValidityConfidence ||
           view == DebugView::OverlayOwnershipReason ||
           view == DebugView::OverlayEnhancedUnderlay ||
           view == DebugView::OverlayTrueNativeFinal ||
           view == DebugView::OverlayFinalResult;
}

bool IsAuxiliaryWholeSceneDebugView(WholeScene2DDebugView view)
{
    using DebugView = WholeScene2DDebugView;
    return (view >= DebugView::StrictAffineOverlapSemantic &&
            view <= DebugView::StrictAffineOverlapSubpixelCoverage) ||
           view == DebugView::StrictAffineCandidate ||
           view == DebugView::StrictAffineNativeReference ||
           view == DebugView::StrictAffineDownsampleDifference ||
           view == DebugView::StrictAffineEnhancedBG2Source ||
           view == DebugView::StrictAffineEnhancedBG3Source ||
           view == DebugView::StrictAffineEnhancedOBJSource ||
           view == DebugView::StrictAffineTransformedOBJColor ||
           view == DebugView::StrictAffineTransformedOBJCoverage ||
           view == DebugView::StrictAffineOrdinaryOBJBand0Color ||
           view == DebugView::StrictAffineOrdinaryOBJBand0Coverage ||
           view == DebugView::StrictAffineOrdinaryOBJBand0Scaled ||
           view == DebugView::StrictAffineResolvedOrdinaryOBJ ||
           view == DebugView::OverlayUnderlayWeight ||
           view == DebugView::OverlayReconstructedNative ||
           view == DebugView::OverlayReconstructionError ||
           view == DebugView::OverlayValidityConfidence ||
           view == DebugView::OverlayOwnershipReason ||
           view == DebugView::HybridSelector ||
           view == DebugView::HybridCoverageMiss ||
           view == DebugView::HybridForegroundAlpha ||
           view == DebugView::HybridFinalSource ||
           view == DebugView::SandwichLower2D ||
           view == DebugView::SandwichUpper2D ||
           view == DebugView::SandwichEligibility;
}

int HighResDebugBGIndex(WholeScene2DDebugView view)
{
    using DebugView = WholeScene2DDebugView;
    switch (view)
    {
    case DebugView::HighResBG0Color:
    case DebugView::HighResBG0Meta:
        return 0;
    case DebugView::HighResBG1Color:
    case DebugView::HighResBG1Meta:
        return 1;
    case DebugView::HighResBG2Color:
    case DebugView::HighResBG2Meta:
        return 2;
    case DebugView::HighResBG3Color:
    case DebugView::HighResBG3Meta:
        return 3;
    default:
        return -1;
    }
}

int NativeLayerDebugIndex(WholeScene2DDebugView view)
{
    using DebugView = WholeScene2DDebugView;
    switch (view)
    {
    case DebugView::NativeBG0Color:
        return 0;
    case DebugView::NativeBG1Color:
        return 1;
    case DebugView::NativeBG2Color:
        return 2;
    case DebugView::NativeBG3Color:
        return 3;
    case DebugView::NativeOBJColor:
        return 4;
    case DebugView::NativeOBJFlags:
        return 5;
    case DebugView::NativeOBJCoverage:
        return 6;
    default:
        return -1;
    }
}

bool IsNativeLayerDebugView(WholeScene2DDebugView view)
{
    return NativeLayerDebugIndex(view) >= 0;
}
}

void GLRenderer2D::AppendWholeSceneModeStatus(std::string& status) const
{
    if (CompositionMode() == RendererSettings::WholeScene2DScaleMode::HighResCompositor)
        status += "\nMode: high-resolution compositor.";
    else if (CompositionMode() == RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale ||
             CompositionMode() == RendererSettings::WholeScene2DScaleMode::OverlayOperatorUpscale ||
             CompositionMode() == RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale)
    {
        if (CompositionMode() == RendererSettings::WholeScene2DScaleMode::OverlayOperatorUpscale ||
            CompositionMode() == RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale)
        {
            status += CompositionMode() == RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale
                ? "\nMode: conservative hybrid overlay upscale."
                : "\nMode: presentation overlay upscale.";
            if (CompositionMode() == RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale)
            {
                status += "\nConservative hybrid selects high-resolution foreground Direct3D, uses overlay assist for clean 2D-over-3D, and falls back to true native presentation elsewhere.";
                if (WholeSceneScaleHybridWindowEdgeAssist)
                    status += "\nHybrid window-edge assist is enabled for safe window-excluded 2D regions and their visible operator boundaries.";
                if (WholeSceneScaleHybridTarget2AlphaBlendAssist)
                    status += "\nHybrid target2 alpha-blend assist is enabled for Direct3D under native alpha-blended 2D.";
                if (WholeSceneScaleHybridNativeEffectGuard)
                    status += "\nHybrid native-effect guard is enabled near native 2D special-effect regions.";
                if (WholeSceneScaleHybridForeground2DBase)
                    status += "\nHybrid foreground boundary 2D base is enabled for safe Direct3D-absent fallback halos.";
                if (WholeSceneScaleHybridCleanLegacyCandidate)
                    status += "\nHybrid clean native-stack candidate is enabled for simple Direct3D plus 2D frames.";
                if (WholeSceneScaleHybridStrictAffineHighRes)
                    status += "\nStrict high-resolution affine geometry is enabled for its bounded admitted BG/OBJ topologies.";
                if (WholeSceneScaleHybridStrictAffineSourceEnhancement)
                {
                    status += "\nAffine source enhancement is requested separately from high-resolution affine geometry.";
                    switch (CurrentStrictAffineSourceEnhancementDecision())
                    {
                    case StrictAffineSourceEnhancementDecision::Spline36CachedAffineSources:
                        status += " Spline36 RGB is reconstructed into a source cache before affine placement.";
                        break;
                    case StrictAffineSourceEnhancementDecision::NativeCachedAffineSources:
                        status += " Native RGB is retained while alpha is reconstructed independently.";
                        break;
                    case StrictAffineSourceEnhancementDecision::Spline36Inline:
                        status += " Spline36 reconstruction is applied only to affine BG and affine OBJ source color.";
                        break;
                    case StrictAffineSourceEnhancementDecision::ArtCNNCachedAffineSources:
                        status += " ArtCNN source reconstruction is applied from the affine BG and fixed-slot affine OBJ caches.";
                        break;
                    case StrictAffineSourceEnhancementDecision::CuNNyCachedAffineSources:
                        status += " CuNNy source reconstruction is applied from the affine BG and fixed-slot affine OBJ caches.";
                        break;
                    case StrictAffineSourceEnhancementDecision::NNEDI3CachedAffineSources:
                        status += " NNEDI3 source reconstruction is applied from the affine BG and fixed-slot affine OBJ caches.";
                        break;
                    case StrictAffineSourceEnhancementDecision::XBRZCachedAffineSources:
                        status += " xBRZ RGBA source reconstruction is applied from the affine BG and fixed-slot affine OBJ caches; affine OBJ stays on this path across identity and uses xBRZ alpha only as presentation coverage.";
                        break;
                    case StrictAffineSourceEnhancementDecision::AlgorithmUnsupported:
                        status += " The selected scaler has no affine-source implementation, so path 12 keeps nearest source sampling.";
                        break;
                    case StrictAffineSourceEnhancementDecision::StrictAffinePathNotSelected:
                        status += " The last OutputPlan did not select path 12, so no enhancement was applied.";
                        break;
                    case StrictAffineSourceEnhancementDecision::Disabled:
                        break;
                    }
                }
                {
                    const char* alphaNames[] = {"native mask", "bilinear", "Spline36", "NNEDI3", "xBRZ"};
                    status += "\nIndependent alpha reconstruction: ";
                    status += alphaNames[static_cast<int>(AffineAlpha)];
                    status += WholeSceneScaleHybridStrictAffineOBJSubpixel2x
                        ? "; sprite sampling: 2x supersampling." : "; sprite sampling: output grid.";
                    status += " RGB, display alpha and source assembly are independent. Native ownership and DS effects retain their semantic inputs.";
                }


                if (WholeSceneScaleHybridStrictAffineTopTextBG)
                    status += "\nCompanion text-BG enhancement is requested; enabled ordinary text BGs participating in an admitted strict-affine scene are reconstructed with the selected scaler. Native binary ownership remains the default; coherent reconstructed coverage and directional masked output AA are selected independently.";
                    status += "\nSupported affine and companion BG presentation uses the selected alpha reconstruction at output resolution. Existing native ownership, effect and underlay admission rules still apply.";
                if (WholeSceneScaleHybridStrictAffineMaskedOBJMLAA)
                    status += "\nDirectional masked output AA is requested; native-coverage ordinary OBJ and companion text-BG ownership drive MLAA-style endpoint searches and nearest opposing-color blends after strict affine rendering. Reconstructed or supersampled contours retain their own coverage.";

                if (ShouldUseWholeSceneHybridOverlayForSuppressedDirect3DAlphaBlend())
                    status += "\nHybrid is using presentation overlay because Direct3D is a zero-weight native alpha-blend target.";
                if (IsWholeSceneHybridFragmentationGuardActive())
                    status += "\nHybrid scanline fragmentation guard is active; fragmented chunks use postprocessing upscale.";
                if (IsWholeSceneCurrentFragmentationGuardActive())
                    status += "\nSevere scanline fragmentation guard is active; fragmented chunks use the current renderer.";
                if (IsWholeSceneCaptureBackedHandoffGuardActive())
                    status += "\nCapture-backed 3D/UI handoff guard is active; captured 3D background copies are ignored while live high-resolution 3D and OBJ/UI are composited separately.";
            }
            if (WholeSceneScaleOverlayLegacyUnderlay)
                status += "\nRaw overlay underlay endpoint is enabled.";
        }
        else
            status += "\nMode: postprocessing upscale.";

        if (WholeSceneScaleFinalUpscaleRender3DNative)
            status += "\n3D renders at native resolution.";
        else
        {
            status += "\nHigh-resolution 3D downsample filter: ";
            status += FinalUpscale3DFilterName(WholeSceneScaleFinalUpscale3DFilter);
            status += ".";
            if (WholeSceneScaleFinalUpscale3DCoverageAware)
                status += "\nCoverage-aware 3D resolve is enabled.";
            status += "\nNative-stage 3D semantics: ";
            status += WholeSceneScaleFinalUpscale3DRepresentativeSemantics ? "representative sample." : "visual resolve alpha.";
            status += "\nNative-stage 3D split: ";
            status += WholeSceneScaleFinalUpscale3DSplitSemantics
                ? "visual RGB/coverage separated from material alpha/presence."
                : "single compositor alpha.";
            if (WholeSceneScaleFinalUpscale3DSplitSemantics && WholeSceneScaleFinalUpscale3DSharpenSplitCoverage)
                status += "\nSplit 3D coverage sharpening is enabled.";
        }

        status += "\nNative-stage 3D input: ";
        status += WholeSceneNative3DSourceDescription(
            WholeSceneTrace.Native3DSource,
            WholeSceneScaleFinalUpscale3DSplitSemantics);
    }
    else
        status += "\nMode: native stack upscale.";

    if (CanUseWholeSceneForegroundOverlayPath())
        status += "\nResolved 2D foreground overlay is active.";
    else if (WholeSceneScaleForegroundOverlay)
        status += "\nResolved 2D foreground overlay is bypassed for this screen.";

    bool hasCaptureFlag = false;
    auto addCaptureFlag = [&](const std::string& flag)
    {
        status += hasCaptureFlag ? ", " : "\nCapture flags: ";
        status += flag;
        hasCaptureFlag = true;
    };

    if (!GPU2D.Num && GPU.CaptureEnable)
        addCaptureFlag("active display capture");

    const u32 dispmode = (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    if (CanScaleMainEngineVRAMDisplayCaptureSourceA(dispmode))
        addCaptureFlag("main VRAM-display source-A capture");

    for (int layer = 0; layer < 4; layer++)
    {
        if (LayerConfig.uBGConfig[layer].Type >= 7)
            addCaptureFlag("capture-backed BG" + std::to_string(layer));
    }

    int captureBackedOBJCount = 0;
    for (int i = 0; i < NumSprites; i++)
    {
        if (SpriteConfig.uOAM[i].Type >= 3)
            captureBackedOBJCount++;
    }
    if (captureBackedOBJCount > 0)
        addCaptureFlag("capture-backed OBJ x" + std::to_string(captureBackedOBJCount));

    if (!hasCaptureFlag)
        status += "\nCapture flags: none.";
}

void GLRenderer2D::AppendWholeSceneRenderTrace(std::string& status) const
{
    auto yesNo = [](bool value) { return value ? "yes" : "no"; };

    status += "\n\nLast render trace:";
    status += "\n  engine: ";
    status += GPU2D.Num ? "B/sub" : "A/main";
    status += "\n  scanline chunk: ";
    status += std::to_string(PreparedPresentation.YStart);
    status += "-";
    status += std::to_string(PreparedPresentation.YEnd);
    status += "\n  actual path: ";
    status += WholeSceneRenderPathName(PreparedPresentation.Path);
    status += "\n  output plan: ";
    status += WholeSceneRenderPathName(WholeScenePlan.SelectedPath);
    status += "\n  selected representation product valid/kind/terminal/compositor-input/caps: ";
    status += yesNo(WholeScenePlan.SelectedRepresentationProduct.Valid);
    status += "/";
    status += std::to_string(static_cast<int>(
        WholeScenePlan.SelectedRepresentationProduct.Kind));
    status += "/";
    status += yesNo(
        WholeScenePlan.SelectedRepresentationProduct.TerminalCompleted);
    status += "/";
    status += yesNo(
        WholeScenePlan.SelectedRepresentationProduct.CompositorInputEligible);
    status += "/";
    status += std::to_string(
        WholeScenePlan.SelectedRepresentationProduct.CapabilityMask);
    status += "; source/row/product identity ";
    status += std::to_string(
        WholeScenePlan.SelectedRepresentationProduct.SourceGeneration);
    status += "/";
    status += std::to_string(
        WholeScenePlan.SelectedRepresentationProduct.RowEpochIdentity);
    status += "/";
    status += std::to_string(
        WholeScenePlan.SelectedRepresentationProduct.ProductIdentity);
    status += "; decision parity ";
    status += WholeSceneExecutionTrace.DecisionParity ? "yes" : "no";
    status += "; source ";
    status += std::to_string(static_cast<int>(WholeScenePlan.DecisionSource));
    status += "; execution kind planned/executed ";
    status += std::to_string(static_cast<int>(WholeScenePlan.ExecutionKind));
    status += "/";
    status += std::to_string(static_cast<int>(
        WholeSceneExecutionTrace.ExecutedExecutionKind));
    status += "\n  output plan compositor recipe bound/reason/executed/parity/hash: ";
    status += yesNo(WholeSceneRecipePreparation.Compositor.Bound);
    status += "/";
    status += std::to_string(static_cast<int>(
        WholeSceneRecipePreparation.Compositor.Reason));
    status += "/";
    status += yesNo(
        WholeSceneExecutionTrace.CompositorRecipeExecutionObserved);
    status += "/";
    status += yesNo(WholeSceneExecutionTrace.CompositorRecipeParity);
    status += "/";
    status += std::to_string(
        WholeSceneRecipePreparation.Compositor.Recipe.RecipeHash);
    status += "; row epoch ";
    status += std::to_string(
        WholeSceneRecipePreparation.Compositor.Recipe.RowEpochIdentity);
    status += "; fallback policy/disposition/reason/prepared hash ";
    status += std::to_string(static_cast<int>(
        WholeScenePlan.CompositorFallbackPolicy));
    status += "/";
    status += std::to_string(static_cast<int>(
        WholeSceneExecutionTrace.CompositorExecutionDisposition));
    status += "/";
    status += std::to_string(static_cast<int>(
        WholeSceneExecutionTrace.CompositorExecutionReason));
    status += "/";
    status += std::to_string(
        WholeSceneExecutionTrace.PreparedCompositorRecipeHash);
    status += "; effect owner/state/scope ";
    status += std::to_string(static_cast<int>(
        WholeSceneRecipePreparation.Compositor.Recipe.EffectOwner));
    status += "/";
    status += std::to_string(
        WholeSceneRecipePreparation.Compositor.Recipe.EffectState.StateHash);
    status += "/";
    status += yesNo(WholeSceneCompositorRecipeProductsCoverScope(
        WholeSceneRecipePreparation.Compositor.Recipe));
    status += "\n  output plan compositor planned/actual ready/rejection/inputs: ";
    status += yesNo(WholeSceneRecipePreparation.Compositor.Recipe.Ready);
    status += "/";
    status += FormatHex(
        WholeSceneRecipePreparation.Compositor.Recipe.RejectionMask, 4);
    status += "/";
    status += std::to_string(
        WholeSceneRecipePreparation.Compositor.Recipe.Inputs.size());
    status += " -> ";
    status += yesNo(WholeSceneExecutionTrace.ExecutedCompositorRecipe.Ready);
    status += "/";
    status += FormatHex(
        WholeSceneExecutionTrace.ExecutedCompositorRecipe.RejectionMask, 4);
    status += "/";
    status += std::to_string(
        WholeSceneExecutionTrace.ExecutedCompositorRecipe.Inputs.size());
    status += "; resolved OBJ/enhanced BG/coverage BG ";
    status += yesNo(WholeSceneCompositorRecipeHasInput(
        WholeSceneExecutionTrace.ExecutedCompositorRecipe,
        WholeSceneCompositorInputKind::ResolvedOBJSurface));
    status += "/";
    status += FormatHex(WholeSceneCompositorRecipeEnhancedBGMask(
        WholeSceneExecutionTrace.ExecutedCompositorRecipe), 1);
    status += "/";
    status += FormatHex(
        WholeSceneCompositorRecipeReconstructedBGCoverageMask(
            WholeSceneExecutionTrace.ExecutedCompositorRecipe), 1);
    status += "\n  ordered presentation recipe bound/executed/parity/dependency/hash: ";
    status += yesNo(WholeSceneRecipePreparation.OrderedPresentation.Bound);
    status += "/";
    status += yesNo(
        WholeSceneExecutionTrace.OrderedPresentationRecipeExecutionObserved);
    status += "/";
    status += yesNo(
        WholeSceneExecutionTrace.OrderedPresentationRecipeParity);
    status += "/";
    status += std::to_string(
        WholeSceneRecipePreparation.OrderedPresentation.Recipe.
            DependencyRecipeHash);
    status += "/";
    status += std::to_string(
        WholeSceneRecipePreparation.OrderedPresentation.Recipe.RecipeHash);
    status += "; row epoch ";
    status += std::to_string(
        WholeSceneRecipePreparation.OrderedPresentation.Recipe.
            RowEpochIdentity);
    status += "; fallback policy/disposition/reason/prepared base/recipe ";
    status += std::to_string(static_cast<int>(
        WholeScenePlan.OrderedPresentationFallbackPolicy));
    status += "/";
    status += std::to_string(static_cast<int>(
        WholeSceneExecutionTrace.OrderedPresentationExecutionDisposition));
    status += "/";
    status += std::to_string(static_cast<int>(
        WholeSceneExecutionTrace.OrderedPresentationExecutionReason));
    status += "/";
    status += std::to_string(
        WholeSceneExecutionTrace.PreparedOrderedPresentationBaseRecipeHash);
    status += "/";
    status += std::to_string(
        WholeSceneExecutionTrace.PreparedOrderedPresentationRecipeHash);
    status += "; ready/rejection/inputs ";
    status += yesNo(
        WholeSceneRecipePreparation.OrderedPresentation.Recipe.Ready);
    status += "/";
    status += FormatHex(
        WholeSceneRecipePreparation.OrderedPresentation.Recipe.RejectionMask,
        4);
    status += "/";
    status += std::to_string(
        WholeSceneRecipePreparation.OrderedPresentation.Recipe.Inputs.size());
    status += "\n  operand-excluded overlay recipe bound/executed/parity/first/hash: ";
    status += yesNo(
        WholeSceneRecipePreparation.OperandExcludedOverlay.Bound);
    status += "/";
    status += yesNo(
        WholeSceneExecutionTrace.
            OperandExcludedOverlayRecipeExecutionObserved);
    status += "/";
    status += yesNo(
        WholeSceneExecutionTrace.OperandExcludedOverlayRecipeParity);
    status += "/";
    status += std::to_string(
        WholeSceneRecipePreparation.OperandExcludedOverlay.Recipe.
            FirstExcludedOperand);
    status += "/";
    status += std::to_string(
        WholeSceneRecipePreparation.OperandExcludedOverlay.Recipe.RecipeHash);
    status += "; row epoch ";
    status += std::to_string(
        WholeSceneRecipePreparation.OperandExcludedOverlay.Recipe.
            RowEpochIdentity);
    status += "; fallback policy/disposition/reason/prepared hash ";
    status += std::to_string(static_cast<int>(
        WholeScenePlan.OperandExcludedOverlayFallbackPolicy));
    status += "/";
    status += std::to_string(static_cast<int>(
        WholeSceneExecutionTrace.
            OperandExcludedOverlayExecutionDisposition));
    status += "/";
    status += std::to_string(static_cast<int>(
        WholeSceneExecutionTrace.OperandExcludedOverlayExecutionReason));
    status += "/";
    status += std::to_string(
        WholeSceneExecutionTrace.PreparedOperandExcludedOverlayRecipeHash);
    status += "\n  strict affine presentation kind/reason/affine insertion: ";
    status += std::to_string(static_cast<int>(
        WholeSceneExecutionTrace.StrictAffinePresentationExecutionKind));
    status += "/";
    status += std::to_string(static_cast<int>(
        WholeSceneExecutionTrace.StrictAffinePresentationExecutionReason));
    status += "/";
    status += yesNo(
        WholeSceneExecutionTrace.StrictAffinePresentationAffineOBJInsertion);
    status += "\n  strict affine products semantic/resolved/ordered/overlay/atomic/native/insertion/subpixel: ";
    status += yesNo(WholeSceneExecutionTrace.
        StrictAffineProductAssessment.SemanticRecipeReady);
    status += "/";
    status += yesNo(WholeSceneExecutionTrace.
        StrictAffineProductAssessment.ResolvedOBJSurfaceReady);
    status += "/";
    status += yesNo(WholeSceneExecutionTrace.
        StrictAffineProductAssessment.OrderedOperandsReady);
    status += "/";
    status += yesNo(WholeSceneExecutionTrace.
        StrictAffineProductAssessment.OperandExcludedOverlayReady);
    status += "/";
    status += yesNo(WholeSceneExecutionTrace.
        StrictAffineProductAssessment.AtomicOrdinaryBandReady);
    status += "/";
    status += yesNo(WholeSceneExecutionTrace.
        StrictAffineProductAssessment.NativeStackReady);
    status += "/";
    status += yesNo(WholeSceneExecutionTrace.
        StrictAffineProductAssessment.AffineOBJInsertionReady);
    status += "/";
    status += yesNo(WholeSceneExecutionTrace.
        StrictAffineProductAssessment.AffineOBJSubpixel2xReady);
    status += "; ordered affine output-grid/subpixel-2x operands ";
    status += std::to_string(
        WholeSceneExecutionTrace.OrderedAffineOutputGridOperandCount);
    status += "/";
    status += std::to_string(
        WholeSceneExecutionTrace.OrderedAffineSubpixel2xOperandCount);
    status += "\n  deferred scanline strict affine evaluated/eligible/reason: ";
    status += yesNo(WholeSceneTrace.DeferredScanlineStrictAffineEvaluated);
    status += "/";
    status += yesNo(WholeSceneTrace.DeferredScanlineStrictAffineEligible);
    status += "/";
    status += std::to_string(static_cast<int>(
        WholeSceneTrace.DeferredScanlineStrictAffineReason));
    if (WholeSceneTrace.DeferredPromotionFailure != DeferredStrictAffinePromotionFailure::None)
    {
        const char* failure = "ordered OBJ presentation";
        switch (WholeSceneTrace.DeferredPromotionFailure)
        {
        case DeferredStrictAffinePromotionFailure::ResolvedOrdinaryOBJ:
            failure = "resolved ordinary OBJ";
            break;
        case DeferredStrictAffinePromotionFailure::HistoricalSources:
            failure = "historical sources";
            break;
        default:
            break;
        }
        status += "; promotion rejected during ";
        status += failure;
    }
    status += "; historical attempted/valid/used/y-end/native/enhanced ";
    status += yesNo(WholeSceneTrace.
        DeferredStrictAffineHistoricalSourceAttempted);
    status += "/";
    status += yesNo(WholeSceneTrace.
        DeferredStrictAffineHistoricalSourceValid);
    status += "/";
    status += yesNo(WholeSceneTrace.
        DeferredStrictAffineHistoricalSourceUsed);
    status += "/";
    status += std::to_string(WholeSceneTrace.
        DeferredStrictAffineHistoricalSourceYEnd);
    status += "/";
    status += FormatHex(WholeSceneTrace.
        DeferredStrictAffineHistoricalNativeBGMask, 1);
    status += "/";
    status += FormatHex(WholeSceneTrace.
        DeferredStrictAffineHistoricalEnhancedBGMask, 1);
    status += "; row epochs/first transition/first/live ";
    status += std::to_string(WholeSceneTrace.
        DeferredStrictAffineRowSourceEpochCount);
    status += "/";
    status += std::to_string(WholeSceneTrace.
        DeferredStrictAffineFirstSourceTransitionY);
    status += "/";
    status += std::to_string(WholeSceneTrace.
        DeferredStrictAffineFirstRowSourceGeneration);
    status += "/";
    status += std::to_string(WholeSceneTrace.
        DeferredStrictAffineLiveSourceGeneration);
    status += "\n  strict affine block/geometry-required/affine-obj: ";
    status += std::to_string(
        static_cast<int>(WholeScenePlan.StrictAffineBlockReason));
    status += "/";
    status += yesNo(StrictAffineHighResolutionGeometryRequired);
    status += "/";
    status += yesNo(StrictAffineHasAffineOBJ);
    status += "; visible/identity/transformed BG masks ";
    status += FormatHex(StrictAffineVisibleBGMask, 1);
    status += "/";
    status += FormatHex(StrictAffineIdentityEquivalentBGMask, 1);
    status += "/";
    status += FormatHex(StrictAffineTransformedBGMask, 1);
    status += "; identity-stable frames BG2/BG3 ";
    status += std::to_string(GeometryHistory.IdentityFrames[0]);
    status += "/";
    status += std::to_string(GeometryHistory.IdentityFrames[1]);
    status += "; range/fragmentation/conservative ";
    status += std::to_string(WholeScenePlan.ExecutionYStart);
    status += "-";
    status += std::to_string(WholeScenePlan.ExecutionYEnd);
    status += "/";
    status += yesNo(WholeScenePlan.ExecutionCurrentFragmentationFallback);
    status += "; considered representations ";
    status += FormatHex(WholeScenePlan.ConsideredRepresentationMask, 3);
    status += "\n  capability admission changed/reason/initial/rejected unsupported/evidence: ";
    status += yesNo(WholeScenePlan.AdmissionChangedSelection);
    status += "/";
    status += std::to_string(static_cast<int>(WholeScenePlan.AdmissionReason));
    status += "/";
    status += std::to_string(static_cast<int>(WholeScenePlan.InitialSelectedPath));
    status += "/";
    status += FormatHex(WholeScenePlan.AdmissionRejectedUnsupportedChannels, 5);
    status += "/";
    status += FormatHex(WholeScenePlan.AdmissionRejectedEvidenceUnavailableChannels, 5);
    status += "\n  output plan stage/class: ";
    status += std::to_string(static_cast<int>(WholeScenePlan.InsertionStage));
    status += "/";
    status += std::to_string(static_cast<int>(WholeScenePlan.CorrectnessClass));
    status += "; required/reproduced/inactive/unsupported/evidence ";
    status += FormatHex(WholeScenePlan.RequiredChannels, 5);
    status += "/";
    status += FormatHex(WholeScenePlan.ReproducedChannels, 5);
    status += "/";
    status += FormatHex(WholeScenePlan.InactiveChannels, 5);
    status += "/";
    status += FormatHex(WholeScenePlan.UnsupportedChannels, 5);
    status += "/";
    status += FormatHex(WholeScenePlan.EvidenceUnavailableChannels, 5);
    status += "\n  output plan transforms planned/observed/unobserved/disagreed/unexpected: ";
    status += FormatHex(WholeScenePlan.PlannedTransformMask, 2);
    status += "/";
    status += FormatHex(WholeSceneExecutionTrace.ObservedTransformMask, 2);
    status += "/";
    status += FormatHex(
        WholeSceneOutputUnobservedTransformMask(WholeScenePlan,
                                                WholeSceneExecutionTrace),
        2);
    status += "/";
    status += FormatHex(WholeSceneExecutionTrace.TransformDisagreementMask, 2);
    status += "/";
    status += FormatHex(
        WholeSceneExecutionTrace.UnexpectedObservedTransformMask,
        2);
    if (PreparedPresentation.Path == WholeSceneRenderPath::SourceACaptureReplacement ||
        PreparedPresentation.Path == WholeSceneRenderPath::CaptureEpochOverlay)
    {
        status += "; background epoch ";
        status += std::to_string(WholeSceneTrace.SourceABackgroundEpochSerial);
    }
    status += "\n  hybrid fragmentation fallback: ";
    status += yesNo(WholeSceneTrace.HybridFragmentationFallback);
    status += "\n  current fragmentation fallback: ";
    status += yesNo(WholeSceneTrace.CurrentFragmentationFallback);
    status += "\n  current-frame partial composites: ";
    status += std::to_string(WholeSceneCurrentFramePartialComposites);
    status += "\n  previous-frame partial composites: ";
    status += std::to_string(WholeScenePreviousFramePartialComposites);
    status += "\n  native chunk accumulation passes: ";
    status += std::to_string(WholeSceneTrace.NativeChunkAccumulationPasses);
    status += "\n  full-frame finalizer passes: ";
    status += std::to_string(WholeSceneTrace.FullFrameFinalizerPasses);
    status += "\n  native product valid rows: ";
    status += std::to_string(WholeSceneTrace.NativeProductValidRows);
    status += "/192";
    status += "\n  native products complete: ";
    status += yesNo(WholeSceneTrace.NativeProductsFrameComplete);
    status += "\n  native product row identity valid/rows/frame: ";
    status += yesNo(WholeSceneTrace.NativeProductRowIdentityValid);
    status += "/";
    status += std::to_string(WholeSceneTrace.NativeProductIdentityRows);
    status += "/";
    status += FormatHex(WholeSceneTrace.NativeProductFrameIdentity, 16);
    status += "\n  native product epoch valid: ";
    status += yesNo(WholeSceneTrace.NativeProductEpochValid);
    status += "\n  finalizer-capable path seen: ";
    status += yesNo(WholeSceneTrace.NativeProductFinalizerPathSeen);
    status += "\n  hybrid fragmentation guard frames: ";
    status += std::to_string(WholeSceneHybridFragmentationGuardFrames);
    status += "\n  current fragmentation guard frames: ";
    status += std::to_string(WholeSceneCurrentFragmentationGuardFrames);
    status += "\n  capture-backed handoff guard frames: ";
    status += std::to_string(WholeSceneCaptureBackedHandoffGuardFrames);
    const int handoffSlot = std::min<int>(CaptureBackedHandoff.CurrentSlot, kCaptureBackedHandoffRouteSlots - 1);
    const auto& handoffLatch = CaptureBackedRoute[handoffSlot].HandoffLatchedKey;
    status += "\n  capture-backed handoff snapshot valid: ";
    status += yesNo(CaptureBackedRoute[handoffSlot].Handoff3DValid);
    status += "; route slot ";
    status += std::to_string(handoffSlot);
    status += "; route has captured phase ";
    status += yesNo(CaptureBackedRoute[handoffSlot].HasCapturedPhase);
    status += "; updated this frame ";
    status += yesNo(CaptureBackedHandoff.BackgroundUpdated);
    status += "; reuse reason ";
    status += std::to_string(static_cast<int>(CaptureBackedHandoff.ReuseDecision));
    status += "\n  capture-backed handoff current phase/key: phase ";
    status += std::to_string(static_cast<int>(CaptureBackedHandoff.CurrentKey.Phase));
    status += " bgmode ";
    status += std::to_string(CaptureBackedHandoff.CurrentKey.BGMode);
    status += " layers ";
    status += LayerEnableSummary(CaptureBackedHandoff.CurrentKey.LayerEnable);
    status += " bitmap mask ";
    status += FormatHex(CaptureBackedHandoff.CurrentKey.VisibleBitmapMask, 1);
    status += " final bottom ";
    status += yesNo(CaptureBackedHandoff.CurrentKey.EngineFinalBottom);
    status += "\n  capture-backed handoff latched phase/key: phase ";
    status += std::to_string(static_cast<int>(handoffLatch.Phase));
    status += " bgmode ";
    status += std::to_string(handoffLatch.BGMode);
    status += " layers ";
    status += LayerEnableSummary(handoffLatch.LayerEnable);
    status += " bitmap mask ";
    status += FormatHex(handoffLatch.VisibleBitmapMask, 1);
    status += " final bottom ";
    status += yesNo(handoffLatch.EngineFinalBottom);
    status += "\n  output size: ";
    status += std::to_string(ScreenW);
    status += "x";
    status += std::to_string(ScreenH);
    status += " (scale ";
    status += std::to_string(ScaleFactor);
    status += "x)";
    status += "\n  render submit time: ";
    status += std::to_string(WholeSceneTrace.RenderTimeUS);
    status += " us";
    status += "\n  render-3D-native setting: ";
    status += yesNo(WholeSceneScaleFinalUpscaleRender3DNative);
    status += "\n  high-res 3D path expected: ";
    status += yesNo(WholeSceneTrace.HighRes3D);
    status += "\n  linear native-stage 3D sample: ";
    status += yesNo(WholeSceneTrace.Linear3D);
    status += "\n  ResolveDirect3DToNative called: ";
    status += yesNo(WholeSceneTrace.Resolve3D);
    status += "\n  strict affine debug product class: ";
    status += std::to_string(
        static_cast<u32>(WholeSceneTrace.StrictAffineDebugClass));
    status += "\n  strict affine source enhancement decision: ";
    status += std::to_string(static_cast<u32>(
        WholeSceneTrace.StrictAffineSourceEnhancement));
    status += "\n  experimental premultiplied NNEDI3 RGB requested: ";
    status += yesNo(NNEDI3PremultipliedRGB);
    status += " (requires NNEDI3 source reconstruction and explicit NNEDI3 alpha)";
    status += "\n  strict affine enhanced OBJ active slots: ";
    status += std::to_string(WholeSceneTrace.StrictAffineEnhancedOBJActiveSlots);
    status += "\n  strict affine enhanced OBJ cache hits/misses: ";
    status += std::to_string(WholeSceneTrace.StrictAffineEnhancedOBJCacheHits);
    status += "/";
    status += std::to_string(WholeSceneTrace.StrictAffineEnhancedOBJCacheMisses);
    status += "\n  strict affine enhanced OBJ scaler dispatches/fallbacks: ";
    status += std::to_string(WholeSceneTrace.StrictAffineEnhancedOBJNeuralDispatches);
    status += "/";
    status += std::to_string(WholeSceneTrace.StrictAffineEnhancedOBJFallbacks);
    status += "\n  strict affine ordinary OBJ native stack: ";
    status += yesNo(WholeSceneTrace.StrictAffineOrdinaryOBJNativeStack);
    status += "\n  strict affine resolved OBJ requested/ordinary-ready/reused/merged: ";
    status += yesNo(WholeSceneTrace.StrictAffineResolvedOBJRequested);
    status += "/";
    status += yesNo(
        WholeSceneTrace.StrictAffineResolvedOBJOrdinaryProductReady);
    status += "/";
    status += yesNo(
        WholeSceneTrace.StrictAffineResolvedOBJOrdinaryProductReused);
    status += "/";
    status += yesNo(WholeSceneTrace.StrictAffineResolvedOBJMergeExecuted);
    status += "; rejection ";
    status += FormatHex(
        WholeSceneTrace.StrictAffineResolvedOBJRejectionMask, 2);
    status += "\n  strict affine OBJ operand plan requested/policy-ready/execution-ready/executed: ";
    status += yesNo(WholeSceneTrace.StrictAffineOBJOperandPlanRequested);
    status += "/";
    status += yesNo(WholeSceneRecipePreparation.OrderedPresentation.Bound);
    status += "/";
    status += yesNo(WholeSceneExecutionTrace.
        StrictAffineProductAssessment.OrderedOperandsReady);
    status += "/";
    status += yesNo(WholeSceneExecutionTrace.
        StrictAffinePresentationExecutionKind ==
            WholeSceneStrictAffinePresentationKind::OrderedOperands);
    status += "; no-affine extension/isolation ";
    status += yesNo(
        WholeSceneTrace.StrictAffineOBJOperandPlanNoAffineExtension);
    status += "/";
    status += yesNo(
        WholeSceneTrace.StrictAffineOBJOperandPlanSpecialIsolationReady);
    status += "; native-stack base ";
    status += "no";
    status += "; clean BG/3D base ";
    status += yesNo(WholeSceneTrace.StrictAffineOBJOperandPlanCleanBG3DBase);
    status += "; rejection/operands/products/hash ";
    status += FormatHex(WholeSceneTrace.StrictAffineOBJOperandPlanRejectionMask, 2);
    status += "/";
    status += std::to_string(WholeSceneTrace.StrictAffineOBJOperandPlanOperandCount);
    status += "/";
    status += std::to_string(
        WholeSceneTrace.StrictAffineOBJOperandPlanPresentationProductCount);
    status += "/";
    status += std::to_string(WholeSceneTrace.StrictAffineOBJOperandPlanHash);
    status += "\n  strict affine operand-excluded overlay requested/ready/executed: ";
    status += yesNo(WholeSceneTrace.StrictAffineOperandExcludedOverlayRequested);
    status += "/";
    status += yesNo(WholeSceneExecutionTrace.
        StrictAffineProductAssessment.OperandExcludedOverlayReady);
    status += "/";
    status += yesNo(WholeSceneExecutionTrace.
        OperandExcludedOverlayRecipeExecutionObserved);
    status += "; rejection/OAM hash ";
    status += FormatHex(
        WholeSceneTrace.StrictAffineOperandExcludedOverlayRejectionMask, 3);
    status += "/";
    status += std::to_string(
        WholeSceneTrace.StrictAffineOperandExcludedOverlayOAMHash);
    status += "\n  strict affine enhanced BG active layers: ";
    status += std::to_string(WholeSceneTrace.StrictAffineEnhancedBGActiveLayers);
    status += "\n  strict affine enhanced BG cache hits/misses: ";
    status += std::to_string(WholeSceneTrace.StrictAffineEnhancedBGCacheHits);
    status += "/";
    status += std::to_string(WholeSceneTrace.StrictAffineEnhancedBGCacheMisses);
    status += "\n  strict affine enhanced BG scaler dispatches/fallbacks: ";
    status += std::to_string(WholeSceneTrace.StrictAffineEnhancedBGNeuralDispatches);
    status += "/";
    status += std::to_string(WholeSceneTrace.StrictAffineEnhancedBGFallbacks);
    status += "\n  strict affine underlay candidate/proven BG mask: ";
    status += FormatHex(WholeSceneTrace.StrictAffineUnderlayCandidateBGMask, 1);
    status += "/";
    status += FormatHex(WholeSceneTrace.StrictAffineConstantBackdropProofBGMask, 1);
    status += "\n  strict affine constant-backdrop composited BG mask: ";
    status += FormatHex(
        WholeSceneTrace.StrictAffineConstantBackdropCompositeBGMask, 1);
    status += "\n  strict affine BG2/BG3 underlay rejection mask: ";
    status += FormatHex(WholeSceneTrace.StrictAffineBG2UnderlayRejectReasons, 2);
    status += "/";
    status += FormatHex(WholeSceneTrace.StrictAffineBG3UnderlayRejectReasons, 2);
    status += " (";
    status += StrictAffineUnderlayProofSummary(
        (WholeSceneTrace.StrictAffineUnderlayCandidateBGMask & (1u << 2)) != 0,
        WholeSceneTrace.StrictAffineBG2UnderlayRejectReasons);
    status += "/";
    status += StrictAffineUnderlayProofSummary(
        (WholeSceneTrace.StrictAffineUnderlayCandidateBGMask & (1u << 3)) != 0,
        WholeSceneTrace.StrictAffineBG3UnderlayRejectReasons);
    status += ")";
    status += "\n  strict affine BG2/BG3 observed backdrop color: ";
    status += FormatHex(WholeSceneTrace.StrictAffineBG2UnderlayBackdropColor, 4);
    status += "/";
    status += FormatHex(WholeSceneTrace.StrictAffineBG3UnderlayBackdropColor, 4);
    status += "\n  strict affine deferred text-BG AA requested/executed: ";
    status += yesNo(false);
    status += "/";
    status += yesNo(false);
    status += "\n  strict affine deferred ordinary-OBJ candidate requested/product/evaluated: ";
    status += yesNo(
        WholeSceneTrace.StrictAffineDeferredOrdinaryOBJCandidateRequested);
    status += "/";
    status += yesNo(
        WholeSceneTrace.StrictAffineDeferredOrdinaryOBJCandidateProductReady);
    status += "/";
    status += yesNo(
        WholeSceneTrace.StrictAffineDeferredOrdinaryOBJCandidateEvaluated);
    status += "\n  strict affine candidate valid: ";
    status += yesNo(WholeSceneTrace.StrictAffineCandidateValid);
    status += "\n  strict affine native reference valid: ";
    status += yesNo(WholeSceneTrace.StrictAffineNativeReferenceValid);
    status += "\n  poison high-res Direct3D source: ";
    status += yesNo(WholeSceneDebugPoison.Source3D);
    status += "\n  poison native 3D resolve: ";
    status += yesNo(WholeSceneDebugPoison.Native3DResolve);
    status += "\n  force native 3D resolve alpha: ";
    status += yesNo(WholeSceneDebugPoison.Native3DResolveAlpha);
    status += "\n  representative native-stage 3D semantics: ";
    status += yesNo(WholeSceneScaleFinalUpscale3DRepresentativeSemantics);
    status += "\n  split native-stage 3D coverage/material alpha: ";
    status += yesNo(WholeSceneScaleFinalUpscale3DSplitSemantics);
    status += "\n  sharpen split 3D coverage: ";
    status += yesNo(WholeSceneScaleFinalUpscale3DSharpenSplitCoverage);
    status += "\n  Parent.OutputTex3D id: ";
    status += std::to_string(WholeSceneTrace.OutputTex3D);
    status += "\n  native-stage Direct3D tex id: ";
    status += std::to_string(static_cast<int>(PreparedPresentation.NativeStage3D));
    status += "\n  NativeExactFinal valid: ";
    status += yesNo(PreparedPresentation.NativeExactFinalValid);
    status += "\n  Physical final native input valid: ";
    status += yesNo(PreparedPresentation.PhysicalFinalNativeInputValid);
    status += "\n  Native3DResolve valid: ";
    status += yesNo(PreparedPresentation.Native3DResolveValid);
    status += "\n  Native3DSemantics valid: ";
    status += yesNo(PreparedPresentation.Native3DSemanticsValid);
    status += "\n  OverlayTrueNativeFinal valid: ";
    status += yesNo(WholeSceneTrace.OverlayTrueFinalValid);
    status += "\n  overlay endpoint final path: ";
    status += WholeSceneOverlayEndpointFinalModeName(WholeSceneTrace.OverlayEndpointFinalMode);
}

void GLRenderer2D::CaptureAffineOBJDebugEvidence(
    WholeScene2DAffineOBJDebugEvidence& evidence) const
{
    evidence = {};
    auto& summary = evidence.Summary;
    summary.SourceGeneration = SpriteSourceGeneration;

    auto hashValue = [](u64& hash, u64 value)
    {
        constexpr u64 kFNVPrime = 1099511628211ull;
        for (int byte = 0; byte < 8; byte++)
        {
            hash ^= (value >> (byte * 8)) & 0xFFu;
            hash *= kFNVPrime;
        }
    };
    u64 sourceHash = 1469598103934665603ull;
    u64 transformHash = 1469598103934665603ull;
    int rotscaleUseCount[32] {};

    for (int spriteIndex = 0; spriteIndex < NumSprites; spriteIndex++)
    {
        const auto& sprite = SpriteConfig.uOAM[spriteIndex];
        if (sprite.Rotscale >= 32)
            continue;

        WholeScene2DAffineOBJDebugRecord record;
        record.RenderedIndex = spriteIndex;
        record.OAMIndex = SpriteOAMIndex[spriteIndex];
        if (record.OAMIndex >= 0 && record.OAMIndex < 128)
        {
            record.Attr0 = OAM[record.OAMIndex * 4 + 0];
            record.Attr1 = OAM[record.OAMIndex * 4 + 1];
            record.Attr2 = OAM[record.OAMIndex * 4 + 2];
        }
        record.PositionX = sprite.Position[0];
        record.PositionY = sprite.Position[1];
        record.Width = sprite.Size[0];
        record.Height = sprite.Size[1];
        record.BoundWidth = sprite.BoundSize[0];
        record.BoundHeight = sprite.BoundSize[1];
        record.RotscaleIndex = static_cast<int>(sprite.Rotscale);
        for (int component = 0; component < 4; component++)
            record.Rotscale[component] = SpriteConfig.uRotscale[sprite.Rotscale][component];
        record.OBJMode = sprite.OBJMode;
        record.SourceType = sprite.Type;
        record.PaletteOffset = sprite.PalOffset;
        record.TileOffset = sprite.TileOffset;
        record.TileStride = sprite.TileStride;
        record.Priority = sprite.BGPrio;
        record.Mosaic = sprite.Mosaic != 0;
        record.DoubleSize = record.BoundWidth != record.Width ||
                            record.BoundHeight != record.Height;
        record.IdentityTransform =
            record.Rotscale[0] == 256 && record.Rotscale[1] == 0 &&
            record.Rotscale[2] == 0 && record.Rotscale[3] == 256;
        record.SourceGeneration = SpriteSourceGeneration;
        record.EnhancedSourceCacheValid = IsEnhancedOBJSourceValid(
            spriteIndex, BuildEnhancedOBJSourceKey(spriteIndex));
        if (record.EnhancedSourceCacheValid)
        {
            const auto& key = EnhancedOBJSourceKeys[spriteIndex];
            record.EnhancedAlgorithm = key.Algorithm;
            record.EnhancedSourceScale = key.SourceScale;
        }

        evidence.Records.push_back(record);
        rotscaleUseCount[record.RotscaleIndex]++;
        summary.Count++;
        summary.TransformedCount += !record.IdentityTransform;
        summary.DoubleSizeCount += record.DoubleSize;
        summary.SemiTransparentCount +=
            record.OBJMode == 1 || record.OBJMode == 3;
        summary.BitmapCount += record.SourceType >= 2;
        summary.MosaicCount += record.Mosaic;
        summary.OBJModeMask |= 1u << std::min<u32>(record.OBJMode, 31u);
        summary.SourceTypeMask |= 1u << std::min<u32>(record.SourceType, 31u);
        summary.PriorityMask |= 1u << std::min<u32>(record.Priority, 31u);

        const int maxX = record.PositionX + record.BoundWidth;
        const int maxY = record.PositionY + record.BoundHeight;
        if (summary.Count == 1)
        {
            summary.MinX = record.PositionX;
            summary.MinY = record.PositionY;
            summary.MaxX = maxX;
            summary.MaxY = maxY;
        }
        else
        {
            summary.MinX = std::min(summary.MinX, record.PositionX);
            summary.MinY = std::min(summary.MinY, record.PositionY);
            summary.MaxX = std::max(summary.MaxX, maxX);
            summary.MaxY = std::max(summary.MaxY, maxY);
        }

        hashValue(sourceHash, static_cast<u32>(record.OAMIndex));
        hashValue(sourceHash, static_cast<u32>(record.Width));
        hashValue(sourceHash, static_cast<u32>(record.Height));
        hashValue(sourceHash, record.OBJMode);
        hashValue(sourceHash, record.SourceType);
        hashValue(sourceHash, record.PaletteOffset);
        hashValue(sourceHash, record.TileOffset);
        hashValue(sourceHash, record.TileStride);
        hashValue(sourceHash, record.Priority);
        hashValue(sourceHash, record.Mosaic);

        hashValue(transformHash, static_cast<u32>(record.OAMIndex));
        hashValue(transformHash, static_cast<u32>(record.PositionX));
        hashValue(transformHash, static_cast<u32>(record.PositionY));
        hashValue(transformHash, static_cast<u32>(record.BoundWidth));
        hashValue(transformHash, static_cast<u32>(record.BoundHeight));
        hashValue(transformHash, static_cast<u32>(record.RotscaleIndex));
        for (s32 component : record.Rotscale)
            hashValue(transformHash, static_cast<u32>(component));
    }

    for (int count : rotscaleUseCount)
    {
        if (count > 0)
            summary.DistinctRotscaleCount++;
        if (count > 1)
            summary.SharedRotscaleSpriteCount += count;
    }

    for (size_t firstIndex = 0; firstIndex < evidence.Records.size(); firstIndex++)
    {
        const auto& first = evidence.Records[firstIndex];
        const int firstMaxX = first.PositionX + first.BoundWidth;
        const int firstMaxY = first.PositionY + first.BoundHeight;
        for (size_t secondIndex = firstIndex + 1;
             secondIndex < evidence.Records.size();
             secondIndex++)
        {
            const auto& second = evidence.Records[secondIndex];
            const int secondMaxX = second.PositionX + second.BoundWidth;
            const int secondMaxY = second.PositionY + second.BoundHeight;
            const int overlapX = std::min(firstMaxX, secondMaxX) -
                                 std::max(first.PositionX, second.PositionX);
            const int overlapY = std::min(firstMaxY, secondMaxY) -
                                 std::max(first.PositionY, second.PositionY);
            const bool overlapping = overlapX > 0 && overlapY > 0;
            const bool touching = !overlapping && overlapX >= 0 && overlapY >= 0;
            if (!overlapping && !touching)
                continue;

            const bool sameRotscale =
                first.RotscaleIndex == second.RotscaleIndex;
            const bool sameState =
                sameRotscale && first.OBJMode == second.OBJMode &&
                first.SourceType == second.SourceType &&
                first.PaletteOffset == second.PaletteOffset &&
                first.Priority == second.Priority &&
                first.Mosaic == second.Mosaic;

            summary.OverlappingPairs += overlapping;
            summary.TouchingPairs += touching;
            summary.SameRotscaleOverlappingPairs += overlapping && sameRotscale;
            summary.SameRotscaleTouchingPairs += touching && sameRotscale;
            summary.SameStateOverlappingPairs += overlapping && sameState;
            summary.SameStateTouchingPairs += touching && sameState;
        }
    }

    u64 groupSourceHash = 1469598103934665603ull;
    u64 canonicalGroupLayoutHash = 1469598103934665603ull;
    for (int rotscaleIndex = 0; rotscaleIndex < 32; rotscaleIndex++)
    {
        size_t anchorRecordIndex = evidence.Records.size();
        int memberCount = 0;
        for (size_t recordIndex = 0;
             recordIndex < evidence.Records.size();
             recordIndex++)
        {
            if (evidence.Records[recordIndex].RotscaleIndex != rotscaleIndex)
                continue;
            if (anchorRecordIndex == evidence.Records.size())
                anchorRecordIndex = recordIndex;
            memberCount++;
        }
        if (memberCount == 0)
            continue;

        auto& anchor = evidence.Records[anchorRecordIndex];
        WholeScene2DAffineOBJGroupDebugRecord group;
        group.RotscaleIndex = rotscaleIndex;
        group.AnchorRenderedIndex = anchor.RenderedIndex;
        group.AnchorOAMIndex = anchor.OAMIndex;
        group.MemberCount = memberCount;
        for (int component = 0; component < 4; component++)
            group.Rotscale[component] = anchor.Rotscale[component];
        group.AllNormalMode = true;
        group.AllSupportedSource = true;
        group.NoMosaic = true;
        group.SameMode = true;
        group.SameSourceType = true;
        group.SamePriority = true;
        group.AllEnhancedCachesValid = true;

        const s64 anchorCenterX2 =
            static_cast<s64>(anchor.PositionX) * 2 + anchor.BoundWidth;
        const s64 anchorCenterY2 =
            static_cast<s64>(anchor.PositionY) * 2 + anchor.BoundHeight;
        u64 memberSourceHash = 1469598103934665603ull;
        u64 memberLayoutHash = 1469598103934665603ull;
        int memberIndex = 0;
        for (auto& member : evidence.Records)
        {
            if (member.RotscaleIndex != rotscaleIndex)
                continue;

            member.CandidateGroupMemberIndex = memberIndex++;
            member.CandidateGroupMemberCount = memberCount;
            member.CandidateGroupAnchorOAMIndex = anchor.OAMIndex;
            const s64 centerX2 =
                static_cast<s64>(member.PositionX) * 2 + member.BoundWidth;
            const s64 centerY2 =
                static_cast<s64>(member.PositionY) * 2 + member.BoundHeight;
            const s64 deltaX2 = centerX2 - anchorCenterX2;
            const s64 deltaY2 = centerY2 - anchorCenterY2;
            // The sprite shader evaluates source = screen * OAM-matrix / 256.
            // Centers may be half-integral, hence the exact /512 numerator.
            member.CandidateGroupSourceOffsetX512 =
                deltaX2 * group.Rotscale[0] +
                deltaY2 * group.Rotscale[1];
            member.CandidateGroupSourceOffsetY512 =
                deltaX2 * group.Rotscale[2] +
                deltaY2 * group.Rotscale[3];

            if (member.OAMIndex >= 0 && member.OAMIndex < 128)
            {
                group.MemberOAMMask[member.OAMIndex >> 6] |=
                    1ull << (member.OAMIndex & 63);
            }
            const int memberMaxX = member.PositionX + member.BoundWidth;
            const int memberMaxY = member.PositionY + member.BoundHeight;
            if (member.CandidateGroupMemberIndex == 0)
            {
                group.MinX = member.PositionX;
                group.MinY = member.PositionY;
                group.MaxX = memberMaxX;
                group.MaxY = memberMaxY;
            }
            else
            {
                group.MinX = std::min(group.MinX, member.PositionX);
                group.MinY = std::min(group.MinY, member.PositionY);
                group.MaxX = std::max(group.MaxX, memberMaxX);
                group.MaxY = std::max(group.MaxY, memberMaxY);
            }

            group.AllNormalMode &= member.OBJMode == 0;
            group.AllSupportedSource &= member.SourceType < 3;
            group.NoMosaic &= !member.Mosaic;
            group.SameMode &= member.OBJMode == anchor.OBJMode;
            group.SameSourceType &= member.SourceType == anchor.SourceType;
            group.SamePriority &= member.Priority == anchor.Priority;
            group.AllEnhancedCachesValid &= member.EnhancedSourceCacheValid;

            hashValue(memberSourceHash, static_cast<u32>(member.OAMIndex));
            hashValue(memberSourceHash, member.SourceGeneration);
            hashValue(memberSourceHash, static_cast<u32>(member.Width));
            hashValue(memberSourceHash, static_cast<u32>(member.Height));
            hashValue(memberSourceHash, member.OBJMode);
            hashValue(memberSourceHash, member.SourceType);
            hashValue(memberSourceHash, member.PaletteOffset);
            hashValue(memberSourceHash, member.TileOffset);
            hashValue(memberSourceHash, member.TileStride);
            hashValue(memberSourceHash, member.Priority);
            hashValue(memberSourceHash, member.Mosaic);
            hashValue(memberSourceHash, member.EnhancedAlgorithm);
            hashValue(memberSourceHash, member.EnhancedSourceScale);

            hashValue(memberLayoutHash, static_cast<u32>(member.OAMIndex));
            hashValue(memberLayoutHash,
                      static_cast<u64>(member.CandidateGroupSourceOffsetX512));
            hashValue(memberLayoutHash,
                      static_cast<u64>(member.CandidateGroupSourceOffsetY512));
            hashValue(memberLayoutHash, static_cast<u32>(member.Width));
            hashValue(memberLayoutHash, static_cast<u32>(member.Height));
        }

        for (size_t firstIndex = 0;
             firstIndex < evidence.Records.size();
             firstIndex++)
        {
            const auto& first = evidence.Records[firstIndex];
            if (first.RotscaleIndex != rotscaleIndex)
                continue;
            const int firstMaxX = first.PositionX + first.BoundWidth;
            const int firstMaxY = first.PositionY + first.BoundHeight;
            for (size_t secondIndex = firstIndex + 1;
                 secondIndex < evidence.Records.size();
                 secondIndex++)
            {
                const auto& second = evidence.Records[secondIndex];
                if (second.RotscaleIndex != rotscaleIndex)
                    continue;
                const int secondMaxX = second.PositionX + second.BoundWidth;
                const int secondMaxY = second.PositionY + second.BoundHeight;
                const int overlapX = std::min(firstMaxX, secondMaxX) -
                                     std::max(first.PositionX, second.PositionX);
                const int overlapY = std::min(firstMaxY, secondMaxY) -
                                     std::max(first.PositionY, second.PositionY);
                const bool overlapping = overlapX > 0 && overlapY > 0;
                const bool touching =
                    !overlapping && overlapX >= 0 && overlapY >= 0;
                group.OverlappingPairs += overlapping;
                group.TouchingPairs += touching;
            }
        }

        if (!group.AllSupportedSource)
            group.RejectionMask |= AffineOBJGroupRejectUnsupportedSource;
        if (!group.AllNormalMode)
            group.RejectionMask |= AffineOBJGroupRejectNonNormalMode;
        if (!group.NoMosaic)
            group.RejectionMask |= AffineOBJGroupRejectMosaic;
        if (!group.SameMode)
            group.RejectionMask |= AffineOBJGroupRejectMixedMode;
        if (!group.SameSourceType)
            group.RejectionMask |= AffineOBJGroupRejectMixedSourceType;
        if (!group.SamePriority)
            group.RejectionMask |= AffineOBJGroupRejectMixedPriority;
        if (memberCount > 1 && group.TouchingPairs == 0 &&
            group.OverlappingPairs == 0)
        {
            group.RejectionMask |= AffineOBJGroupRejectNoBoundContact;
        }

        group.SourceHash = memberSourceHash ? memberSourceHash : 1;
        group.CanonicalLayoutHash = memberLayoutHash ? memberLayoutHash : 1;
        group.SingletonCacheControlReady =
            memberCount == 1 && group.RejectionMask == AffineOBJGroupRejectNone &&
            group.AllEnhancedCachesValid;
        group.StructuralMultiSpriteCandidate =
            memberCount > 1 && group.RejectionMask == AffineOBJGroupRejectNone;
        group.RequiresTemporalLayoutProof =
            group.StructuralMultiSpriteCandidate;

        summary.SingletonGroupCount += memberCount == 1;
        summary.SharedGroupCount += memberCount > 1;
        summary.SingletonCacheControlReadyCount +=
            group.SingletonCacheControlReady;
        summary.StructuralMultiSpriteCandidateGroupCount +=
            group.StructuralMultiSpriteCandidate;
        summary.RejectedSharedGroupCount +=
            memberCount > 1 && !group.StructuralMultiSpriteCandidate;

        hashValue(groupSourceHash, static_cast<u32>(group.RotscaleIndex));
        hashValue(groupSourceHash, group.SourceHash);
        hashValue(canonicalGroupLayoutHash,
                  static_cast<u32>(group.RotscaleIndex));
        hashValue(canonicalGroupLayoutHash, group.CanonicalLayoutHash);
        evidence.Groups.push_back(group);
    }

    if (summary.Count > 0)
    {
        summary.SourceHash = sourceHash ? sourceHash : 1;
        summary.TransformHash = transformHash ? transformHash : 1;
        summary.GroupSourceHash = groupSourceHash ? groupSourceHash : 1;
        summary.CanonicalGroupLayoutHash =
            canonicalGroupLayoutHash ? canonicalGroupLayoutHash : 1;
    }

    // Describe the compositor-input boundary separately from the affine
    // source-group evidence above. A genuinely transformed role remains on
    // the affine side through a brief exact-identity crossing, while an
    // authored rotscale entry which has never moved may remain in its
    // assembled ordinary band. Classification alone grants no authority; a
    // separate bounded consumer policy must prove a supported recipe.
    std::vector<WholeSceneOBJBandInput> bandInputs;
    bandInputs.reserve(NumSprites);
    for (int spriteIndex = 0; spriteIndex < NumSprites; spriteIndex++)
    {
        const auto& sprite = SpriteConfig.uOAM[spriteIndex];
        WholeSceneOBJBandInput input;
        input.RenderedIndex = spriteIndex;
        input.OAMIndex = SpriteOAMIndex[spriteIndex];
        input.Priority = sprite.BGPrio;
        input.OBJMode = sprite.OBJMode;
        input.SourceType = sprite.Type;
        input.Mosaic = sprite.Mosaic != 0;
        input.PositionX = sprite.Position[0];
        input.PositionY = sprite.Position[1];
        input.BoundWidth = sprite.BoundSize[0];
        input.BoundHeight = sprite.BoundSize[1];
        input.IsAffine = IsSemanticAffineOBJRole(spriteIndex);
        if (input.IsAffine)
        {
            input.AffineGroupKey = static_cast<int>(sprite.Rotscale);
            const auto group = std::find_if(
                evidence.Groups.begin(), evidence.Groups.end(),
                [&input](const WholeScene2DAffineOBJGroupDebugRecord& candidate)
                {
                    return candidate.RotscaleIndex == input.AffineGroupKey;
                });
            input.AffineGroupReady =
                group != evidence.Groups.end() &&
                group->MemberCount == 1 &&
                group->RejectionMask == AffineOBJGroupRejectNone;
        }
        bandInputs.push_back(input);
    }
    WholeSceneOBJBandContext bandContext;
    for (int layer = 0; layer < 4; layer++)
    {
        if ((LayerEnable & (1u << layer)) == 0)
            continue;
        const u32 type = LayerConfig.uBGConfig[layer].Type;
        if (type == 2 || type == 3)
            bandContext.AffineBGMask |= 1u << layer;
        bandContext.BGPriority[layer] = BGCnt[layer] & 0x3u;
    }
    bandContext.OBJWindowEnabled = HasActiveOBJWindowParticipant();
    evidence.OrdinaryBands = ClassifyWholeSceneOBJBands(
        bandInputs, WholeSceneOBJBandLimit, bandContext);
}

void GLRenderer2D::AppendWholeSceneTimingCSVHeader(std::string& header, const char* prefix) const
{
    auto add = [&header, prefix](const auto& name)
    {
        if (!header.empty())
            header += ",";
        header += prefix;
        header += "_";
        header += name;
    };
    auto addStateDebugTraceHeader = [&add](const char* tag)
    {
        add(std::string(tag) + "_state_dirty_events");
        add(std::string(tag) + "_state_dirty_reason_mask");
        add(std::string(tag) + "_state_dirty_dispcnt_diff");
        add(std::string(tag) + "_state_dirty_layer_enable_diff");
        add(std::string(tag) + "_state_dirty_bg0cnt_diff");
        add(std::string(tag) + "_state_dirty_bg1cnt_diff");
        add(std::string(tag) + "_state_dirty_bg2cnt_diff");
        add(std::string(tag) + "_state_dirty_bg3cnt_diff");
        add(std::string(tag) + "_state_dirty_misc_diff_mask");
        add(std::string(tag) + "_full_frame_unsafe");
        add(std::string(tag) + "_full_frame_unsafe_events");
        add(std::string(tag) + "_full_frame_unsafe_reason_mask");
        add(std::string(tag) + "_full_frame_unsafe_first_line");
        add(std::string(tag) + "_full_frame_unsafe_last_line");
        add(std::string(tag) + "_full_frame_unsafe_layer_mask");
        add(std::string(tag) + "_full_frame_unsafe_dispcnt_diff");
        add(std::string(tag) + "_full_frame_unsafe_layer_enable_diff");
        add(std::string(tag) + "_full_frame_unsafe_bg0cnt_diff");
        add(std::string(tag) + "_full_frame_unsafe_bg1cnt_diff");
        add(std::string(tag) + "_full_frame_unsafe_bg2cnt_diff");
        add(std::string(tag) + "_full_frame_unsafe_bg3cnt_diff");
        add(std::string(tag) + "_full_frame_unsafe_misc_diff_mask");
    };

    AppendWholeSceneOutputPlanCSVHeader(header, prefix);
    add("affine_obj_count");
    add("affine_obj_transformed_count");
    add("affine_obj_double_size_count");
    add("affine_obj_semitransparent_count");
    add("affine_obj_bitmap_count");
    add("affine_obj_mosaic_count");
    add("affine_obj_distinct_rotscale_count");
    add("affine_obj_shared_rotscale_sprite_count");
    add("affine_obj_singleton_group_count");
    add("affine_obj_shared_group_count");
    add("affine_obj_singleton_cache_control_ready_count");
    add("affine_obj_structural_multisprite_candidate_group_count");
    add("strict_affine_connected_obj_source_slots");
    add("affine_obj_rejected_shared_group_count");
    add("affine_obj_touching_pairs");
    add("affine_obj_overlapping_pairs");
    add("affine_obj_same_rotscale_touching_pairs");
    add("affine_obj_same_rotscale_overlapping_pairs");
    add("affine_obj_same_state_touching_pairs");
    add("affine_obj_same_state_overlapping_pairs");
    add("affine_obj_min_x");
    add("affine_obj_min_y");
    add("affine_obj_max_x");
    add("affine_obj_max_y");
    add("affine_obj_mode_mask");
    add("affine_obj_source_type_mask");
    add("affine_obj_priority_mask");
    add("affine_obj_source_generation");
    add("affine_obj_source_hash");
    add("affine_obj_transform_hash");
    add("affine_obj_group_source_hash");
    add("affine_obj_canonical_group_layout_hash");
    add("eligibility");
    add("path");
    add("current_path_reason");
    add("mode");
    add("frag_policy");
    add("hybrid_frag_guard");
    add("hybrid_frag_fallback");
    add("hybrid_frag_guard_frames");
    add("current_frag_guard");
    add("current_frag_fallback");
    add("current_frag_guard_frames");
    add("route_guard_active");
    add("route_guard_frames");
    add("route_slot");
    add("route_has_captured_phase");
    add("route_handoff_snapshot_valid");
    add("route_handoff_snapshot_updated");
    add("route_current_source_phase");
    add("route_latched_source_phase");
    add("route_reuse_reason");
    add("route_current_screen_swap");
    add("route_latched_screen_swap");
    add("route_current_final_bottom");
    add("route_latched_final_bottom");
    add("route_current_bg_mode");
    add("route_latched_bg_mode");
    add("route_current_layer_enable");
    add("route_latched_layer_enable");
    add("route_current_bitmap_mask");
    add("route_latched_bitmap_mask");
    add("route_current_bg_upload_rows");
    add("route_latched_frame_age");
    add("frame_partial_count");
    add("prev_frame_partial_count");
    add("native_chunk_accum_passes");
    add("full_frame_finalizer_passes");
    add("native_product_valid_rows");
    add("native_products_complete");
    add("native_product_row_identity_valid");
    add("native_product_row_identity_invalid_reason");
    add("native_product_identity_rows");
    add("native_product_frame_identity");
    add("native_product_epoch_valid");
    add("native_product_epoch_invalid_reason");
    add("native_product_frame_eligibility");
    add("native_product_last_eligibility");
    add("native_product_frame_path");
    add("native_product_last_path");
    add("native_product_finalizer_path_seen");
    add("source_a_request_background_epoch_serial");
    add("source_a_resolved_background_source");
    add("source_a_resolved_background_epoch_serial");
    add("source_a_route_product_ref_background_epoch_serial");
    add("source_a_route_product_ref_source_3d_serial");
    add("source_a_route_product_ref_source_3d_scene_hash");
    add("source_a_route_product_ref_capture_event_serial");
    add("source_a_route_product_ref_capture_presentation_hash");
    add("source_a_route_product_ref_current_presentation_hash");
    add("source_a_route_product_ref_stable_frames");
    add("source_a_route_product_ref_class");
    add("route_product_lookup_attempted");
    add("route_product_lookup_success");
    add("route_product_lookup_result_source");
    add("route_product_lookup_slot");
    add("route_product_lookup_event_serial");
    add("route_product_lookup_capture_bank");
    add("route_product_lookup_capture_presentation_hash");
    add("route_product_lookup_source_3d_serial");
    add("route_product_lookup_source_3d_scene_hash");
    add("route_product_lookup_event_product_valid");
    add("route_product_lookup_event_product_captured_serial");
    add("route_product_lookup_event_product_capture_bank");
    add("route_product_lookup_event_product_current_presentation_hash");
    add("route_product_lookup_event_product_source_3d_serial");
    add("route_product_lookup_event_product_source_3d_scene_hash");
    add("route_product_lookup_product_valid");
    add("route_product_lookup_product_captured_serial");
    add("route_product_lookup_product_capture_bank");
    add("route_product_lookup_product_current_presentation_hash");
    add("route_product_lookup_product_source_3d_serial");
    add("route_product_lookup_product_source_3d_scene_hash");
    add("route_event_publish_attempted");
    add("route_event_publish_success");
    add("route_event_publish_reject_reason");
    add("route_event_publish_slot");
    add("route_event_publish_pending_event_serial");
    add("route_event_publish_pending_capture_bank");
    add("route_event_publish_pending_presentation_hash");
    add("route_event_publish_pending_source_3d_serial");
    add("route_event_publish_pending_source_3d_scene_hash");
    add("route_event_publish_product_valid");
    add("route_event_publish_product_tex_valid");
    add("route_event_publish_event_product_tex_valid");
    add("route_event_publish_event_product_fb_valid");
    add("route_event_publish_product_background_epoch_serial");
    add("route_event_publish_product_source_3d_serial");
    add("route_event_publish_product_source_3d_scene_hash");
    add("route_event_publish_product_captured_event_serial");
    add("route_event_publish_product_capture_bank");
    add("route_event_publish_product_capture_presentation_hash");
    add("route_event_publish_product_current_presentation_hash");
    add("route_event_publish_product_class");
    add("capture_policy_authority");
    add("capture_policy_role");
    add("capture_policy_request_kind");
    add("capture_policy_product_kind");
    add("capture_policy_proof_kind");
    add("capture_policy_render_action");
    add("capture_repr_request_role");
    add("capture_repr_physical_screen");
    add("capture_repr_source_engine");
    add("capture_repr_product_class");
    add("capture_repr_selected_product_kind");
    add("capture_repr_selected_event_serial");
    add("capture_repr_content_proof_match");
    add("capture_repr_route_proof_match");
    add("capture_repr_effect_owner");
    add("capture_repr_effect_state");
    add("capture_repr_effect_compatible");
    add("capture_repr_product_use_accepted");
    add("capture_repr_product_row_scope_compatible");
    add("capture_repr_product_valid_y_start");
    add("capture_repr_product_valid_y_end");
    add("capture_repr_output_brightness_applied");
    add("capture_repr_output_effect_owner");
    add("capture_repr_output_effect_state");
    add("capture_repr_output_tex");
    add("capture_repr_would_represent_raw_product");
    add("capture_repr_fallback_class");
    add("source_a_request_capture_presentation_hash");
    add("source_a_request_current_presentation_hash");
    add("source_a_chosen_product_tex");
    add("source_a_chosen_product_capture_bank");
    add("source_a_chosen_product_background_epoch_serial");
    add("source_a_chosen_product_source_3d_serial");
    add("source_a_chosen_product_source_3d_scene_hash");
    add("source_a_chosen_product_capture_event_serial");
    add("source_a_chosen_product_capture_presentation_hash");
    add("source_a_chosen_product_current_presentation_hash");
    add("source_a_chosen_product_kind");
    add("source_a_chosen_product_render_action");
    add("source_a_chosen_product_class");
    add("source_a_full_product_candidate_capture_bank");
    add("source_a_full_product_candidate_tex");
    add("source_a_full_product_candidate_event_valid");
    add("source_a_full_product_candidate_event_serial");
    add("source_a_full_product_candidate_event_source_3d_serial");
    add("source_a_full_product_candidate_event_source_3d_scene_hash");
    add("source_a_full_product_candidate_event_source_presentation_hash");
    add("source_a_full_product_candidate_event_source_kind");
    add("source_a_full_product_candidate_event_product_mask");
    add("source_a_full_product_candidate_event_reject_reason");
    add("source_a_full_product_candidate_event_dst_block");
    add("source_a_full_product_candidate_event_dst_offset");
    add("source_a_full_product_candidate_event_source_obj");
    add("source_a_full_product_candidate_event_screen_swap");
    add("source_a_full_product_candidate_event_main_final_bottom");
    add("direct_final_display_consumer");
    add("direct_final_bottom_consumer");
    add("active_display_capture_source_a_2d");
    add("active_full_display_capture_source_a");
    add("active_display_capture_dst_bank");
    add("active_display_capture_dst_offset");
    add("algorithm");
    add("scale");
    add("width");
    add("height");
    add("ystart");
    add("yend");
    add("submit_us");
    add("highres_3d");
    add("linear_3d");
    add("resolve_3d");
    add("deferred_scanline_strict_affine_evaluated");
    add("deferred_scanline_strict_affine_eligible");
    add("deferred_scanline_strict_affine_reason");
    add("deferred_strict_affine_historical_source_attempted");
    add("deferred_strict_affine_historical_source_valid");
    add("deferred_strict_affine_historical_source_used");
    add("deferred_strict_affine_historical_source_y_end");
    add("deferred_strict_affine_historical_native_bg_mask");
    add("deferred_strict_affine_historical_enhanced_bg_mask");
    add("deferred_strict_affine_row_source_epoch_count");
    add("deferred_strict_affine_first_source_transition_y");
    add("deferred_strict_affine_first_row_source_generation");
    add("deferred_strict_affine_live_source_generation");
    add("strict_affine_debug_product_class");
    add("strict_affine_source_enhancement_decision");
    add("strict_affine_enhanced_obj_active_slots");
    add("strict_affine_enhanced_obj_cache_hits");
    add("strict_affine_enhanced_obj_cache_misses");
    add("strict_affine_enhanced_obj_neural_dispatches");
    add("strict_affine_enhanced_obj_fallbacks");
    add("strict_affine_ordinary_obj_native_stack");
    add("strict_affine_resolved_obj_requested");
    add("strict_affine_resolved_obj_ordinary_product_ready");
    add("strict_affine_resolved_obj_ordinary_product_reused");
    add("strict_affine_resolved_obj_merge_executed");
    add("strict_affine_resolved_obj_rejection_mask");
    add("strict_affine_obj_operand_plan_requested");
    add("strict_affine_obj_operand_plan_no_affine_extension");
    add("strict_affine_obj_operand_plan_special_isolation_ready");
    add("strict_affine_obj_operand_plan_policy_ready");
    add("strict_affine_obj_operand_plan_execution_ready");
    add("strict_affine_obj_operand_plan_executed");
    add("strict_affine_obj_operand_plan_native_stack_base");
    add("strict_affine_obj_operand_plan_clean_bg3d_base");
    add("strict_affine_obj_operand_plan_rejection_mask");
    add("strict_affine_obj_operand_plan_operand_count");
    add("strict_affine_obj_operand_plan_presentation_product_count");
    add("strict_affine_obj_operand_plan_hash");
    add("strict_affine_operand_excluded_overlay_requested");
    add("strict_affine_operand_excluded_overlay_ready");
    add("strict_affine_operand_excluded_overlay_executed");
    add("strict_affine_operand_excluded_overlay_rejection_mask");
    add("strict_affine_operand_excluded_overlay_oam_hash");
    add("strict_affine_enhanced_bg_active_layers");
    add("strict_affine_enhanced_bg_cache_hits");
    add("strict_affine_enhanced_bg_cache_misses");
    add("strict_affine_enhanced_bg_neural_dispatches");
    add("strict_affine_enhanced_bg_fallbacks");
    add("strict_affine_underlay_candidate_bg_mask");
    add("strict_affine_constant_backdrop_proof_bg_mask");
    add("strict_affine_constant_backdrop_composite_bg_mask");
    add("strict_affine_bg2_underlay_reject_reasons");
    add("strict_affine_bg3_underlay_reject_reasons");
    add("strict_affine_bg2_underlay_backdrop_color");
    add("strict_affine_bg3_underlay_backdrop_color");
    add("strict_affine_deferred_text_bg_aa_requested");
    add("strict_affine_deferred_text_bg_aa_executed");
    add("strict_affine_deferred_ordinary_obj_candidate_requested");
    add("strict_affine_deferred_ordinary_obj_candidate_product_ready");
    add("strict_affine_deferred_ordinary_obj_candidate_evaluated");
    add("strict_affine_candidate_valid");
    add("strict_affine_native_reference_valid");
    add("native_exact_final");
    add("physical_final_native_input");
    add("native_3d_resolve");
    add("native_3d_semantics");
    add("overlay_true_final");
    add("overlay_endpoint_final_mode");
    add("dispcnt");
    add("layer_enable");
    add("obj_enable");
    add("blendcnt");
    add("bldalpha_eva");
    add("bldalpha_evb");
    add("bldy_evy");
    add("palette_hash");
    add("visible_bitmap_bg_mask");
    add("source_a_only_capture_bg_mask");
    add("full_source_a_capture_bg_mask");
    add("visible_capture_event_serial");
    add("visible_capture_event_match");
    add("visible_capture_event_source_kind");
    add("visible_capture_event_product_mask");
    add("visible_capture_event_reject_reason");
    add("visible_obj_capture_found");
    add("visible_obj_capture_bank");
    add("visible_obj_capture_mixed_bank");
    add("visible_obj_capture_current_source_a_only");
    add("visible_obj_capture_current_full_source_a");
    add("visible_obj_capture_fullscreen");
    add("visible_obj_capture_full_width_strip");
    add("visible_obj_capture_product_available");
    add("visible_obj_capture_event_valid");
    add("visible_obj_capture_event_source_obj");
    add("visible_obj_capture_event_product_mask");
    add("visible_obj_capture_event_reject_reason");
    add("visible_obj_capture_event_serial");
    add("visible_obj_capture_type3_count");
    add("visible_obj_capture_type4_count");
    add("visible_obj_capture_sprite_count");
    add("visible_obj_capture_non_capture_sprite_count");
    add("visible_obj_capture_coverage_area");
    add("visible_obj_capture_min_x");
    add("visible_obj_capture_min_y");
    add("visible_obj_capture_max_x");
    add("visible_obj_capture_max_y");
    add("visible_obj_capture_reject_reason");
    add("bg0_type");
    add("bg1_type");
    add("bg2_type");
    add("bg3_type");
    add("bg0_tile");
    add("bg1_tile");
    add("bg2_tile");
    add("bg3_tile");
    add("streaming_bitmap_candidate");
    add("frame_layer_dirty_events");
    add("frame_layer_dirty_mask");
    add("frame_bg_upload_calls");
    add("frame_bg_upload_ranges");
    add("frame_bg_upload_rows");
    add("frame_layer_prerender_calls");
    add("frame_layer_prerender_mask");
    add("frame_bitmap_prerender_mask");
    addStateDebugTraceHeader("frame");
    add("frame_register_layer_dirty_mask");
    add("frame_vram_layer_dirty_mask");
    add("frame_palette_layer_dirty_mask");
    add("frame_deferred_layer_dirty_mask");
    add("frame_inactive_deferred_layer_dirty_mask");
    add("frame_flat_vram_capture_sync_layer_mask");
    add("frame_covered_bitmap_mask");
    add("frame_contributing_layer_mask");
    add("frame_visible_bitmap_dirty_mask");
    add("frame_visible_bitmap_vram_dirty_mask");
    add("frame_visible_bitmap_dirty_before_line_mask");
    add("frame_visible_bitmap_dirty_after_line_mask");
    add("frame_visible_bitmap_dirty_crosses_line_mask");
    add("frame_visible_bitmap_row_limited_prerender_mask");
    add("frame_visible_bitmap_covered_dirty_deferred_mask");
    add("frame_visible_bitmap_dirty_first_row");
    add("frame_visible_bitmap_dirty_last_row");
    add("frame_bg0_visible_bitmap_dirty_first_row");
    add("frame_bg0_visible_bitmap_dirty_last_row");
    add("frame_bg1_visible_bitmap_dirty_first_row");
    add("frame_bg1_visible_bitmap_dirty_last_row");
    add("frame_bg2_visible_bitmap_dirty_first_row");
    add("frame_bg2_visible_bitmap_dirty_last_row");
    add("frame_bg3_visible_bitmap_dirty_first_row");
    add("frame_bg3_visible_bitmap_dirty_last_row");
    add("frame_bg0_visible_bitmap_row_limited_first_row");
    add("frame_bg0_visible_bitmap_row_limited_last_row");
    add("frame_bg1_visible_bitmap_row_limited_first_row");
    add("frame_bg1_visible_bitmap_row_limited_last_row");
    add("frame_bg2_visible_bitmap_row_limited_first_row");
    add("frame_bg2_visible_bitmap_row_limited_last_row");
    add("frame_bg3_visible_bitmap_row_limited_first_row");
    add("frame_bg3_visible_bitmap_row_limited_last_row");
    add("prev_layer_dirty_events");
    add("prev_layer_dirty_mask");
    add("prev_bg_upload_calls");
    add("prev_bg_upload_ranges");
    add("prev_bg_upload_rows");
    add("prev_layer_prerender_calls");
    add("prev_layer_prerender_mask");
    add("prev_bitmap_prerender_mask");
    addStateDebugTraceHeader("prev");
    add("prev_register_layer_dirty_mask");
    add("prev_vram_layer_dirty_mask");
    add("prev_palette_layer_dirty_mask");
    add("prev_deferred_layer_dirty_mask");
    add("prev_inactive_deferred_layer_dirty_mask");
    add("prev_flat_vram_capture_sync_layer_mask");
    add("prev_covered_bitmap_mask");
    add("prev_contributing_layer_mask");
    add("prev_visible_bitmap_dirty_mask");
    add("prev_visible_bitmap_vram_dirty_mask");
    add("prev_visible_bitmap_dirty_before_line_mask");
    add("prev_visible_bitmap_dirty_after_line_mask");
    add("prev_visible_bitmap_dirty_crosses_line_mask");
    add("prev_visible_bitmap_row_limited_prerender_mask");
    add("prev_visible_bitmap_covered_dirty_deferred_mask");
    add("prev_visible_bitmap_dirty_first_row");
    add("prev_visible_bitmap_dirty_last_row");
    add("prev_bg0_visible_bitmap_dirty_first_row");
    add("prev_bg0_visible_bitmap_dirty_last_row");
    add("prev_bg1_visible_bitmap_dirty_first_row");
    add("prev_bg1_visible_bitmap_dirty_last_row");
    add("prev_bg2_visible_bitmap_dirty_first_row");
    add("prev_bg2_visible_bitmap_dirty_last_row");
    add("prev_bg3_visible_bitmap_dirty_first_row");
    add("prev_bg3_visible_bitmap_dirty_last_row");
    add("prev_bg0_visible_bitmap_row_limited_first_row");
    add("prev_bg0_visible_bitmap_row_limited_last_row");
    add("prev_bg1_visible_bitmap_row_limited_first_row");
    add("prev_bg1_visible_bitmap_row_limited_last_row");
    add("prev_bg2_visible_bitmap_row_limited_first_row");
    add("prev_bg2_visible_bitmap_row_limited_last_row");
    add("prev_bg3_visible_bitmap_row_limited_first_row");
    add("prev_bg3_visible_bitmap_row_limited_last_row");
    add("copied_capture_generation");
    add("copied_capture_event");
    add("copied_capture_bank");
    add("copied_capture_rows");
    add("copied_capture_rejected");
    AppendWholeSceneUpdateTimingCSVHeader(header, prefix);
}

void GLRenderer2D::AppendWholeSceneTimingCSVRow(std::string& row) const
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

    AppendWholeSceneOutputPlanCSVRow(
        row,
        WholeScenePlan,
        WholeSceneRecipePreparation,
        WholeSceneExecutionTrace);
    WholeScene2DAffineOBJDebugEvidence affineOBJEvidence;
    CaptureAffineOBJDebugEvidence(affineOBJEvidence);
    const auto& affineOBJ = affineOBJEvidence.Summary;
    addInt(affineOBJ.Count);
    addInt(affineOBJ.TransformedCount);
    addInt(affineOBJ.DoubleSizeCount);
    addInt(affineOBJ.SemiTransparentCount);
    addInt(affineOBJ.BitmapCount);
    addInt(affineOBJ.MosaicCount);
    addInt(affineOBJ.DistinctRotscaleCount);
    addInt(affineOBJ.SharedRotscaleSpriteCount);
    addInt(affineOBJ.SingletonGroupCount);
    addInt(affineOBJ.SharedGroupCount);
    addInt(affineOBJ.SingletonCacheControlReadyCount);
    addInt(affineOBJ.StructuralMultiSpriteCandidateGroupCount);
    addInt(std::count_if(ConnectedOBJSourceHashes, ConnectedOBJSourceHashes + NumSprites,
                         [](u64 hash) { return hash != 0; }));
    addInt(affineOBJ.RejectedSharedGroupCount);
    addInt(affineOBJ.TouchingPairs);
    addInt(affineOBJ.OverlappingPairs);
    addInt(affineOBJ.SameRotscaleTouchingPairs);
    addInt(affineOBJ.SameRotscaleOverlappingPairs);
    addInt(affineOBJ.SameStateTouchingPairs);
    addInt(affineOBJ.SameStateOverlappingPairs);
    addInt(affineOBJ.MinX);
    addInt(affineOBJ.MinY);
    addInt(affineOBJ.MaxX);
    addInt(affineOBJ.MaxY);
    addInt(affineOBJ.OBJModeMask);
    addInt(affineOBJ.SourceTypeMask);
    addInt(affineOBJ.PriorityMask);
    addU64(affineOBJ.SourceGeneration);
    addU64(affineOBJ.SourceHash);
    addU64(affineOBJ.TransformHash);
    addU64(affineOBJ.GroupSourceHash);
    addU64(affineOBJ.CanonicalGroupLayoutHash);
    addInt(WholeSceneScaleState);
    addInt(PreparedPresentation.Path);
    addInt(WholeSceneTrace.CurrentReason);
    addInt(CompositionMode());
    addInt(WholeSceneScaleFragmentationFallback);
    addInt(IsWholeSceneHybridFragmentationGuardActive());
    addInt(WholeSceneTrace.HybridFragmentationFallback);
    addInt(WholeSceneHybridFragmentationGuardFrames);
    addInt(IsWholeSceneCurrentFragmentationGuardActive());
    addInt(WholeSceneTrace.CurrentFragmentationFallback);
    addInt(WholeSceneCurrentFragmentationGuardFrames);
    addInt(IsWholeSceneCaptureBackedHandoffGuardActive());
    addInt(WholeSceneCaptureBackedHandoffGuardFrames);
    const int handoffSlot = std::min<int>(CaptureBackedHandoff.CurrentSlot, kCaptureBackedHandoffRouteSlots - 1);
    const auto& handoffLatch = CaptureBackedRoute[handoffSlot].HandoffLatchedKey;
    addInt(handoffSlot);
    addInt(CaptureBackedRoute[handoffSlot].HasCapturedPhase);
    addInt(CaptureBackedRoute[handoffSlot].Handoff3DValid);
    addInt(CaptureBackedHandoff.BackgroundUpdated);
    addInt(CaptureBackedHandoff.CurrentKey.Phase);
    addInt(handoffLatch.Phase);
    addInt(CaptureBackedHandoff.ReuseDecision);
    addInt(CaptureBackedHandoff.CurrentKey.ScreenSwap);
    addInt(handoffLatch.ScreenSwap);
    addInt(CaptureBackedHandoff.CurrentKey.EngineFinalBottom);
    addInt(handoffLatch.EngineFinalBottom);
    addInt(CaptureBackedHandoff.CurrentKey.BGMode);
    addInt(handoffLatch.BGMode);
    addInt(CaptureBackedHandoff.CurrentKey.LayerEnable);
    addInt(handoffLatch.LayerEnable);
    addInt(CaptureBackedHandoff.CurrentKey.VisibleBitmapMask);
    addInt(handoffLatch.VisibleBitmapMask);
    addInt(CaptureBackedHandoff.CurrentKey.BGUploadRows);
    addInt(CaptureBackedRoute[handoffSlot].Handoff3DValid
        ? CaptureBackedHandoff.CurrentKey.FrameSerial - handoffLatch.FrameSerial
        : 0);
    addInt(WholeSceneCurrentFramePartialComposites);
    addInt(WholeScenePreviousFramePartialComposites);
    addInt(WholeSceneTrace.NativeChunkAccumulationPasses);
    addInt(WholeSceneTrace.FullFrameFinalizerPasses);
    addInt(WholeSceneTrace.NativeProductValidRows);
    addInt(WholeSceneTrace.NativeProductsFrameComplete);
    addInt(WholeSceneTrace.NativeProductRowIdentityValid);
    addInt(WholeSceneTrace.NativeProductRowIdentityInvalidReason);
    addInt(WholeSceneTrace.NativeProductIdentityRows);
    addU64(WholeSceneTrace.NativeProductFrameIdentity);
    addInt(WholeSceneTrace.NativeProductEpochValid);
    addInt(WholeSceneTrace.NativeProductEpochInvalidReason);
    addInt(WholeSceneTrace.NativeProductFrameEligibility);
    addInt(WholeSceneTrace.NativeProductLastEligibility);
    addInt(WholeSceneTrace.NativeProductFramePath);
    addInt(WholeSceneTrace.NativeProductLastPath);
    addInt(WholeSceneTrace.NativeProductFinalizerPathSeen);
    addU64(WholeSceneTrace.SourceABackgroundEpochSerial);
    addInt(WholeSceneTrace.EffectiveSourceABackgroundSource);
    addU64(WholeSceneTrace.EffectiveSourceABackgroundEpochSerial);
    addU64(WholeSceneTrace.SourceARouteProductBackgroundEpochSerial);
    addU64(WholeSceneTrace.SourceARouteProductSource3DSerial);
    addU64(WholeSceneTrace.SourceARouteProductSource3DSceneHash);
    addU64(WholeSceneTrace.SourceARouteProductCapturedEventSerial);
    addU64(WholeSceneTrace.SourceARouteProductCapturePresentationHash);
    addU64(WholeSceneTrace.SourceARouteProductCurrentPresentationHash);
    addU64(WholeSceneTrace.SourceARouteProductStableFrames);
    addInt(WholeSceneTrace.SourceARouteProductPresentationClass);
    addInt(WholeSceneTrace.RouteProductLookupAttempted);
    addInt(WholeSceneTrace.RouteProductLookupSuccess);
    addInt(WholeSceneTrace.RouteProductLookupResultSource);
    addInt(WholeSceneTrace.RouteProductLookupSlot);
    addU64(WholeSceneTrace.RouteProductLookupEventSerial);
    addU64(WholeSceneTrace.RouteProductLookupCaptureBank);
    addU64(WholeSceneTrace.RouteProductLookupCapturePresentationHash);
    addU64(WholeSceneTrace.RouteProductLookupSource3DSerial);
    addU64(WholeSceneTrace.RouteProductLookupSource3DSceneHash);
    addInt(WholeSceneTrace.RouteProductLookupEventProductValid);
    addU64(WholeSceneTrace.RouteProductLookupEventProductCapturedSerial);
    addU64(WholeSceneTrace.RouteProductLookupEventProductCaptureBank);
    addU64(WholeSceneTrace.RouteProductLookupEventProductCurrentPresentationHash);
    addU64(WholeSceneTrace.RouteProductLookupEventProductSource3DSerial);
    addU64(WholeSceneTrace.RouteProductLookupEventProductSource3DSceneHash);
    addInt(WholeSceneTrace.RouteProductLookupProductValid);
    addU64(WholeSceneTrace.RouteProductLookupProductCapturedSerial);
    addU64(WholeSceneTrace.RouteProductLookupProductCaptureBank);
    addU64(WholeSceneTrace.RouteProductLookupProductCurrentPresentationHash);
    addU64(WholeSceneTrace.RouteProductLookupProductSource3DSerial);
    addU64(WholeSceneTrace.RouteProductLookupProductSource3DSceneHash);
    addInt(WholeSceneTrace.RouteEventPublishAttempted);
    addInt(WholeSceneTrace.RouteEventPublishSuccess);
    addInt(WholeSceneTrace.RouteEventPublishRejectReason);
    addInt(WholeSceneTrace.RouteEventPublishSlot);
    addU64(WholeSceneTrace.RouteEventPublishPendingEventSerial);
    addU64(WholeSceneTrace.RouteEventPublishPendingCaptureBank);
    addU64(WholeSceneTrace.RouteEventPublishPendingPresentationHash);
    addU64(WholeSceneTrace.RouteEventPublishPendingSource3DSerial);
    addU64(WholeSceneTrace.RouteEventPublishPendingSource3DSceneHash);
    addInt(WholeSceneTrace.RouteEventPublishProductValid);
    addInt(WholeSceneTrace.RouteEventPublishProductTexValid);
    addInt(WholeSceneTrace.RouteEventPublishEventProductTexValid);
    addInt(WholeSceneTrace.RouteEventPublishEventProductFBValid);
    addU64(WholeSceneTrace.RouteEventPublishProductBackgroundEpochSerial);
    addU64(WholeSceneTrace.RouteEventPublishProductSource3DSerial);
    addU64(WholeSceneTrace.RouteEventPublishProductSource3DSceneHash);
    addU64(WholeSceneTrace.RouteEventPublishProductCapturedEventSerial);
    addU64(WholeSceneTrace.RouteEventPublishProductCaptureBank);
    addU64(WholeSceneTrace.RouteEventPublishProductCapturePresentationHash);
    addU64(WholeSceneTrace.RouteEventPublishProductCurrentPresentationHash);
    addInt(WholeSceneTrace.RouteEventPublishProductPresentationClass);
    addInt(WholeSceneTrace.CaptureAuthority);
    addInt(WholeSceneTrace.CaptureRole);
    addInt(WholeSceneTrace.CaptureRequestKind);
    addInt(WholeSceneTrace.CaptureProductKind);
    addInt(WholeSceneTrace.CaptureProofKind);
    addInt(WholeSceneTrace.CaptureRenderAction);
    bool finalScreenSwap = GPU.ScreenSwap;
    const bool finalScreenSwapKnown =
        Parent.GetFinalPassScreenSwapForRange(PreparedPresentation.YStart,
                                              PreparedPresentation.YEnd,
                                              finalScreenSwap);
    const int physicalScreen =
        !finalScreenSwapKnown ? 0 :
        GPU2D.Num == 0 ? (finalScreenSwap ? 1 : 2) :
                         (finalScreenSwap ? 2 : 1);
    const u16 routeMasterBrightness = GPU2D.Num ? GPU.MasterBrightnessB : GPU.MasterBrightnessA;
    const int routeBrightMode = (routeMasterBrightness >> 14) & 0x3;
    const int routeBrightFactor = std::min<int>(routeMasterBrightness & 0x1F, 16);
    const int routeEffectState = (routeBrightMode << 8) | routeBrightFactor;
    const bool routeEffectActive =
        (routeBrightMode == 1 || routeBrightMode == 2) &&
        routeBrightFactor > 0;
    const auto representationProductClass =
        CaptureRepresentationProductClassForTrace(WholeSceneTrace);
    const bool representationContentProof =
        CaptureRepresentationHasContentProof(WholeSceneTrace);
    const bool representationRouteProof =
        CaptureRepresentationHasRouteProof(WholeSceneTrace);
    const auto representationEffectOwner =
        CaptureRepresentationEffectOwnerForTrace(WholeSceneTrace, PreparedPresentation.Path);
    const bool selectedProductPresentationCompatible =
        CanUseCaptureProductAsPresented(
            representationProductClass,
            WholeSceneTrace.SourceAChosenProductCapturePresentationHash,
            WholeSceneTrace.SourceAChosenProductCurrentPresentationHash);
    const auto representationEffectCompatible =
        representationProductClass == WholeSceneCaptureProductPresentationClass::RawContent
            ? CaptureRepresentationEffectCompatibility::Compatible
            : representationProductClass == WholeSceneCaptureProductPresentationClass::AlreadyPresented
                ? (selectedProductPresentationCompatible
                    ? CaptureRepresentationEffectCompatibility::Compatible
                    : CaptureRepresentationEffectCompatibility::UnknownNeedsProof)
                : CaptureRepresentationEffectCompatibility::IncompatibleOrNoProduct;
    const bool wouldRepresentRawProduct =
        representationProductClass == WholeSceneCaptureProductPresentationClass::RawContent &&
        representationContentProof &&
        routeEffectActive;
    const u64 selectedProductEventSerial =
        WholeSceneTrace.SourceAChosenProductCaptureEventSerial != 0
            ? WholeSceneTrace.SourceAChosenProductCaptureEventSerial
            : WholeSceneTrace.SourceAFullProductEventSerial;
    addInt(WholeSceneTrace.CaptureRole);
    addInt(physicalScreen);
    addInt(GPU2D.Num ? 1 : 0);
    addInt(representationProductClass);
    addInt(WholeSceneTrace.CaptureProductKind);
    addU64(selectedProductEventSerial);
    addInt(representationContentProof);
    addInt(representationRouteProof);
    addInt(representationEffectOwner);
    addInt(routeEffectState);
    addInt(representationEffectCompatible);
    addInt(WholeSceneTrace.CaptureProductUseAccepted);
    addInt(WholeSceneTrace.CaptureProductRowScopeCompatible);
    addInt(WholeSceneTrace.CaptureProductValidYStart);
    addInt(WholeSceneTrace.CaptureProductValidYEnd);
    addInt(WholeSceneTrace.OutputPresentationMasterBrightnessApplied);
    addInt(WholeSceneTrace.OutputPresentationEffectOwner);
    addInt(WholeSceneTrace.OutputPresentationEffectState);
    addInt(WholeSceneTrace.OutputPresentationTex);
    addInt(wouldRepresentRawProduct);
    addInt(CaptureRepresentationFallbackForTrace(WholeSceneTrace, PreparedPresentation.Path));
    addU64(WholeSceneTrace.SourceACapturePresentationHash);
    addU64(WholeSceneTrace.SourceACurrentPresentationHash);
    addInt(WholeSceneTrace.SourceAChosenProductTex);
    addInt(WholeSceneTrace.SourceAChosenProductCaptureBank);
    addU64(WholeSceneTrace.SourceAChosenProductBackgroundEpochSerial);
    addU64(WholeSceneTrace.SourceAChosenProductSource3DSerial);
    addU64(WholeSceneTrace.SourceAChosenProductSource3DSceneHash);
    addU64(WholeSceneTrace.SourceAChosenProductCaptureEventSerial);
    addU64(WholeSceneTrace.SourceAChosenProductCapturePresentationHash);
    addU64(WholeSceneTrace.SourceAChosenProductCurrentPresentationHash);
    addInt(WholeSceneTrace.SourceAChosenProductKind);
    addInt(WholeSceneTrace.SourceAChosenProductRenderAction);
    addInt(WholeSceneTrace.SourceAChosenProductPresentationClass);
    addInt(WholeSceneTrace.SourceAFullProductCaptureBank);
    addInt(WholeSceneTrace.SourceAFullProductTex);
    addInt(WholeSceneTrace.SourceAFullProductEventValid);
    addU64(WholeSceneTrace.SourceAFullProductEventSerial);
    addU64(WholeSceneTrace.SourceAFullProductEventSource3DSerial);
    addU64(WholeSceneTrace.SourceAFullProductEventSource3DSceneHash);
    addU64(WholeSceneTrace.SourceAFullProductEventSourcePresentationHash);
    addInt(WholeSceneTrace.SourceAFullProductEventSourceKind);
    addInt(WholeSceneTrace.SourceAFullProductEventProductMask);
    addInt(WholeSceneTrace.SourceAFullProductEventRejectReason);
    addInt(WholeSceneTrace.SourceAFullProductEventDstBlock);
    addInt(WholeSceneTrace.SourceAFullProductEventDstOffset);
    addInt(WholeSceneTrace.SourceAFullProductEventSourceOBJ);
    addInt(WholeSceneTrace.SourceAFullProductEventScreenSwap);
    addInt(WholeSceneTrace.SourceAFullProductEventMainFinalBottom);
    addInt(WholeSceneTrace.DirectFinalDisplayConsumer);
    addInt(WholeSceneTrace.DirectFinalBottomConsumer);
    addInt(WholeSceneTrace.ActiveDisplayCaptureSourceA2D);
    addInt(WholeSceneTrace.ActiveFullDisplayCaptureSourceA);
    addInt(WholeSceneTrace.ActiveDisplayCaptureDstBank);
    addInt(WholeSceneTrace.ActiveDisplayCaptureDstOffset);
    addInt(WholeSceneScaleAlgorithm);
    addInt(ScaleFactor);
    addInt(ScreenW);
    addInt(ScreenH);
    addInt(PreparedPresentation.YStart);
    addInt(PreparedPresentation.YEnd);
    addU64(WholeSceneTrace.RenderTimeUS);
    addInt(WholeSceneTrace.HighRes3D);
    addInt(WholeSceneTrace.Linear3D);
    addInt(WholeSceneTrace.Resolve3D);
    addInt(WholeSceneTrace.DeferredScanlineStrictAffineEvaluated);
    addInt(WholeSceneTrace.DeferredScanlineStrictAffineEligible);
    addInt(WholeSceneTrace.DeferredScanlineStrictAffineReason);
    addInt(WholeSceneTrace.DeferredStrictAffineHistoricalSourceAttempted);
    addInt(WholeSceneTrace.DeferredStrictAffineHistoricalSourceValid);
    addInt(WholeSceneTrace.DeferredStrictAffineHistoricalSourceUsed);
    addInt(WholeSceneTrace.DeferredStrictAffineHistoricalSourceYEnd);
    addInt(WholeSceneTrace.DeferredStrictAffineHistoricalNativeBGMask);
    addInt(WholeSceneTrace.DeferredStrictAffineHistoricalEnhancedBGMask);
    addInt(WholeSceneTrace.DeferredStrictAffineRowSourceEpochCount);
    addInt(WholeSceneTrace.DeferredStrictAffineFirstSourceTransitionY);
    addU64(WholeSceneTrace.DeferredStrictAffineFirstRowSourceGeneration);
    addU64(WholeSceneTrace.DeferredStrictAffineLiveSourceGeneration);
    addInt(WholeSceneTrace.StrictAffineDebugClass);
    addInt(WholeSceneTrace.StrictAffineSourceEnhancement);
    addInt(WholeSceneTrace.StrictAffineEnhancedOBJActiveSlots);
    addInt(WholeSceneTrace.StrictAffineEnhancedOBJCacheHits);
    addInt(WholeSceneTrace.StrictAffineEnhancedOBJCacheMisses);
    addInt(WholeSceneTrace.StrictAffineEnhancedOBJNeuralDispatches);
    addInt(WholeSceneTrace.StrictAffineEnhancedOBJFallbacks);
    addInt(WholeSceneTrace.StrictAffineOrdinaryOBJNativeStack);
    addInt(WholeSceneTrace.StrictAffineResolvedOBJRequested);
    addInt(WholeSceneTrace.StrictAffineResolvedOBJOrdinaryProductReady);
    addInt(WholeSceneTrace.StrictAffineResolvedOBJOrdinaryProductReused);
    addInt(WholeSceneTrace.StrictAffineResolvedOBJMergeExecuted);
    addInt(WholeSceneTrace.StrictAffineResolvedOBJRejectionMask);
    addInt(WholeSceneTrace.StrictAffineOBJOperandPlanRequested);
    addInt(WholeSceneTrace.StrictAffineOBJOperandPlanNoAffineExtension);
    addInt(WholeSceneTrace.StrictAffineOBJOperandPlanSpecialIsolationReady);
    // Compatibility columns retained for existing harvested replay
    // assertions. Their values now derive from plan intent and the typed
    // execution assessment instead of parallel mutable trace booleans.
    addInt(WholeSceneRecipePreparation.OrderedPresentation.Bound);
    addInt(WholeSceneExecutionTrace.
        StrictAffineProductAssessment.OrderedOperandsReady);
    addInt(WholeSceneExecutionTrace.StrictAffinePresentationExecutionKind ==
        WholeSceneStrictAffinePresentationKind::OrderedOperands);
    addInt(false);
    addInt(WholeSceneTrace.StrictAffineOBJOperandPlanCleanBG3DBase);
    addInt(WholeSceneTrace.StrictAffineOBJOperandPlanRejectionMask);
    addInt(WholeSceneTrace.StrictAffineOBJOperandPlanOperandCount);
    addInt(WholeSceneTrace.StrictAffineOBJOperandPlanPresentationProductCount);
    addU64(WholeSceneTrace.StrictAffineOBJOperandPlanHash);
    addInt(WholeSceneTrace.StrictAffineOperandExcludedOverlayRequested);
    addInt(WholeSceneExecutionTrace.
        StrictAffineProductAssessment.OperandExcludedOverlayReady);
    addInt(WholeSceneExecutionTrace.
        OperandExcludedOverlayRecipeExecutionObserved);
    addInt(
        WholeSceneTrace.StrictAffineOperandExcludedOverlayRejectionMask);
    addU64(WholeSceneTrace.StrictAffineOperandExcludedOverlayOAMHash);
    addInt(WholeSceneTrace.StrictAffineEnhancedBGActiveLayers);
    addInt(WholeSceneTrace.StrictAffineEnhancedBGCacheHits);
    addInt(WholeSceneTrace.StrictAffineEnhancedBGCacheMisses);
    addInt(WholeSceneTrace.StrictAffineEnhancedBGNeuralDispatches);
    addInt(WholeSceneTrace.StrictAffineEnhancedBGFallbacks);
    addInt(WholeSceneTrace.StrictAffineUnderlayCandidateBGMask);
    addInt(WholeSceneTrace.StrictAffineConstantBackdropProofBGMask);
    addInt(WholeSceneTrace.StrictAffineConstantBackdropCompositeBGMask);
    addInt(WholeSceneTrace.StrictAffineBG2UnderlayRejectReasons);
    addInt(WholeSceneTrace.StrictAffineBG3UnderlayRejectReasons);
    addInt(WholeSceneTrace.StrictAffineBG2UnderlayBackdropColor);
    addInt(WholeSceneTrace.StrictAffineBG3UnderlayBackdropColor);
    // Retired deferred text-AA request and execution columns.
    addInt(0);
    addInt(0);
    addInt(
        WholeSceneTrace.StrictAffineDeferredOrdinaryOBJCandidateRequested);
    addInt(
        WholeSceneTrace.StrictAffineDeferredOrdinaryOBJCandidateProductReady);
    addInt(
        WholeSceneTrace.StrictAffineDeferredOrdinaryOBJCandidateEvaluated);
    addInt(WholeSceneTrace.StrictAffineCandidateValid);
    addInt(WholeSceneTrace.StrictAffineNativeReferenceValid);
    addInt(PreparedPresentation.NativeExactFinalValid);
    addInt(PreparedPresentation.PhysicalFinalNativeInputValid);
    addInt(PreparedPresentation.Native3DResolveValid);
    addInt(PreparedPresentation.Native3DSemanticsValid);
    addInt(WholeSceneTrace.OverlayTrueFinalValid);
    addInt(WholeSceneTrace.OverlayEndpointFinalMode);
    addInt(DispCnt);
    addInt(LayerEnable);
    addInt(OBJEnable);
    addInt(BlendCnt);
    addInt(GPU2D.EVA);
    addInt(GPU2D.EVB);
    addInt(GPU2D.EVY);
    {
        // Palette-side fades change no traced register or presentation hash;
        // this hash is the only trace that can see them.
        u32 paletteHash = 2166136261u;
        const u8* palette = &GPU.Palette[GPU2D.Num ? 0x400 : 0];
        for (int i = 0; i < 0x400; i++)
            paletteHash = (paletteHash ^ palette[i]) * 16777619u;
        addU64(paletteHash);
    }
    addInt(VisibleBitmapBGLayerMask());
    addInt(VisibleSourceAOnlyFullDisplayCaptureBGLayerMask());
    addInt(VisibleFullDisplayCaptureFromSourceABGLayerMask());
    u64 visibleCaptureEventSerial = 0;
    u32 visibleCaptureEventSourceKind = 0;
    u32 visibleCaptureEventProductMask = 0;
    u32 visibleCaptureEventRejectReason = 0;
    bool visibleCaptureEventMatch = false;
    int visibleCaptureEventLayers = 0;
    for (int layer = 0; layer < 4; layer++)
    {
        if ((LayerEnable & (1 << layer)) == 0)
            continue;

        const auto& cfg = LayerConfig.uBGConfig[layer];
        if (cfg.Type != 8)
            continue;

        visibleCaptureEventLayers++;
        if (visibleCaptureEventLayers == 1)
        {
            visibleCaptureEventMatch =
                Parent.GetHighResDisplayCaptureEventForBG(cfg.Type,
                                                           cfg.TileOffset,
                                                           visibleCaptureEventSerial,
                                                           visibleCaptureEventSourceKind,
                                                           visibleCaptureEventProductMask,
                                                           visibleCaptureEventRejectReason);
        }
        else
        {
            visibleCaptureEventMatch = false;
            visibleCaptureEventRejectReason = 9;
        }
    }
    addU64(visibleCaptureEventSerial);
    addInt(visibleCaptureEventMatch);
    addInt(visibleCaptureEventSourceKind);
    addInt(visibleCaptureEventProductMask);
    addInt(visibleCaptureEventRejectReason);
    const auto& visibleOBJCapture = WholeSceneTrace.VisibleOBJCapture;
    addInt(visibleOBJCapture.Found);
    addInt(visibleOBJCapture.Bank);
    addInt(visibleOBJCapture.MixedBank);
    addInt(visibleOBJCapture.CurrentSourceAOnly);
    addInt(visibleOBJCapture.CurrentFullSourceA);
    addInt(visibleOBJCapture.FullScreen);
    addInt(visibleOBJCapture.FullWidthTopStrip);
    addInt(visibleOBJCapture.ProductAvailable);
    addInt(visibleOBJCapture.EventValid);
    addInt(visibleOBJCapture.EventSourceOBJ);
    addInt(visibleOBJCapture.EventProductMask);
    addInt(visibleOBJCapture.EventRejectReason);
    addU64(visibleOBJCapture.EventSerial);
    addInt(visibleOBJCapture.Type3Count);
    addInt(visibleOBJCapture.Type4Count);
    addInt(visibleOBJCapture.CaptureSpriteCount);
    addInt(visibleOBJCapture.NonCaptureSpriteCount);
    addInt(visibleOBJCapture.CoverageArea);
    addInt(visibleOBJCapture.MinX);
    addInt(visibleOBJCapture.MinY);
    addInt(visibleOBJCapture.MaxX);
    addInt(visibleOBJCapture.MaxY);
    addInt(visibleOBJCapture.RejectReason);
    for (int layer = 0; layer < 4; layer++)
        addInt(LayerConfig.uBGConfig[layer].Type);
    for (int layer = 0; layer < 4; layer++)
        addU64(LayerConfig.uBGConfig[layer].TileOffset);
    addInt(IsWholeSceneStreamingBitmapFragmentationCandidate());
    addInt(WholeSceneCurrentUpdateDebugTrace.LayerDirtyEvents);
    addInt(WholeSceneCurrentUpdateDebugTrace.LayerDirtyMask);
    addInt(WholeSceneCurrentUpdateDebugTrace.BGUploadCalls);
    addInt(WholeSceneCurrentUpdateDebugTrace.BGUploadRangeCount);
    addInt(WholeSceneCurrentUpdateDebugTrace.BGUploadRows);
    addInt(WholeSceneCurrentUpdateDebugTrace.LayerPrerenderCalls);
    addInt(WholeSceneCurrentUpdateDebugTrace.LayerPrerenderMask);
    addInt(WholeSceneCurrentUpdateDebugTrace.LayerPrerenderBitmapMask);
    auto addStateDebugTrace = [&](const WholeSceneUpdateDebugTrace& trace)
    {
        addInt(trace.StateDirtyEvents);
        addInt(trace.StateDirtyReasonMask);
        addInt(trace.StateDirtyDispCntDiff);
        addInt(trace.StateDirtyLayerEnableDiff);
        for (int layer = 0; layer < 4; layer++)
            addInt(trace.StateDirtyBGCntDiff[layer]);
        addInt(trace.StateDirtyMiscDiffMask);
        addInt(trace.FullFrameUnsafeEvents > 0);
        addInt(trace.FullFrameUnsafeEvents);
        addInt(trace.FullFrameUnsafeReasonMask);
        addInt(trace.FullFrameUnsafeFirstLine);
        addInt(trace.FullFrameUnsafeLastLine);
        addInt(trace.FullFrameUnsafeLayerMask);
        addInt(trace.FullFrameUnsafeDispCntDiff);
        addInt(trace.FullFrameUnsafeLayerEnableDiff);
        for (int layer = 0; layer < 4; layer++)
            addInt(trace.FullFrameUnsafeBGCntDiff[layer]);
        addInt(trace.FullFrameUnsafeMiscDiffMask);
    };
    addStateDebugTrace(WholeSceneCurrentUpdateDebugTrace);
    auto addBitmapDebugTrace = [&](const WholeSceneUpdateDebugTrace& trace)
    {
        addInt(trace.RegisterLayerDirtyMask);
        addInt(trace.VRAMLayerDirtyMask);
        addInt(trace.PaletteLayerDirtyMask);
        addInt(trace.DeferredLayerDirtyMask);
        addInt(trace.InactiveDeferredLayerDirtyMask);
        addInt(trace.FlatVRAMCaptureSyncLayerMask);
        addInt(trace.CoveredBitmapMask);
        addInt(trace.ContributingLayerMask);
        addInt(trace.VisibleBitmapDirtyMask);
        addInt(trace.VisibleBitmapVRAMDirtyMask);
        addInt(trace.VisibleBitmapDirtyBeforeLineMask);
        addInt(trace.VisibleBitmapDirtyAfterLineMask);
        addInt(trace.VisibleBitmapDirtyCrossesLineMask);
        addInt(trace.VisibleBitmapRowLimitedPrerenderMask);
        addInt(trace.VisibleBitmapCoveredDirtyDeferredMask);
        addInt(trace.VisibleBitmapDirtyFirstRow);
        addInt(trace.VisibleBitmapDirtyLastRow);
        for (int layer = 0; layer < 4; layer++)
        {
            addInt(trace.VisibleBitmapLayerFirstRow[layer]);
            addInt(trace.VisibleBitmapLayerLastRow[layer]);
        }
        for (int layer = 0; layer < 4; layer++)
        {
            addInt(trace.VisibleBitmapRowLimitedFirstRow[layer]);
            addInt(trace.VisibleBitmapRowLimitedLastRow[layer]);
        }
    };
    addBitmapDebugTrace(WholeSceneCurrentUpdateDebugTrace);
    addInt(WholeScenePreviousUpdateDebugTrace.LayerDirtyEvents);
    addInt(WholeScenePreviousUpdateDebugTrace.LayerDirtyMask);
    addInt(WholeScenePreviousUpdateDebugTrace.BGUploadCalls);
    addInt(WholeScenePreviousUpdateDebugTrace.BGUploadRangeCount);
    addInt(WholeScenePreviousUpdateDebugTrace.BGUploadRows);
    addInt(WholeScenePreviousUpdateDebugTrace.LayerPrerenderCalls);
    addInt(WholeScenePreviousUpdateDebugTrace.LayerPrerenderMask);
    addInt(WholeScenePreviousUpdateDebugTrace.LayerPrerenderBitmapMask);
    addStateDebugTrace(WholeScenePreviousUpdateDebugTrace);
    addBitmapDebugTrace(WholeScenePreviousUpdateDebugTrace);
    addU64(CopiedBitmapAppliedGeneration);
    addU64(CopiedBitmapAppliedEvent);
    addInt(CopiedBitmapAppliedBank);
    addInt(CopiedBitmapProof.Rows);
    addInt(CopiedBitmapProof.Rejected);
    AppendWholeSceneUpdateTimingCSVRow(row);
}

void GLRenderer2D::AppendWholeSceneUpdateTimingCSVHeader(std::string& header, const char* prefix) const
{
    auto addPhase = [&header, prefix](const char* name)
    {
        if (!header.empty())
            header += ",";
        header += prefix;
        header += "_";
        header += name;
        header += "_us";
        header += ",";
        header += prefix;
        header += "_";
        header += name;
        header += "_max_us";
        header += ",";
        header += prefix;
        header += "_";
        header += name;
        header += "_count";
    };

    addPhase("update_state_diff");
    addPhase("update_vram_flatten");
    addPhase("update_layer_dirty");
    addPhase("update_classify");
    addPhase("update_sprite_render");
    addPhase("update_partial_composite");
    addPhase("update_register_cache");
    addPhase("update_bg_upload");
    addPhase("update_bg_palette_upload");
    addPhase("update_layer_prerender");
    addPhase("update_obj_prerender");
    addPhase("vblank_sprite_render");
    addPhase("vblank_composite");
    addPhase("native_prepass");
    addPhase("native_exact_final");
    addPhase("overlay_black_exact_final");
    addPhase("overlay_white_exact_final");
    addPhase("overlay_true_exact_final");
    addPhase("overlay_endpoint");
    addPhase("hybrid_2d_base_candidate");
    addPhase("hybrid_legacy_candidate");
    addPhase("hybrid_foreground_candidate");
    addPhase("finalizer_upscale");
    addPhase("finalizer_composite");
}

void GLRenderer2D::AppendWholeSceneUpdateTimingCSVRow(std::string& row) const
{
    auto addPhase = [&row](const WholeSceneUpdatePhaseTiming& phase)
    {
        if (!row.empty())
            row += ",";
        row += std::to_string(phase.TotalUS);
        row += ",";
        row += std::to_string(phase.MaxUS);
        row += ",";
        row += std::to_string(phase.Count);
    };

    addPhase(WholeSceneUpdateTiming.StateDiff);
    addPhase(WholeSceneUpdateTiming.VRAMFlatten);
    addPhase(WholeSceneUpdateTiming.LayerDirty);
    addPhase(WholeSceneUpdateTiming.Classify);
    addPhase(WholeSceneUpdateTiming.SpriteRender);
    addPhase(WholeSceneUpdateTiming.PartialComposite);
    addPhase(WholeSceneUpdateTiming.RegisterCache);
    addPhase(WholeSceneUpdateTiming.BGUpload);
    addPhase(WholeSceneUpdateTiming.BGPaletteUpload);
    addPhase(WholeSceneUpdateTiming.LayerPrerender);
    addPhase(WholeSceneUpdateTiming.OBJPrerender);
    addPhase(WholeSceneUpdateTiming.VBlankSpriteRender);
    addPhase(WholeSceneUpdateTiming.VBlankComposite);
    addPhase(WholeSceneUpdateTiming.NativePrepass);
    addPhase(WholeSceneUpdateTiming.NativeExactFinal);
    addPhase(WholeSceneUpdateTiming.OverlayBlackExactFinal);
    addPhase(WholeSceneUpdateTiming.OverlayWhiteExactFinal);
    addPhase(WholeSceneUpdateTiming.OverlayTrueExactFinal);
    addPhase(WholeSceneUpdateTiming.OverlayEndpoint);
    addPhase(WholeSceneUpdateTiming.Hybrid2DBaseCandidate);
    addPhase(WholeSceneUpdateTiming.HybridLegacyCandidate);
    addPhase(WholeSceneUpdateTiming.HybridForegroundCandidate);
    addPhase(WholeSceneUpdateTiming.FinalizerUpscale);
    addPhase(WholeSceneUpdateTiming.FinalizerComposite);
}

void GLRenderer2D::AppendWholeSceneDisplayStateTrace(std::string& status) const
{
    auto yesNo = [](bool value) { return value ? "yes" : "no"; };
    const u32 cachedDisplayMode = (DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    const u32 liveDisplayMode = (GPU2D.DispCnt >> 16) & (GPU2D.Num ? 0x1u : 0x3u);
    const u32 cachedEnabledLayers = (DispCnt >> 8) & 0x1Fu;
    const u32 liveEnabledLayers = (GPU2D.DispCnt >> 8) & 0x1Fu;
    const u16 masterBright = GPU2D.Num ? GPU.MasterBrightnessB : GPU.MasterBrightnessA;
    const u32 capCnt = GPU.CaptureCnt;
    const u32 capDstMode = (capCnt >> 29) & 0x3u;
    const u32 capSrcA = (capCnt >> 24) & 0x1u;
    const u32 capSrcB = (capCnt >> 25) & 0x1u;
    const u32 capDstBank = (capCnt >> 16) & 0x3u;
    const u32 capDstOffset = (capCnt >> 18) & 0x3u;
    const u32 capSize = (capCnt >> 20) & 0x3u;
    const u32 blendEffect = (BlendCnt >> 6) & 0x3u;
    const u32 blendTarget1 = BlendCnt & 0x3Fu;
    const u32 blendTarget2 = (BlendCnt >> 8) & 0x3Fu;

    status += "\n\nDS display state trace:";
    status += "\n  DISPCNT cached/live: ";
    status += FormatHex(DispCnt, 8);
    status += " / ";
    status += FormatHex(GPU2D.DispCnt, 8);
    status += "\n  display mode cached/live: ";
    status += DisplayModeName(GPU2D.Num != 0, cachedDisplayMode);
    status += " / ";
    status += DisplayModeName(GPU2D.Num != 0, liveDisplayMode);
    status += "; BG mode ";
    status += std::to_string(DispCnt & 0x7u);
    status += "; BG0 3D cached/live: ";
    status += yesNo(DispCnt & (1u << 3));
    status += " / ";
    status += yesNo(GPU2D.DispCnt & (1u << 3));
    status += "\n  DISPCNT enable bits cached: ";
    status += LayerEnableSummary(cachedEnabledLayers);
    status += "\n  DISPCNT enable bits live: ";
    status += LayerEnableSummary(liveEnabledLayers);
    status += "\n  delayed layer enable cached/live: ";
    status += LayerEnableSummary(LayerEnable);
    status += " / ";
    status += LayerEnableSummary(GPU2D.LayerEnable);
    status += "; OBJ delayed cached/live: ";
    status += yesNo(OBJEnable);
    status += " / ";
    status += yesNo(GPU2D.OBJEnable);
    status += "; forced blank cached/live: ";
    status += yesNo(ForcedBlank);
    status += " / ";
    status += yesNo(GPU2D.ForcedBlank);

    status += "\n  BGCNT cached:";
    for (int layer = 0; layer < 4; layer++)
    {
        status += " BG";
        status += std::to_string(layer);
        status += "=";
        status += FormatHex(BGCnt[layer], 4);
        status += "(prio ";
        status += std::to_string(BGCnt[layer] & 0x3u);
        status += ")";
    }
    status += "\n  BGCNT live:";
    for (int layer = 0; layer < 4; layer++)
    {
        status += " BG";
        status += std::to_string(layer);
        status += "=";
        status += FormatHex(GPU2D.BGCnt[layer], 4);
        status += "(prio ";
        status += std::to_string(GPU2D.BGCnt[layer] & 0x3u);
        status += ")";
    }

    status += "\n  BLDCNT cached/live: ";
    status += FormatHex(BlendCnt, 4);
    status += " / ";
    status += FormatHex(GPU2D.BlendCnt, 4);
    status += "; effect ";
    status += BlendEffectName(blendEffect);
    status += "; target1 ";
    status += FormatHex(blendTarget1, 2);
    status += "; target2 ";
    status += FormatHex(blendTarget2, 2);
    status += "; EVA/EVB/EVY cached ";
    status += std::to_string(EVA);
    status += "/";
    status += std::to_string(EVB);
    status += "/";
    status += std::to_string(EVY);
    status += "; live ";
    status += std::to_string(GPU2D.EVA);
    status += "/";
    status += std::to_string(GPU2D.EVB);
    status += "/";
    status += std::to_string(GPU2D.EVY);

    status += "\n  windows enabled: WIN0=";
    status += yesNo(DispCnt & (1u << 13));
    status += " WIN1=";
    status += yesNo(DispCnt & (1u << 14));
    status += " OBJWIN=";
    status += yesNo(DispCnt & (1u << 15));
    status += "; WinCnt ";
    for (int i = 0; i < 4; i++)
    {
        if (i)
            status += "/";
        status += FormatHex(GPU2D.WinCnt[i], 2);
    }
    status += "; Win0 x";
    status += std::to_string(GPU2D.Win0Coords[0]);
    status += "-";
    status += std::to_string(GPU2D.Win0Coords[1]);
    status += " y";
    status += std::to_string(GPU2D.Win0Coords[2]);
    status += "-";
    status += std::to_string(GPU2D.Win0Coords[3]);
    status += " active ";
    status += FormatHex(GPU2D.Win0Active, 2);
    status += "; Win1 x";
    status += std::to_string(GPU2D.Win1Coords[0]);
    status += "-";
    status += std::to_string(GPU2D.Win1Coords[1]);
    status += " y";
    status += std::to_string(GPU2D.Win1Coords[2]);
    status += "-";
    status += std::to_string(GPU2D.Win1Coords[3]);
    status += " active ";
    status += FormatHex(GPU2D.Win1Active, 2);

    status += "\n  master brightness: ";
    status += FormatHex(masterBright, 4);
    status += " mode ";
    status += std::to_string((masterBright >> 14) & 0x3u);
    status += " factor ";
    status += std::to_string(std::min<u32>(masterBright & 0x1Fu, 16u));
    status += "\n  capture: enabled ";
    status += yesNo(GPU.CaptureEnable);
    status += "; CAPCNT ";
    status += FormatHex(capCnt, 8);
    status += "; dst mode ";
    status += std::to_string(capDstMode);
    status += "; srcA ";
    status += std::to_string(capSrcA);
    status += "; srcB ";
    status += std::to_string(capSrcB);
    status += "; dst bank/off ";
    status += std::to_string(capDstBank);
    status += "/";
    status += std::to_string(capDstOffset);
    status += "; size ";
    status += std::to_string(capSize);
    status += "\n  screen routing: swap ";
    status += yesNo(GPU.ScreenSwap);
    status += "; this engine final bottom ";
    status += yesNo(Parent.IsEngineRoutedToFinalBottom(GPU2D.Num));
}

void GLRenderer2D::AppendWholeSceneBitmapFMVTrace(std::string& status) const
{
    auto yesNo = [](bool value) { return value ? "yes" : "no"; };
    auto appendMask = [&status](u32 mask)
    {
        status += FormatHex(mask, 1);
    };
    auto appendRange = [&status](u32 start, u32 size)
    {
        if (start == 0xFFFFFFFF || size == 0xFFFFFFFF)
        {
            status += "none";
            return;
        }

        status += FormatHex(start, 6);
        status += "+";
        status += FormatHex(size, 6);
    };
    auto appendEventMaskList = [&status](const char* label,
                                         const int* lines,
                                         const u8* masks,
                                         u32 count,
                                         u32 overflow)
    {
        status += "\n    ";
        status += label;
        status += ": ";
        if (!count)
        {
            status += "none";
            return;
        }

        const u32 shown = std::min<u32>(count, kWholeSceneDebugRangeRecordLimit);
        for (u32 i = 0; i < shown; i++)
        {
            if (i)
                status += ", ";
            status += "L";
            status += std::to_string(lines[i]);
            status += "=";
            status += FormatHex(masks[i], 1);
        }
        if (overflow)
        {
            status += ", +";
            status += std::to_string(overflow);
            status += " more";
        }
    };
    auto appendLayerRows = [&status](const int firstRows[4], const int lastRows[4])
    {
        bool any = false;
        for (int layer = 0; layer < 4; layer++)
        {
            if (firstRows[layer] < 0 || lastRows[layer] <= firstRows[layer])
                continue;

            if (any)
                status += ", ";
            status += "BG";
            status += std::to_string(layer);
            status += ":";
            status += std::to_string(firstRows[layer]);
            status += "-";
            status += std::to_string(lastRows[layer]);
            any = true;
        }
        if (!any)
            status += "none";
    };
    auto appendFrameTrace = [&](const char* label, const WholeSceneUpdateDebugTrace& trace)
    {
        status += "\n  ";
        status += label;
        status += ":";
        status += "\n    layer dirty events: ";
        status += std::to_string(trace.LayerDirtyEvents);
        status += "; mask ";
        appendMask(trace.LayerDirtyMask);
        appendEventMaskList("layer dirty lines", trace.LayerDirtyLine,
                            trace.LayerDirtyEventMask,
                            trace.LayerDirtyEvents,
                            trace.LayerDirtyOverflow);
        status += "\n    state dirty events: ";
        status += std::to_string(trace.StateDirtyEvents);
        status += "; reason ";
        appendMask(trace.StateDirtyReasonMask);
        status += "; DISPCNT diff ";
        status += FormatHex(trace.StateDirtyDispCntDiff, 8);
        status += "; layer diff ";
        appendMask(trace.StateDirtyLayerEnableDiff);
        status += "; BGCNT diffs";
        for (int layer = 0; layer < 4; layer++)
        {
            status += " BG";
            status += std::to_string(layer);
            status += "=";
            status += FormatHex(trace.StateDirtyBGCntDiff[layer], 4);
        }
        status += "; misc ";
        appendMask(trace.StateDirtyMiscDiffMask);
        status += "\n    full-frame unsafe events: ";
        status += std::to_string(trace.FullFrameUnsafeEvents);
        status += "; reason ";
        appendMask(trace.FullFrameUnsafeReasonMask);
        status += "; lines ";
        if (trace.FullFrameUnsafeFirstLine >= 0)
        {
            status += std::to_string(trace.FullFrameUnsafeFirstLine);
            status += "-";
            status += std::to_string(trace.FullFrameUnsafeLastLine);
        }
        else
            status += "none";
        status += "; layer mask ";
        appendMask(trace.FullFrameUnsafeLayerMask);
        status += "; DISPCNT diff ";
        status += FormatHex(trace.FullFrameUnsafeDispCntDiff, 8);
        status += "; layer diff ";
        appendMask(trace.FullFrameUnsafeLayerEnableDiff);
        status += "; BGCNT diffs";
        for (int layer = 0; layer < 4; layer++)
        {
            status += " BG";
            status += std::to_string(layer);
            status += "=";
            status += FormatHex(trace.FullFrameUnsafeBGCntDiff[layer], 4);
        }
        status += "; misc ";
        appendMask(trace.FullFrameUnsafeMiscDiffMask);
        status += "\n    dirty reasons: register ";
        appendMask(trace.RegisterLayerDirtyMask);
        status += ", VRAM ";
        appendMask(trace.VRAMLayerDirtyMask);
        status += ", palette ";
        appendMask(trace.PaletteLayerDirtyMask);
        status += ", deferred ";
        appendMask(trace.DeferredLayerDirtyMask);
        status += ", inactive/covered deferred ";
        appendMask(trace.InactiveDeferredLayerDirtyMask);
        status += "\n    bitmap visibility masks: covered ";
        appendMask(trace.CoveredBitmapMask);
        status += ", contributing ";
        appendMask(trace.ContributingLayerMask);
        status += ", visible dirty ";
        appendMask(trace.VisibleBitmapDirtyMask);
        status += ", visible VRAM dirty ";
        appendMask(trace.VisibleBitmapVRAMDirtyMask);
        status += "\n    visible bitmap dirty rows: ";
        if (trace.VisibleBitmapDirtyFirstRow >= 0)
        {
            status += std::to_string(trace.VisibleBitmapDirtyFirstRow);
            status += "-";
            status += std::to_string(trace.VisibleBitmapDirtyLastRow);
        }
        else
            status += "none";
        status += "; per layer ";
        appendLayerRows(trace.VisibleBitmapLayerFirstRow, trace.VisibleBitmapLayerLastRow);
        status += "; row-limited prerender ";
        appendMask(trace.VisibleBitmapRowLimitedPrerenderMask);
        status += " ";
        appendLayerRows(trace.VisibleBitmapRowLimitedFirstRow, trace.VisibleBitmapRowLimitedLastRow);
        status += "; covered dirty deferred ";
        appendMask(trace.VisibleBitmapCoveredDirtyDeferredMask);
        status += "; before/current-line ";
        appendMask(trace.VisibleBitmapDirtyBeforeLineMask);
        status += "; after/current-line ";
        appendMask(trace.VisibleBitmapDirtyAfterLineMask);
        status += "; crosses/current-line ";
        appendMask(trace.VisibleBitmapDirtyCrossesLineMask);

        status += "\n    BG upload calls: ";
        status += std::to_string(trace.BGUploadCalls);
        status += "; ranges ";
        status += std::to_string(trace.BGUploadRangeCount);
        status += "; VRAM texture rows ";
        status += std::to_string(trace.BGUploadRows);
        if (trace.BGUploadRangeCount)
        {
            status += "; row span ";
            status += std::to_string(trace.BGUploadFirstRow);
            status += "-";
            status += std::to_string(trace.BGUploadLastRow);
        }

        status += "\n    BG upload ranges: ";
        if (!trace.BGUploadRangeCount)
            status += "none";
        else
        {
            const u32 shown = std::min<u32>(trace.BGUploadRangeCount, kWholeSceneDebugRangeRecordLimit);
            for (u32 i = 0; i < shown; i++)
            {
                if (i)
                    status += ", ";
                status += "L";
                status += std::to_string(trace.BGUploadLine[i]);
                status += ":";
                status += std::to_string(trace.BGUploadStartRow[i]);
                status += "-";
                status += std::to_string(trace.BGUploadEndRow[i]);
            }
            if (trace.BGUploadRangeOverflow)
            {
                status += ", +";
                status += std::to_string(trace.BGUploadRangeOverflow);
                status += " more";
            }
        }

        status += "\n    layer prerender calls: ";
        status += std::to_string(trace.LayerPrerenderCalls);
        status += "; mask ";
        appendMask(trace.LayerPrerenderMask);
        status += "; visible bitmap mask ";
        appendMask(trace.LayerPrerenderBitmapMask);
        appendEventMaskList("layer prerender lines", trace.LayerPrerenderLine,
                            trace.LayerPrerenderEventMask,
                            trace.LayerPrerenderCalls,
                            trace.LayerPrerenderOverflow);

        status += "\n    partial composite ranges: ";
        if (!trace.PartialCompositeRangeCount)
            status += "none";
        else
        {
            const u32 shown = std::min<u32>(trace.PartialCompositeRangeCount, kWholeSceneDebugRangeRecordLimit);
            for (u32 i = 0; i < shown; i++)
            {
                if (i)
                    status += ", ";
                status += std::to_string(trace.PartialCompositeStart[i]);
                status += "-";
                status += std::to_string(trace.PartialCompositeEnd[i]);
            }
            if (trace.PartialCompositeRangeOverflow)
            {
                status += ", +";
                status += std::to_string(trace.PartialCompositeRangeOverflow);
                status += " more";
            }
        }
    };

    status += "\n\nBitmap/FMV source trace:";
    status += "\n  visible bitmap BG mask: ";
    appendMask(VisibleBitmapBGLayerMask());
    status += "; streaming-bitmap candidate: ";
    status += yesNo(IsWholeSceneStreamingBitmapFragmentationCandidate());
    status += "; deferred prerender mask: ";
    appendMask(DeferredLayerPrerenderDirty);

    for (int layer = 0; layer < 4; layer++)
    {
        const auto& cfg = LayerConfig.uBGConfig[layer];
        const bool enabled = (LayerEnable & (1 << layer)) != 0;
        const bool bitmapLike = IsBitmapLikeBGLayer(layer);
        if (!enabled && !bitmapLike)
            continue;

        status += "\n  BG";
        status += std::to_string(layer);
        status += ": enabled ";
        status += yesNo(enabled);
        status += "; type ";
        status += BGLayerTypeName(cfg.Type);
        status += " (";
        status += std::to_string(cfg.Type);
        status += ")";
        status += "; size ";
        status += std::to_string(cfg.Size[0]);
        status += "x";
        status += std::to_string(cfg.Size[1]);
        status += "; full-screen bitmap ";
        status += yesNo(IsFullScreenBitmapBGLayer(layer));
        status += "; capture-backed ";
        status += yesNo(cfg.Type >= 7);
        status += "; BGCNT ";
        status += FormatHex(BGCnt[layer], 4);
        status += "; tile/map ";
        status += FormatHex(cfg.TileOffset, 6);
        status += "/";
        status += FormatHex(cfg.MapOffset, 6);
        status += "; VRAM ranges tile ";
        appendRange(BGVRAMRange[layer][0], BGVRAMRange[layer][1]);
        status += " map ";
        appendRange(BGVRAMRange[layer][2], BGVRAMRange[layer][3]);
    }

    appendFrameTrace("current frame update trace", WholeSceneCurrentUpdateDebugTrace);
    appendFrameTrace("previous frame update trace", WholeScenePreviousUpdateDebugTrace);
}

void GLRenderer2D::AppendWholeSceneTextureStatsTrace(std::string& status) const
{
    if (WholeSceneTrace.StrictAffineCandidateValid)
    {
        status += "\n\nStrict affine candidate trace:";
        status += FormatTextureContentStats("StrictAffineCandidateTex", StrictAffineCandidateTex);
        if (WholeSceneTrace.StrictAffineNativeReferenceValid)
            status += FormatTextureContentStats("NativeOutputTex", NativeOutputTex);
        return;
    }

    if (PreparedPresentation.Path != WholeSceneRenderPath::FinalNativeUpscale &&
        PreparedPresentation.Path != WholeSceneRenderPath::OverlayOperatorUpscale &&
        PreparedPresentation.Path != WholeSceneRenderPath::ConservativeHybridUpscale)
        return;

    status += "\n\n3D content trace:";
    status += FormatTextureContentStats("Parent.OutputTex3D", Parent.OutputTex3D);
    if (PreparedPresentation.Native3DResolveValid)
    {
        status += FormatTextureContentStats("NativeDirect3DTex", NativeDirect3DTex);
        status += FormatTextureContentStats("NativeDirect3DSemanticsTex", NativeDirect3DSemanticsTex);
        status += FormatTextureContentStats("NativeDirect3DCompositorTex", NativeDirect3DCompositorTex);
    }
    if (PreparedPresentation.NativeExactFinalValid)
        status += FormatTextureContentStats("NativeExactFinalTex", NativeExactFinalTex);
    if (WholeSceneTrace.OverlayTrueFinalValid)
        status += FormatTextureContentStats("NativeOverlayTrueFinalTex", NativeOverlayTrueFinalTex);
    if (PreparedPresentation.Path == WholeSceneRenderPath::ConservativeHybridUpscale)
    {
        status += FormatTextureContentStats("HybridForegroundTex", HybridForegroundTex);
        if (WholeSceneScaleHybridForeground2DBase)
            status += FormatTextureContentStats("Hybrid2DBaseTex", Hybrid2DBaseTex);
        if (WholeSceneScaleHybridCleanLegacyCandidate)
            status += FormatTextureContentStats("HybridLegacyCandidateTex", HybridLegacyCandidateTex);
        status += FormatTextureContentStats("HybridNativeFallbackTex", HybridNativeFallbackTex);
    }
}

std::string GLRenderer2D::DescribeWholeSceneScaleState(WholeScene2DDebugReadContext* context) const
{
    if (!context)
        return BuildWholeSceneScaleStateDescription();

    auto& status = context->EngineStatus[GPU2D.Num];
    if (!status)
        status = BuildWholeSceneScaleStateDescription();
    return *status;
}

std::string GLRenderer2D::BuildWholeSceneScaleStateDescription() const
{
    auto withCoreTrace = [this](std::string status)
    {
        AppendWholeSceneRenderTrace(status);
        AppendWholeSceneDisplayStateTrace(status);
        AppendWholeSceneBitmapFMVTrace(status);
        return status;
    };

    if (!WholeSceneScaleRequested)
        return withCoreTrace("Whole-scene 2D scaling is disabled.");

    switch (WholeSceneScaleState)
    {
    case WholeSceneScaleEligibility::ScreenUnavailable:
        return withCoreTrace("The selected screen is currently unavailable for whole-scene 2D scaling.");
    case WholeSceneScaleEligibility::EngineANotSupportedYet:
        return withCoreTrace("The main 2D engine path is not supported for this debug view yet.");
    case WholeSceneScaleEligibility::MainEngineVRAMDisplay:
        return withCoreTrace("Main-engine VRAM display mode bypasses the whole-scene 2D path.");
    case WholeSceneScaleEligibility::MainEngineDisplayFIFO:
        return withCoreTrace("Display FIFO mode bypasses the whole-scene 2D path.");
    case WholeSceneScaleEligibility::CaptureActive:
        return withCoreTrace("Active display capture bypasses the whole-scene 2D path.");
    case WholeSceneScaleEligibility::CaptureBackedBG:
        return withCoreTrace("Capture-backed BG layers bypass the whole-scene 2D path.");
    case WholeSceneScaleEligibility::CaptureBackedOBJ:
        return withCoreTrace("Capture-backed OBJ layers bypass the whole-scene 2D path.");
    case WholeSceneScaleEligibility::UnsupportedDisplayMode:
        return withCoreTrace("The current display mode bypasses the whole-scene 2D path.");
    case WholeSceneScaleEligibility::Eligible:
    {
        std::string status = "Whole-scene 2D scaling is active.";
        AppendWholeSceneModeStatus(status);
        AppendWholeSceneRenderTrace(status);
        AppendWholeSceneDisplayStateTrace(status);
        AppendWholeSceneBitmapFMVTrace(status);
        AppendWholeSceneTextureStatsTrace(status);
        return status;
    }
    }

    return withCoreTrace("Whole-scene 2D scaling state is unknown.");
}

bool GLRenderer2D::ReadWholeSceneDebugView(WholeScene2DDebugView view,
                                           int& width,
                                           int& height,
                                           std::vector<u32>& rgba,
                                           std::string* status,
                                           WholeScene2DDebugReadContext* context) const
{
    width = 0;
    height = 0;
    rgba.clear();

    GLuint texture = 0;
    GLenum textureTarget = GL_TEXTURE_2D;
    int textureLayer = -1;
    GLuint stackRoleMetaTexture = 0;
    GLuint stackRole3DTexture = 0;
    GLuint stackRole3DColorTexture = 0;
    GLuint stackRoleTopColorTexture = 0;
    bool stackRole3DUsesSemantics = false;
    bool stackRoleUpscaled = false;
    bool decodeMeta = false;
    bool decode3DStackRole = false;
    bool decodeCoverage = false;
    bool decodeBGMeta = false;
    bool decodeOBJFlags = false;
    bool decodeOBJCoverage = false;
    bool decodeAlphaCoverage = false;
    bool decodeSandwichProbe = false;
    bool decodeStrictAffineDownsampleDifference = false;
    bool decodeStrictAffineSourceRGBA = false;
    bool decodeStrictAffineOBJColor = false;
    bool decodeStrictAffineOBJCoverage = false;
    int sandwichProbeMode = 0;
    bool useTextureLevelSize = false;
    int logicalWidth = 0;
    int logicalHeight = 0;
    int logicalX = 0;
    int logicalY = 0;
    int selectedAffineOBJ = -1;
    int nativeLayerDebugLayer = -1;

    switch (view)
    {
    case WholeScene2DDebugView::NativeFinal:
        texture = NativeOutputTex;
        width = 256;
        height = 192;
        break;
    case WholeScene2DDebugView::NativeExactFinal:
        if (!PreparedPresentation.NativeExactFinalValid)
        {
            if (status)
                *status = "The exact native final texture was not generated by the current whole-scene mode this frame.";
            return false;
        }
        texture = NativeExactFinalTex;
        width = 256;
        height = 192;
        break;
    case WholeScene2DDebugView::Native3DResolve:
        if (GPU2D.Num != 0)
        {
            if (status)
                *status = "Native 3D resolve is only available for the main screen (A).";
            return false;
        }
        if (!PreparedPresentation.Native3DResolveValid)
        {
            if (status)
                *status = "The native 3D resolve texture was not generated this frame. It is only used when high-resolution 3D is resolved before final-native or overlay compositing.";
            return false;
        }
        texture = NativeDirect3DTex;
        width = 256;
        height = 192;
        break;
    case WholeScene2DDebugView::Native3DSemantics:
        if (GPU2D.Num != 0)
        {
            if (status)
                *status = "Native 3D semantics are only available for the main screen (A).";
            return false;
        }
        if (!PreparedPresentation.Native3DSemanticsValid)
        {
            if (status)
                *status = "The native 3D semantics texture was not generated this frame. It is only used when high-resolution 3D is resolved before final-native or overlay compositing.";
            return false;
        }
        texture = NativeDirect3DSemanticsTex;
        width = 256;
        height = 192;
        break;
    case WholeScene2DDebugView::FinalNative3DInput:
        if (GPU2D.Num != 0)
        {
            if (status)
                *status = "Final-native 3D input is only available for the main screen (A).";
            return false;
        }
        switch (WholeSceneTrace.Native3DSource)
        {
        case WholeSceneNative3DSource::NativeRendered:
            texture = Parent.OutputTex3D;
            useTextureLevelSize = true;
            break;
        case WholeSceneNative3DSource::HighResResolved:
            texture = NativeDirect3DCompositorTex;
            width = 256;
            height = 192;
            break;
        case WholeSceneNative3DSource::None:
        default:
            if (status)
                *status = "No native-stage 3D input was generated by the current whole-scene mode this frame.";
            return false;
        }
        break;
    case WholeScene2DDebugView::NativeTopColor:
        texture = NativeTopColorTex;
        width = 256;
        height = 192;
        break;
    case WholeScene2DDebugView::NativeSecondColor:
        texture = NativeSecondColorTex;
        width = 256;
        height = 192;
        break;
    case WholeScene2DDebugView::NativeMeta:
        texture = NativeMetaTex;
        width = 256;
        height = 192;
        decodeMeta = true;
        break;
    case WholeScene2DDebugView::NativeBG0Color:
    case WholeScene2DDebugView::NativeBG1Color:
    case WholeScene2DDebugView::NativeBG2Color:
    case WholeScene2DDebugView::NativeBG3Color:
    case WholeScene2DDebugView::NativeOBJColor:
    case WholeScene2DDebugView::NativeOBJFlags:
    case WholeScene2DDebugView::NativeOBJCoverage:
    {
        nativeLayerDebugLayer = NativeLayerDebugIndex(view);
        texture = NativeLayerDebugTex;
        width = 256;
        height = 192;
        decodeOBJFlags = view == WholeScene2DDebugView::NativeOBJFlags;
        break;
    }
    case WholeScene2DDebugView::Native3DStackRole:
        if (GPU2D.Num != 0)
        {
            if (status)
                *status = "Native 3D stack role is only meaningful for the main screen (A).";
            return false;
        }
        texture = NativeMetaTex;
        if (PreparedPresentation.Native3DSemanticsValid)
        {
            stackRole3DTexture = NativeDirect3DSemanticsTex;
            stackRole3DColorTexture = NativeDirect3DCompositorTex;
            stackRole3DUsesSemantics = true;
        }
        else if (PreparedPresentation.Native3DResolveValid)
        {
            stackRole3DTexture = NativeDirect3DTex;
            stackRole3DColorTexture = NativeDirect3DCompositorTex;
        }
        else
        {
            stackRole3DTexture = Parent.OutputTex3D;
            stackRole3DColorTexture = Parent.OutputTex3D;
        }
        stackRoleTopColorTexture = NativeTopColorTex;
        width = 256;
        height = 192;
        decode3DStackRole = true;
        break;
    case WholeScene2DDebugView::Upscaled3DStackRole:
        if (GPU2D.Num != 0)
        {
            if (status)
                *status = "Upscaled 3D stack role is only meaningful for the main screen (A).";
            return false;
        }
        texture = UpscaledMetaTex;
        stackRoleMetaTexture = NativeMetaTex;
        stackRole3DTexture = Parent.OutputTex3D;
        stackRole3DColorTexture = Parent.OutputTex3D;
        stackRoleTopColorTexture = NativeTopColorTex;
        width = ScreenW;
        height = ScreenH;
        decode3DStackRole = true;
        stackRoleUpscaled = true;
        break;
    case WholeScene2DDebugView::UpscaledTopColor:
        texture = UpscaledTopColorTex;
        width = ScreenW;
        height = ScreenH;
        break;
    case WholeScene2DDebugView::UpscaledSecondColor:
        texture = UpscaledSecondColorTex;
        width = ScreenW;
        height = ScreenH;
        break;
    case WholeScene2DDebugView::UpscaledMeta:
        texture = UpscaledMetaTex;
        width = ScreenW;
        height = ScreenH;
        decodeMeta = true;
        break;
    case WholeScene2DDebugView::UpscaledCoverage:
        texture = UpscaledCoverageTex;
        width = ScreenW;
        height = ScreenH;
        decodeCoverage = true;
        break;
    case WholeScene2DDebugView::HighResBG0Color:
    case WholeScene2DDebugView::HighResBG1Color:
    case WholeScene2DDebugView::HighResBG2Color:
    case WholeScene2DDebugView::HighResBG3Color:
    {
        int bg = HighResDebugBGIndex(view);
        texture = BGLayerTex[bg];
        useTextureLevelSize = true;
        logicalWidth = LayerConfig.uBGConfig[bg].Size[0];
        logicalHeight = LayerConfig.uBGConfig[bg].Size[1];
        break;
    }
    case WholeScene2DDebugView::HighResBG0Meta:
    case WholeScene2DDebugView::HighResBG1Meta:
    case WholeScene2DDebugView::HighResBG2Meta:
    case WholeScene2DDebugView::HighResBG3Meta:
    {
        int bg = HighResDebugBGIndex(view);
        texture = BGLayerMetaTex[bg];
        useTextureLevelSize = true;
        logicalWidth = LayerConfig.uBGConfig[bg].Size[0];
        logicalHeight = LayerConfig.uBGConfig[bg].Size[1];
        decodeBGMeta = true;
        break;
    }
    case WholeScene2DDebugView::HighResOBJColor:
        texture = NativeOBJLayerTex;
        textureTarget = GL_TEXTURE_2D_ARRAY;
        textureLayer = 0;
        width = 256;
        height = 192;
        break;
    case WholeScene2DDebugView::HighResOBJFlags:
        texture = NativeOBJLayerTex;
        textureTarget = GL_TEXTURE_2D_ARRAY;
        textureLayer = 1;
        width = 256;
        height = 192;
        decodeOBJFlags = true;
        break;
    case WholeScene2DDebugView::HighResOBJCoverage:
        texture = NativeOBJLayerTex;
        textureTarget = GL_TEXTURE_2D_ARRAY;
        textureLayer = 0;
        width = 256;
        height = 192;
        decodeAlphaCoverage = true;
        break;
    case WholeScene2DDebugView::StrictAffineCandidate:
        if (!WholeSceneTrace.StrictAffineCandidateValid)
        {
            if (status)
                *status = "The strict affine candidate was not generated for this frame.";
            return false;
        }
        texture = StrictAffineCandidateTex;
        width = ScreenW;
        height = ScreenH;
        break;
    case WholeScene2DDebugView::StrictAffineNativeReference:
        if (!WholeSceneTrace.StrictAffineNativeReferenceValid)
        {
            if (status)
                *status = "The independent native reference was not generated for this frame.";
            return false;
        }
        texture = NativeOutputTex;
        width = 256;
        height = 192;
        break;
    case WholeScene2DDebugView::StrictAffineDownsampleDifference:
        if (!WholeSceneTrace.StrictAffineCandidateValid ||
            !WholeSceneTrace.StrictAffineNativeReferenceValid)
        {
            if (status)
                *status = "The strict affine candidate and independent native reference were not both generated for this frame.";
            return false;
        }
        texture = StrictAffineCandidateTex;
        width = ScreenW;
        height = ScreenH;
        decodeStrictAffineDownsampleDifference = true;
        break;
    case WholeScene2DDebugView::StrictAffineEnhancedBG2Source:
    case WholeScene2DDebugView::StrictAffineEnhancedBG3Source:
    {
        const int bg = view == WholeScene2DDebugView::StrictAffineEnhancedBG2Source
            ? 2
            : 3;
        const auto& source = LayerConfig.uBGConfig[bg];
        // Display the mode that produced this source. Companion text BGs can
        // use ordinary scaling independently of the affine-source setting.
        const StrictAffineSourceEnhancementDecision sourceEnhancement =
            static_cast<StrictAffineSourceEnhancementDecision>(EnhancedBGLayerSourceEnhancement[bg]);
        const int sourceScale = sourceEnhancement ==
                StrictAffineSourceEnhancementDecision::Spline36Inline
            ? CachedArtworkSourceScale(ScaleFactor)
            : StrictAffineCachedSourceScale(sourceEnhancement, ScaleFactor);
        const bool backdropPrecomposed =
            (WholeSceneTrace.StrictAffineConstantBackdropCompositeBGMask &
             (1u << bg)) != 0;
        const u32 backdropColor = backdropPrecomposed
            ? (bg == 2
                ? WholeSceneTrace.StrictAffineBG2UnderlayBackdropColor
                : WholeSceneTrace.StrictAffineBG3UnderlayBackdropColor)
            : 0;
        const bool valid =
            WholeSceneTrace.StrictAffineCandidateValid &&
            (LayerEnable & (1u << bg)) != 0 &&
            source.Type <= 3 &&
            sourceScale > 1 &&
            IsEnhancedBGLayerCurrent(bg, sourceScale,
                static_cast<u32>(WholeSceneScaleAlgorithm),
                backdropPrecomposed, backdropColor, sourceEnhancement);
        if (!valid)
        {
            if (status)
                *status = "The current frame has no valid enhanced source product for this BG. The view requires the strict affine path, source enhancement, and Spline36, ArtCNN, CuNNy, NNEDI3 or xBRZ. Spline36's debug reconstruction is generated only while auxiliary debug views are active.";
            return false;
        }
        texture = EnhancedBGLayerTex[bg];
        useTextureLevelSize = true;
        decodeStrictAffineSourceRGBA = true;
        break;
    }
    case WholeScene2DDebugView::StrictAffineAssembledOBJSourceAtlas:
        if (!OpaqueOBJAssemblyTex || !WholeSceneExecutionTrace.OrderedOpaqueAssemblyCount)
        {
            if (status) *status = "No current compatible normal-source assembly.";
            return false;
        }
        texture = OpaqueOBJAssemblyTex;
        useTextureLevelSize = true;
        decodeStrictAffineSourceRGBA = true;
        break;
    case WholeScene2DDebugView::NativeOBJSourceAtlas:
        texture = SpriteTex;
        useTextureLevelSize = true;
        decodeStrictAffineSourceRGBA = true;
        break;
    case WholeScene2DDebugView::StrictAffineEnhancedOBJSourceAtlas:
        if (!WholeSceneTrace.StrictAffineCandidateValid || !EnhancedSpriteTex ||
            (EnhancedOBJSourceValidMask[0] == 0 && EnhancedOBJSourceValidMask[1] == 0))
        {
            if (status) *status = "No current enhanced affine sprite source atlas is available.";
            return false;
        }
        texture = EnhancedSpriteTex;
        useTextureLevelSize = true;
        decodeStrictAffineSourceRGBA = true;
        break;
    case WholeScene2DDebugView::StrictAffineEnhancedOBJSource:
    {
        if (!WholeSceneTrace.StrictAffineCandidateValid)
        {
            if (status)
                *status = "No cached enhanced affine-OBJ source was generated for the current strict-affine frame.";
            return false;
        }

        for (int sprite = 0; sprite < NumSprites; sprite++)
        {
            const auto& source = SpriteConfig.uOAM[sprite];
            if (source.Rotscale == static_cast<u32>(-1) ||
                source.Type >= 3 ||
                IsOrdinaryEquivalentAffineSprite(sprite))
                continue;
            if (!IsEnhancedOBJSourceValid(sprite,
                                          BuildEnhancedOBJSourceKey(sprite)))
                continue;
            selectedAffineOBJ = sprite;
            break;
        }
        if (selectedAffineOBJ < 0)
        {
            if (status)
                *status = "No active strict-path affine OBJ has a valid cached source product. This view requires ArtCNN, CuNNy, NNEDI3 or xBRZ affine source enhancement.";
            return false;
        }

        const auto& source = SpriteConfig.uOAM[selectedAffineOBJ];
        const int sourceScale = static_cast<int>(EnhancedSpriteSourceScale);
        texture = EnhancedSpriteTex;
        useTextureLevelSize = true;
        logicalX = (selectedAffineOBJ & 0xF) * 64 * sourceScale;
        logicalY = (selectedAffineOBJ >> 4) * 64 * sourceScale;
        logicalX += EnhancedOBJSourceRegions[selectedAffineOBJ][0] * sourceScale;
        logicalY += EnhancedOBJSourceRegions[selectedAffineOBJ][1] * sourceScale;
        logicalWidth = source.Size[0] * sourceScale;
        logicalHeight = source.Size[1] * sourceScale;
        decodeStrictAffineSourceRGBA = true;
        break;
    }
    case WholeScene2DDebugView::StrictAffineTransformedOBJColor:
        if (!WholeSceneTrace.StrictAffineCandidateValid ||
            (!WholeSceneTrace.StrictAffineOrdinaryOBJNativeStack &&
             !WholeSceneTrace.StrictAffineResolvedOBJMergeExecuted))
        {
            if (status)
                *status = "The separated transformed affine-OBJ layer was not generated for the current frame.";
            return false;
        }
        texture = StrictAffineOBJLayerTex;
        textureTarget = GL_TEXTURE_2D_ARRAY;
        textureLayer = 0;
        width = ScreenW;
        height = ScreenH;
        decodeStrictAffineOBJColor = true;
        break;
    case WholeScene2DDebugView::StrictAffineTransformedOBJCoverage:
        if (!WholeSceneTrace.StrictAffineCandidateValid ||
            (!WholeSceneTrace.StrictAffineOrdinaryOBJNativeStack &&
             !WholeSceneTrace.StrictAffineResolvedOBJMergeExecuted))
        {
            if (status)
                *status = "The separated transformed affine-OBJ layer was not generated for the current frame.";
            return false;
        }
        texture = StrictAffineOBJLayerTex;
        textureTarget = GL_TEXTURE_2D_ARRAY;
        textureLayer = 2;
        width = ScreenW;
        height = ScreenH;
        decodeStrictAffineOBJCoverage = true;
        break;
    case WholeScene2DDebugView::StrictAffineOrdinaryOBJBand0Color:
    case WholeScene2DDebugView::StrictAffineOrdinaryOBJBand0Coverage:
        if (!OrdinaryOBJBandProductsValid ||
            OrdinaryOBJBandProducts.Summary.BandCount <= 0)
        {
            if (status)
                *status = "No full-frame, normal-mode ordered ordinary-OBJ band product was generated for the current frame.";
            return false;
        }
        texture = OrdinaryOBJBandLayerTex;
        textureTarget = GL_TEXTURE_2D_ARRAY;
        textureLayer =
            view == WholeScene2DDebugView::StrictAffineOrdinaryOBJBand0Color
                ? 0 : 2;
        width = 256;
        height = 192;
        decodeOBJCoverage =
            view == WholeScene2DDebugView::StrictAffineOrdinaryOBJBand0Coverage;
        break;
    case WholeScene2DDebugView::StrictAffineOrdinaryOBJBand0Scaled:
        if (!OrdinaryOBJBandScaledProductsValid ||
            OrdinaryOBJBandProducts.Summary.BandCount <= 0)
        {
            if (status)
                *status = "No selected-scaler ordered ordinary-OBJ band product was generated for the current frame.";
            return false;
        }
        texture = OrdinaryOBJBandScaledTex;
        textureTarget = GL_TEXTURE_2D_ARRAY;
        textureLayer = 0;
        width = static_cast<int>(OrdinaryOBJBandScaledWidth);
        height = static_cast<int>(OrdinaryOBJBandScaledHeight);
        break;
    case WholeScene2DDebugView::StrictAffineOverlapSemantic:
    case WholeScene2DDebugView::StrictAffineOverlapUnderlay:
    case WholeScene2DDebugView::StrictAffineOverlapDecisions:
    case WholeScene2DDebugView::StrictAffineOverlapSubpixelColor:
    case WholeScene2DDebugView::StrictAffineOverlapSubpixelFlags:
    case WholeScene2DDebugView::StrictAffineOverlapSubpixelCoverage:
    {
        if (!WholeSceneDebugProducts.AffineOverlap)
        {
            if (status)
                *status = "No full-frame immediate-compositor localized 2x overlap snapshot was produced this frame. Ordered/native-stack paths and partial passes are not represented.";
            return false;
        }
        const int index = static_cast<int>(view) -
            static_cast<int>(WholeScene2DDebugView::StrictAffineOverlapSemantic);
        texture = index < 3 ? AffineOverlapDebugTex : AffineOverlapInputDebugTex;
        textureTarget = GL_TEXTURE_2D_ARRAY;
        textureLayer = index % 3;
        width = AffineOverlapDebugWidth * (index < 3 ? 1 : 2);
        height = AffineOverlapDebugHeight * (index < 3 ? 1 : 2);
        break;
    }
    case WholeScene2DDebugView::StrictAffineResolvedOrdinaryOBJ:
        if (!ResolvedOrdinaryOBJValid ||
            !WholeSceneTrace.StrictAffineResolvedOBJOrdinaryProductReady)
        {
            if (status)
                *status = "No unified ordinary-OBJ reconstruction was generated for the current frame.";
            return false;
        }
        texture = ResolvedOrdinaryOBJTex;
        width = static_cast<int>(ResolvedOrdinaryOBJWidth);
        height = static_cast<int>(ResolvedOrdinaryOBJHeight);
        break;
    case WholeScene2DDebugView::Direct3D:
        if (GPU2D.Num != 0)
        {
            if (status)
                *status = "Direct 3D is only composited through the main screen (A).";
            return false;
        }
        texture = Parent.OutputTex3D;
        useTextureLevelSize = true;
        break;
    case WholeScene2DDebugView::OverlayOperatorColor:
        texture = UpscaledExactFinalTex;
        width = ScreenW;
        height = ScreenH;
        break;
    case WholeScene2DDebugView::OverlayUnderlayWeight:
        texture = UpscaledOverlayUnderlayWeightTex;
        width = ScreenW;
        height = ScreenH;
        break;
    case WholeScene2DDebugView::OverlayReconstructedNative:
        texture = NativeOverlayReconstructedTex;
        width = 256;
        height = 192;
        break;
    case WholeScene2DDebugView::OverlayReconstructionError:
        texture = NativeOverlayErrorTex;
        width = 256;
        height = 192;
        break;
    case WholeScene2DDebugView::OverlayValidityConfidence:
        texture = NativeOverlayConfidenceTex;
        width = 256;
        height = 192;
        break;
    case WholeScene2DDebugView::OverlayOwnershipReason:
        texture = UpscaledOverlayOwnershipTex;
        width = ScreenW;
        height = ScreenH;
        break;
    case WholeScene2DDebugView::HybridSelector:
        if ((PreparedPresentation.Path != WholeSceneRenderPath::ConservativeHybridUpscale ||
             !WholeScenePlan.Selector.EffectiveConservativeHybrid) &&
            PreparedPresentation.Path != WholeSceneRenderPath::StrictAffineHighRes)
        {
            if (status)
                *status = "Selector debug requires an active conservative hybrid selector or strict high-resolution affine mode.";
            return false;
        }
        texture = HybridSelectorTex;
        width = ScreenW;
        height = ScreenH;
        break;
    case WholeScene2DDebugView::HybridCoverageMiss:
        if (PreparedPresentation.Path != WholeSceneRenderPath::ConservativeHybridUpscale ||
            !WholeScenePlan.Selector.EffectiveConservativeHybrid)
        {
            if (status)
                *status = "Hybrid coverage miss debug requires an active conservative hybrid selector.";
            return false;
        }
        texture = HybridCoverageMissTex;
        width = ScreenW;
        height = ScreenH;
        break;
    case WholeScene2DDebugView::HybridForegroundAlpha:
        if ((PreparedPresentation.Path != WholeSceneRenderPath::ConservativeHybridUpscale ||
             !WholeScenePlan.Selector.EffectiveConservativeHybrid) &&
            PreparedPresentation.Path != WholeSceneRenderPath::StrictAffineHighRes)
        {
            if (status)
                *status = "Foreground/coverage debug requires an active conservative hybrid selector or strict high-resolution affine mode.";
            return false;
        }
        texture = HybridForegroundAlphaTex;
        width = ScreenW;
        height = ScreenH;
        break;
    case WholeScene2DDebugView::HybridFinalSource:
        if (PreparedPresentation.Path != WholeSceneRenderPath::ConservativeHybridUpscale ||
            !WholeScenePlan.Selector.EffectiveConservativeHybrid)
        {
            if (status)
                *status = "Hybrid final source debug requires an active conservative hybrid selector.";
            return false;
        }
        texture = HybridFinalSourceTex;
        width = ScreenW;
        height = ScreenH;
        break;
    case WholeScene2DDebugView::SandwichLower2D:
    case WholeScene2DDebugView::SandwichUpper2D:
    case WholeScene2DDebugView::SandwichEligibility:
        if (GPU2D.Num != 0)
        {
            if (status)
                *status = "Sandwich probe debug is only meaningful for the main screen (A).";
            return false;
        }
        texture = UpscaledMetaTex;
        width = ScreenW;
        height = ScreenH;
        decodeSandwichProbe = true;
        sandwichProbeMode = (view == WholeScene2DDebugView::SandwichUpper2D) ? 1 :
                            (view == WholeScene2DDebugView::SandwichEligibility) ? 2 : 0;
        break;
    case WholeScene2DDebugView::OverlayEnhancedUnderlay:
        if (GPU2D.Num != 0)
        {
            if (status)
                *status = "The enhanced underlay is only available for the main screen (A).";
            return false;
        }
        texture = Parent.OutputTex3D;
        useTextureLevelSize = true;
        break;
    case WholeScene2DDebugView::OverlayTrueNativeFinal:
        if (!WholeSceneTrace.OverlayTrueFinalValid)
        {
            if (status)
                *status = "The overlay true native final texture was not generated this frame.";
            return false;
        }
        texture = NativeOverlayTrueFinalTex;
        width = 256;
        height = 192;
        break;
    case WholeScene2DDebugView::OverlayFinalResult:
        texture = OutputTex;
        width = ScreenW;
        height = ScreenH;
        break;
    case WholeScene2DDebugView::FinalTop:
    case WholeScene2DDebugView::FinalBottom:
    case WholeScene2DDebugView::MainVRAMDisplayRaw:
        if (status)
            *status = "Final physical and main VRAM display views are read after the GL final pass.";
        return false;
    }

    const bool requiresWholeScene = view != WholeScene2DDebugView::Direct3D;
    const bool highResDebugView = IsHighResDebugView(view);
    const bool nativeLayerDebugView = IsNativeLayerDebugView(view);
    const bool overlayDebugView = IsOverlayDebugView(view);
    if (requiresWholeScene && !CanUseWholeSceneScalePath())
    {
        if (status)
            *status = DescribeWholeSceneScaleState(context);
        return false;
    }

    if (highResDebugView && !CanUseWholeSceneHighResPath())
    {
        if (status)
            *status = "High-resolution compositor debug views require high-resolution compositor mode.";
        return false;
    }

    if (overlayDebugView && !CanUseWholeSceneOverlayOperatorPath())
    {
        if (status)
            *status = "Overlay operator debug views require presentation overlay upscale mode.";
        return false;
    }

    if (IsAuxiliaryWholeSceneDebugView(view) &&
        !WholeSceneDebugViewsActive.load(std::memory_order_relaxed))
    {
        if (status)
            *status = "This auxiliary debug view is generated only while the whole-scene debug dialog is active.";
        return false;
    }

    bool diagnosticProduced = true;
    switch (view)
    {
    case WholeScene2DDebugView::OverlayReconstructedNative:
    case WholeScene2DDebugView::OverlayReconstructionError:
    case WholeScene2DDebugView::OverlayValidityConfidence:
        diagnosticProduced = WholeSceneDebugProducts.OverlayNative;
        break;
    case WholeScene2DDebugView::OverlayUnderlayWeight:
    case WholeScene2DDebugView::OverlayOwnershipReason:
        diagnosticProduced = WholeSceneDebugProducts.OverlayScaled;
        break;
    case WholeScene2DDebugView::HybridSelector:
        diagnosticProduced = WholeSceneDebugProducts.HybridSelector;
        break;
    case WholeScene2DDebugView::HybridCoverageMiss:
        diagnosticProduced = WholeSceneDebugProducts.HybridCoverageMiss;
        break;
    case WholeScene2DDebugView::HybridForegroundAlpha:
        diagnosticProduced = WholeSceneDebugProducts.HybridForegroundAlpha;
        break;
    case WholeScene2DDebugView::HybridFinalSource:
        diagnosticProduced = WholeSceneDebugProducts.HybridFinalSource;
        break;
    default:
        break;
    }
    if (!diagnosticProduced)
    {
        if (status)
            *status = "This diagnostic was not generated in full for the current frame; "
                      "the selected rendering path may not produce it, or capture/settings "
                      "changed since the last frame.";
        return false;
    }

    if (!highResDebugView && requiresWholeScene && CanUseWholeSceneHighResPath())
    {
        if (status)
            *status = "High-resolution compositor mode does not generate native-stack/upscaled debug textures.";
        return false;
    }

    if (nativeLayerDebugLayer >= 0)
        RenderNativeLayerDebugView(nativeLayerDebugLayer);

    if (!texture)
    {
        if (status)
            *status = "The selected debug texture is not currently available.";
        return false;
    }

    GLint prevActiveTexture = GL_TEXTURE0;
    GLint prevTextureBinding2D = 0;
    GLint prevTextureBinding2DArray = 0;
    GLint prevPackAlignment = 4;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTexture);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTextureBinding2D);
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &prevTextureBinding2DArray);
    glGetIntegerv(GL_PACK_ALIGNMENT, &prevPackAlignment);

    glBindTexture(textureTarget, texture);

    auto restoreReadbackState = [&]()
    {
        glPixelStorei(GL_PACK_ALIGNMENT, prevPackAlignment);
        glBindTexture(GL_TEXTURE_2D, prevTextureBinding2D);
        glBindTexture(GL_TEXTURE_2D_ARRAY, prevTextureBinding2DArray);
        glActiveTexture(prevActiveTexture);
    };

    GLint textureWidth = 0;
    GLint textureHeight = 0;
    GLint textureDepth = 1;
    glGetTexLevelParameteriv(textureTarget, 0, GL_TEXTURE_WIDTH, &textureWidth);
    glGetTexLevelParameteriv(textureTarget, 0, GL_TEXTURE_HEIGHT, &textureHeight);
    if (textureTarget == GL_TEXTURE_2D_ARRAY)
        glGetTexLevelParameteriv(textureTarget, 0, GL_TEXTURE_DEPTH, &textureDepth);
    if (textureWidth <= 0 || textureHeight <= 0)
    {
        restoreReadbackState();

        if (status)
            *status = "The selected debug texture is not readable in the current GL context.";
        return false;
    }

    if (useTextureLevelSize)
    {
        width = textureWidth;
        height = textureHeight;
    }
    else if (width > textureWidth || height > textureHeight)
    {
        restoreReadbackState();

        if (status)
            *status = "The selected debug texture is smaller than the expected debug view.";
        return false;
    }

    if (width <= 0 || height <= 0)
    {
        restoreReadbackState();

        if (status)
            *status = "The selected debug texture has no readable image.";
        return false;
    }

    if (textureTarget == GL_TEXTURE_2D_ARRAY &&
        (textureDepth <= 0 || textureLayer < 0 || textureLayer >= textureDepth))
    {
        restoreReadbackState();

        if (status)
            *status = "The selected debug array layer is outside the readable texture depth.";
        return false;
    }

    rgba.resize(width * height);

    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    if (!OpenGL::ClearErrors())
    {
        restoreReadbackState();

        if (status)
            *status = "Failed to clear stale OpenGL errors before debug readback.";
        return false;
    }
    if (textureTarget == GL_TEXTURE_2D_ARRAY)
    {
        // A view consumes one layer. Reading the entire array for every view
        // multiplied transfers and temporary memory by the array depth.
        GLint previousReadFB = 0;
        GLuint readFB = 0;
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previousReadFB);
        glGenFramebuffers(1, &readFB);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, readFB);
        glFramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                  texture, 0, textureLayer);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        const bool complete = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        if (complete)
            glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        glBindFramebuffer(GL_READ_FRAMEBUFFER, previousReadFB);
        glDeleteFramebuffers(1, &readFB);
        if (!complete)
        {
            restoreReadbackState();
            if (status) *status = "The selected debug array layer is not framebuffer-readable.";
            return false;
        }
    }
    else
        glGetTexImage(textureTarget, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    const GLenum readbackError = glGetError();
    if (readbackError != GL_NO_ERROR)
    {
        restoreReadbackState();

        if (status)
        {
            char buffer[96];
            std::snprintf(buffer, sizeof(buffer),
                          "Failed to read the selected debug texture (GL error 0x%04X).",
                          static_cast<unsigned int>(readbackError));
            *status = buffer;
        }
        return false;
    }

    std::vector<u32> stackRole3DRGBA;
    int stackRole3DWidth = 0;
    int stackRole3DHeight = 0;
    std::vector<u32> stackRole3DColorRGBA;
    int stackRole3DColorWidth = 0;
    int stackRole3DColorHeight = 0;
    std::vector<u32> stackRoleTopColorRGBA;
    int stackRoleTopColorWidth = 0;
    int stackRoleTopColorHeight = 0;
    std::vector<u32> stackRoleMetaRGBA;
    int stackRoleMetaWidth = 0;
    int stackRoleMetaHeight = 0;
    std::vector<u32> sandwichTopRGBA;
    std::vector<u32> sandwich2DBaseRGBA;
    std::vector<u32> sandwichNativeMetaRGBA;
    std::vector<u32> sandwichDirect3DRGBA;
    std::vector<u32> strictAffineNativeRGBA;
    int sandwich2DBaseWidth = 0;
    int sandwich2DBaseHeight = 0;
    int sandwichNativeMetaWidth = 0;
    int sandwichNativeMetaHeight = 0;
    int sandwichDirect3DWidth = 0;
    int sandwichDirect3DHeight = 0;
    int strictAffineNativeWidth = 0;
    int strictAffineNativeHeight = 0;

    auto readTexture2D = [](GLuint sourceTexture,
                            std::vector<u32>& outRGBA,
                            int& outWidth,
                            int& outHeight) -> bool
    {
        outRGBA.clear();
        outWidth = 0;
        outHeight = 0;
        if (!sourceTexture)
            return false;

        glBindTexture(GL_TEXTURE_2D, sourceTexture);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &outWidth);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &outHeight);
        if (outWidth <= 0 || outHeight <= 0)
            return false;

        outRGBA.resize(outWidth * outHeight);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, outRGBA.data());
        return true;
    };

    if (decodeSandwichProbe)
    {
        int sandwichTopWidth = 0;
        int sandwichTopHeight = 0;
        readTexture2D(UpscaledTopColorTex, sandwichTopRGBA, sandwichTopWidth, sandwichTopHeight);
        readTexture2D(Hybrid2DBaseTex, sandwich2DBaseRGBA, sandwich2DBaseWidth, sandwich2DBaseHeight);
        readTexture2D(NativeMetaTex, sandwichNativeMetaRGBA, sandwichNativeMetaWidth, sandwichNativeMetaHeight);
        readTexture2D(Parent.OutputTex3D, sandwichDirect3DRGBA, sandwichDirect3DWidth, sandwichDirect3DHeight);

        if (sandwichTopWidth != width || sandwichTopHeight != height)
            sandwichTopRGBA.clear();
        if (sandwich2DBaseWidth != width || sandwich2DBaseHeight != height)
            sandwich2DBaseRGBA.clear();
    }

    if (decodeStrictAffineDownsampleDifference)
        readTexture2D(NativeOutputTex,
                      strictAffineNativeRGBA,
                      strictAffineNativeWidth,
                      strictAffineNativeHeight);

    if (decode3DStackRole && stackRoleMetaTexture)
    {
        glBindTexture(GL_TEXTURE_2D, stackRoleMetaTexture);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &stackRoleMetaWidth);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &stackRoleMetaHeight);
        if (stackRoleMetaWidth > 0 && stackRoleMetaHeight > 0)
        {
            stackRoleMetaRGBA.resize(stackRoleMetaWidth * stackRoleMetaHeight);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, stackRoleMetaRGBA.data());
        }
    }
    if (decode3DStackRole && stackRole3DColorTexture)
    {
        glBindTexture(GL_TEXTURE_2D, stackRole3DColorTexture);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &stackRole3DColorWidth);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &stackRole3DColorHeight);
        if (stackRole3DColorWidth > 0 && stackRole3DColorHeight > 0)
        {
            stackRole3DColorRGBA.resize(stackRole3DColorWidth * stackRole3DColorHeight);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, stackRole3DColorRGBA.data());
        }
    }
    if (decode3DStackRole && stackRoleTopColorTexture)
    {
        glBindTexture(GL_TEXTURE_2D, stackRoleTopColorTexture);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &stackRoleTopColorWidth);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &stackRoleTopColorHeight);
        if (stackRoleTopColorWidth > 0 && stackRoleTopColorHeight > 0)
        {
            stackRoleTopColorRGBA.resize(stackRoleTopColorWidth * stackRoleTopColorHeight);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, stackRoleTopColorRGBA.data());
        }
    }
    if (decode3DStackRole && stackRole3DTexture)
    {
        glBindTexture(GL_TEXTURE_2D, stackRole3DTexture);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &stackRole3DWidth);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &stackRole3DHeight);
        if (stackRole3DWidth > 0 && stackRole3DHeight > 0)
        {
            stackRole3DRGBA.resize(stackRole3DWidth * stackRole3DHeight);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, stackRole3DRGBA.data());
        }
    }

    restoreReadbackState();

    if (decodeStrictAffineDownsampleDifference)
    {
        if (strictAffineNativeWidth != 256 || strictAffineNativeHeight != 192 ||
            width % 256 != 0 || height % 192 != 0 ||
            width / 256 != height / 192)
        {
            if (status)
                *status = "Strict affine paired comparison requires integer, equal-axis scaling and a 256x192 native reference.";
            return false;
        }

        const int comparisonScale = width / 256;
        std::vector<u32> difference(256 * 192);
        for (int nativeY = 0; nativeY < 192; nativeY++)
        {
            for (int nativeX = 0; nativeX < 256; nativeX++)
            {
                unsigned int sums[3] = {};
                for (int dy = 0; dy < comparisonScale; dy++)
                {
                    for (int dx = 0; dx < comparisonScale; dx++)
                    {
                        const u32 pixel = rgba[
                            (nativeY * comparisonScale + dy) * width +
                            nativeX * comparisonScale + dx];
                        const u8* channel = reinterpret_cast<const u8*>(&pixel);
                        sums[0] += channel[0];
                        sums[1] += channel[1];
                        sums[2] += channel[2];
                    }
                }

                const unsigned int samples =
                    static_cast<unsigned int>(comparisonScale * comparisonScale);
                const u8* native = reinterpret_cast<const u8*>(
                    &strictAffineNativeRGBA[nativeY * 256 + nativeX]);
                u8* out = reinterpret_cast<u8*>(
                    &difference[nativeY * 256 + nativeX]);
                for (int channel = 0; channel < 3; channel++)
                {
                    const int downsampled =
                        static_cast<int>((sums[channel] + samples / 2) / samples);
                    out[channel] = static_cast<u8>(
                        std::abs(downsampled - native[channel]));
                }
                out[3] = 255;
            }
        }
        rgba = std::move(difference);
        width = 256;
        height = 192;
    }

    if (logicalWidth > 0 && logicalHeight > 0 &&
        logicalX >= 0 && logicalY >= 0 &&
        logicalX + logicalWidth <= width &&
        logicalY + logicalHeight <= height &&
        (logicalX != 0 || logicalY != 0 ||
         logicalWidth != width || logicalHeight != height))
    {
        std::vector<u32> cropped(logicalWidth * logicalHeight);
        for (int y = 0; y < logicalHeight; y++)
            std::copy_n(rgba.begin() + (logicalY + y) * width + logicalX,
                        logicalWidth,
                        cropped.begin() + y * logicalWidth);

        rgba = std::move(cropped);
        width = logicalWidth;
        height = logicalHeight;
    }

    if (decodeStrictAffineSourceRGBA)
    {
        if (view == WholeScene2DDebugView::NativeOBJSourceAtlas ||
            view == WholeScene2DDebugView::StrictAffineEnhancedOBJSourceAtlas)
        {
            // The GPU atlas retains unused storage. Hide it only in the debug
            // readback so stale slots cannot be mistaken for current sources.
            const bool enhanced =
                view == WholeScene2DDebugView::StrictAffineEnhancedOBJSourceAtlas;
            const int sourceScale = enhanced ? static_cast<int>(EnhancedSpriteSourceScale) : 1;
            const int slotSize = 64 * sourceScale;
            for (int slot = 0; slot < 128; slot++)
            {
                int sourceWidth = 0, sourceHeight = 0;
                if (slot < NumSprites && SpriteConfig.uOAM[slot].Type < 3 &&
                    (!enhanced || IsEnhancedOBJSourceValid(slot, BuildEnhancedOBJSourceKey(slot))))
                {
                    sourceWidth = SpriteConfig.uOAM[slot].Size[0];
                    sourceHeight = SpriteConfig.uOAM[slot].Size[1];
                    // Connected members each store the complete joined source,
                    // including the neighboring member's reconstruction context.
                    if (enhanced && EnhancedOBJSourceRegions[slot][2] > 0)
                    {
                        sourceWidth = EnhancedOBJSourceRegions[slot][2];
                        sourceHeight = EnhancedOBJSourceRegions[slot][3];
                    }
                }
                sourceWidth = std::clamp(sourceWidth, 0, 64) * sourceScale;
                sourceHeight = std::clamp(sourceHeight, 0, 64) * sourceScale;
                const int x0 = (slot & 15) * slotSize;
                const int y0 = (slot >> 4) * slotSize;
                for (int y = y0; y < std::min(y0 + slotSize, height); y++)
                {
                    const int firstUnusedX = x0 + (y - y0 < sourceHeight ? sourceWidth : 0);
                    const int endX = std::min(x0 + slotSize, width);
                    if (firstUnusedX < endX)
                        std::fill(rgba.begin() + y * width + firstUnusedX,
                                  rgba.begin() + y * width + endX, 0u);
                }
            }
        }
        std::vector<u32> rgbAndAlpha(width * 2 * height);
        for (int y = 0; y < height; y++)
        {
            for (int x = 0; x < width; x++)
            {
                const u32 sourcePixel = rgba[y * width + x];
                const u8* source = reinterpret_cast<const u8*>(&sourcePixel);

                u32& rgbPixel = rgbAndAlpha[y * width * 2 + x];
                u8* rgb = reinterpret_cast<u8*>(&rgbPixel);
                rgb[0] = source[0];
                rgb[1] = source[1];
                rgb[2] = source[2];
                rgb[3] = 255;

                u32& alphaPixel = rgbAndAlpha[y * width * 2 + width + x];
                u8* alpha = reinterpret_cast<u8*>(&alphaPixel);
                alpha[0] = source[3];
                alpha[1] = source[3];
                alpha[2] = source[3];
                alpha[3] = 255;
            }
        }
        rgba = std::move(rgbAndAlpha);
        width *= 2;
    }

    if (decodeStrictAffineOBJColor)
    {
        for (u32& pixel : rgba)
            reinterpret_cast<u8*>(&pixel)[3] = 255;
    }

    if (decodeAlphaCoverage)
    {
        for (u32& pixel : rgba)
        {
            u8* chan = reinterpret_cast<u8*>(&pixel);
            const u8 coverage = chan[3];
            chan[0] = coverage;
            chan[1] = coverage;
            chan[2] = coverage;
            chan[3] = 255;
        }
    }
    else if (decodeOBJCoverage)
    {
        for (u32& pixel : rgba)
        {
            u8* chan = reinterpret_cast<u8*>(&pixel);
            const u8 coverage = chan[0];
            chan[0] = coverage;
            chan[1] = coverage;
            chan[2] = coverage;
            chan[3] = 255;
        }
    }
    else if (decodeStrictAffineOBJCoverage)
    {
        for (u32& pixel : rgba)
        {
            u8* chan = reinterpret_cast<u8*>(&pixel);
            const u8 sourceCoverage = chan[0];
            const u8 affinePresence = chan[1] ? 255 : 0;
            chan[0] = sourceCoverage;
            chan[1] = affinePresence;
            chan[2] = 0;
            chan[3] = 255;
        }
    }
    else if (decodeOBJFlags)
    {
        for (u32& pixel : rgba)
        {
            u8* chan = reinterpret_cast<u8*>(&pixel);
            const u8 mode = chan[0];
            const u8 mosaic = chan[1];
            const u8 objWindow = chan[2];
            const u8 priority = chan[3];
            chan[0] = mode == 1 ? 255 : (mode == 2 ? 180 : 0);
            chan[1] = mosaic ? 255 : static_cast<u8>(priority * 64);
            chan[2] = objWindow ? 255 : static_cast<u8>((3 - std::min<int>(priority, 3)) * 64);
            chan[3] = 255;
        }
    }
    else if (decodeBGMeta)
    {
        for (u32& pixel : rgba)
        {
            u8* chan = reinterpret_cast<u8*>(&pixel);
            const int sourceType = chan[0];
            const int sourceID = chan[1] | (chan[2] << 8) | (chan[3] << 16);
            const DebugRGB color = BGMetaDebugColorCPU(sourceType, sourceID);
            chan[0] = color.r;
            chan[1] = color.g;
            chan[2] = color.b;
            chan[3] = 255;
        }
    }
    else if (decodeCoverage)
    {
        for(u32& pixel:rgba)pixel=DecodeNativeLayerCoverage(pixel);
    }
    else if (decodeSandwichProbe)
    {
        if (sandwichNativeMetaRGBA.empty() || sandwichDirect3DRGBA.empty())
        {
            if (status)
                *status = "Sandwich probe inputs were not available for this frame.";
            return false;
        }

        if (sandwichProbeMode == 0 && sandwich2DBaseRGBA.empty())
        {
            if (status)
                *status = "Sandwich lower 2D candidate requires the hybrid foreground-boundary 2D base texture.";
            return false;
        }

        if (sandwichProbeMode == 1 && sandwichTopRGBA.empty())
        {
            if (status)
                *status = "Sandwich upper 2D candidate requires the upscaled top 2D texture.";
            return false;
        }

        const int direct3DPrio = (LayerEnable & (1 << 0)) ? (BGCnt[0] & 0x3) : -1;
        const bool direct3DDisplayEnabled = !GPU2D.Num && ((DispCnt & (1u << 3)) != 0) && (direct3DPrio >= 0);
        const int direct3DMask = 1 << 0;
        const int blendEffect = (BlendCnt >> 6) & 0x3;

        int countEligibleForeground = 0;
        int countEligibleUpper2D = 0;
        int countNoDirect3D = 0;
        int countDirect3DAbsent = 0;
        int countHidden = 0;
        int countNativeEffect = 0;
        int countEffectBlocked = 0;

        auto nativeMetaAt = [&](int x, int y) -> u32
        {
            const int sampleX = std::min<int>(
                sandwichNativeMetaWidth - 1,
                std::max<int>(0, (x * sandwichNativeMetaWidth) / std::max<int>(width, 1)));
            const int sampleY = std::min<int>(
                sandwichNativeMetaHeight - 1,
                std::max<int>(0, (y * sandwichNativeMetaHeight) / std::max<int>(height, 1)));
            return sandwichNativeMetaRGBA[sampleY * sandwichNativeMetaWidth + sampleX];
        };

        auto direct3DPresentAt = [&](int x, int y) -> bool
        {
            const int line = std::min<int>(191, std::max<int>(0, (y * 192) / std::max<int>(height, 1)));
            const int direct3DScale = std::max<int>(1, width / 256);
            const int directX = x + (ScanlineConfig.uScanline[line].BGOffset[0][0] * direct3DScale);
            const int directY = y;
            if (directX < 0 || directX >= width || directY < 0 || directY >= height)
                return false;

            const int sampleX = std::min<int>(
                sandwichDirect3DWidth - 1,
                std::max<int>(0, ((directX * 2 + 1) * sandwichDirect3DWidth) / std::max<int>(width * 2, 1)));
            const int sampleY = std::min<int>(
                sandwichDirect3DHeight - 1,
                std::max<int>(0, ((directY * 2 + 1) * sandwichDirect3DHeight) / std::max<int>(height * 2, 1)));
            const u32 directPixel = sandwichDirect3DRGBA[sampleY * sandwichDirect3DWidth + sampleX];
            const u8* directChan = reinterpret_cast<const u8*>(&directPixel);
            return directChan[3] != 0;
        };

        auto writeDebugColor = [](u32& pixel, DebugRGB color)
        {
            u8* chan = reinterpret_cast<u8*>(&pixel);
            chan[0] = color.r;
            chan[1] = color.g;
            chan[2] = color.b;
            chan[3] = 255;
        };

        auto clearPixel = [](u32& pixel)
        {
            u8* chan = reinterpret_cast<u8*>(&pixel);
            chan[0] = 0;
            chan[1] = 0;
            chan[2] = 0;
            chan[3] = 255;
        };

        for (int y = 0; y < height; y++)
        {
            for (int x = 0; x < width; x++)
            {
                u32& pixel = rgba[y * width + x];
                const u32 metaPixel = nativeMetaAt(x, y);
                const u8* metaChan = reinterpret_cast<const u8*>(&metaPixel);
                const int sourceMask1 = metaChan[0];
                const int sourceMask2 = metaChan[1];
                const int packedInfo = metaChan[2];
                const int packedFlags = metaChan[3];
                const int sourcePrio1 = (packedInfo >> 2) & 0x7;
                const int sourcePrio2 = (packedInfo >> 5) & 0x7;
                const int nativeEffect = (packedFlags >> 2) & 0x7;
                const bool bg0Allowed = (packedFlags & 0x1) != 0;
                const bool blendAllowed = (packedFlags & 0x2) != 0;
                const bool direct3DEnabled = direct3DDisplayEnabled && bg0Allowed;
                const bool direct3DPresent = direct3DEnabled && direct3DPresentAt(x, y);
                const bool direct3DTop = direct3DPresent &&
                    IsInFrontCPU(direct3DPrio, direct3DMask, sourcePrio1, sourceMask1);
                const bool direct3DSecond = direct3DPresent && !direct3DTop &&
                    IsInFrontCPU(direct3DPrio, direct3DMask, sourcePrio2, sourceMask2);

                int stackMask1 = sourceMask1;
                int stackMask2 = sourceMask2;
                int stackSpecialType = packedInfo & 0x3;
                if (direct3DTop)
                {
                    stackMask2 = stackMask1;
                    stackMask1 = direct3DMask;
                    stackSpecialType = 1;
                }
                else if (direct3DSecond)
                {
                    stackMask2 = direct3DMask;
                }

                const DebugStackEffectInfo effectInfo = ResolveStackEffectInfoCPU(
                    BlendCnt,
                    blendEffect,
                    blendAllowed,
                    stackSpecialType,
                    stackMask1,
                    stackMask2,
                    {0, 0, 0, 0x1F},
                    EVA,
                    EVB,
                    EVY);
                const bool direct3DEffectAllowed =
                    effectInfo.effect == 0 ||
                    (direct3DTop && (effectInfo.effect == 2 ||
                                     effectInfo.effect == 3 ||
                                     effectInfo.effect == 4));
                const bool eligible =
                    direct3DPresent &&
                    (direct3DTop || direct3DSecond) &&
                    nativeEffect == 0 &&
                    direct3DEffectAllowed;

                if (sandwichProbeMode == 0)
                {
                    if (eligible && direct3DTop)
                        pixel = sandwich2DBaseRGBA[y * width + x];
                    else
                        clearPixel(pixel);
                    continue;
                }

                if (sandwichProbeMode == 1)
                {
                    if (eligible && direct3DSecond)
                        pixel = sandwichTopRGBA[y * width + x];
                    else
                        clearPixel(pixel);
                    continue;
                }

                if (!direct3DEnabled)
                {
                    writeDebugColor(pixel, {70, 70, 70});
                    countNoDirect3D++;
                }
                else if (!direct3DPresent)
                {
                    writeDebugColor(pixel, {24, 64, 160});
                    countDirect3DAbsent++;
                }
                else if (nativeEffect != 0)
                {
                    writeDebugColor(pixel, {255, 220, 0});
                    countNativeEffect++;
                }
                else if (!direct3DEffectAllowed)
                {
                    writeDebugColor(pixel, {255, 128, 0});
                    countEffectBlocked++;
                }
                else if (direct3DTop)
                {
                    writeDebugColor(pixel, {0, 220, 80});
                    countEligibleForeground++;
                }
                else if (direct3DSecond)
                {
                    writeDebugColor(pixel, {0, 220, 255});
                    countEligibleUpper2D++;
                }
                else
                {
                    writeDebugColor(pixel, {120, 0, 200});
                    countHidden++;
                }
            }
        }

        if (status)
        {
            if (sandwichProbeMode == 0)
                *status = "Sandwich lower 2D candidate. Shows the hybrid high-resolution 2D base below foreground Direct3D where the stack looks sandwich-eligible; black means ineligible or no lower candidate.\n";
            else if (sandwichProbeMode == 1)
                *status = "Sandwich upper 2D candidate. Shows the high-resolution 2D color above Direct3D where the stack looks sandwich-eligible; black means no upper 2D candidate or ineligible.\n";
            else
                *status = "Sandwich eligibility mask. Green = Direct3D over lower 2D, cyan = upper 2D over Direct3D, blue = Direct3D absent, purple = hidden/unknown, yellow/orange = native/effect hazard, gray = no Direct3D/window-excluded.\n";

            *status += "Eligibility counts: foreground ";
            *status += std::to_string(countEligibleForeground);
            *status += ", upper-2D-over-3D ";
            *status += std::to_string(countEligibleUpper2D);
            *status += ", Direct3D absent ";
            *status += std::to_string(countDirect3DAbsent);
            *status += ", hidden/unknown ";
            *status += std::to_string(countHidden);
            *status += ", no Direct3D/window-excluded ";
            *status += std::to_string(countNoDirect3D);
            *status += ", native-effect ";
            *status += std::to_string(countNativeEffect);
            *status += ", effect-blocked ";
            *status += std::to_string(countEffectBlocked);
            *status += ".\n";
        }
    }
    else if (decode3DStackRole)
    {
        int countNoDirect3D = 0;
        int countDirect3DFront = 0;
        int count2DAbove3D = 0;
        int countDirect3DHidden = 0;
        int countNativeEffect = 0;
        int countDirect3DEffect = 0;
        int countDirect3DEffectActive = 0;
        int countDirect3DEffectNeutral = 0;
        int countDirect3DEffectUnknown = 0;
        const int direct3DPrio = (LayerEnable & (1 << 0)) ? (BGCnt[0] & 0x3) : -1;
        const bool direct3DDisplayEnabled = !GPU2D.Num && ((DispCnt & (1u << 3)) != 0) && (direct3DPrio >= 0);
        const int direct3DMask = 1 << 0;
        const int blendEffect = (BlendCnt >> 6) & 0x3;
        const int blendTarget1 = BlendCnt & 0x3F;
        const int blendTarget2 = (BlendCnt >> 8) & 0x3F;
        const bool nativeEffectStateActive = (blendEffect == 1)
            ? ((blendTarget1 != 0) && (blendTarget2 != 0))
            : (((blendEffect == 2) || (blendEffect == 3)) && (blendTarget1 != 0));

        auto direct3DTexturePixelAt = [&](const std::vector<u32>& texRGBA,
                                          int texWidth,
                                          int texHeight,
                                          int x,
                                          int y,
                                          u32& sample) -> bool
        {
            if (texRGBA.empty() || texWidth <= 0 || texHeight <= 0)
                return false;

            const int line = std::min<int>(191, std::max<int>(0, (y * 192) / std::max<int>(height, 1)));
            const int direct3DScale = stackRoleUpscaled ? std::max<int>(1, width / 256) : 1;
            const int directX = x + (ScanlineConfig.uScanline[line].BGOffset[0][0] * direct3DScale);
            const int directY = y;
            if (directX < 0 || directX >= width || directY < 0 || directY >= height)
                return false;

            const int sampleX = std::min<int>(texWidth - 1, std::max<int>(0, ((directX * 2 + 1) * texWidth) / std::max<int>(width * 2, 1)));
            const int sampleY = std::min<int>(texHeight - 1, std::max<int>(0, ((directY * 2 + 1) * texHeight) / std::max<int>(height * 2, 1)));
            sample = texRGBA[sampleY * texWidth + sampleX];
            return true;
        };

        auto direct3DPresentAt = [&](int x, int y) -> bool
        {
            if (stackRole3DRGBA.empty() || stackRole3DWidth <= 0 || stackRole3DHeight <= 0)
                return false;

            const int line = std::min<int>(191, std::max<int>(0, (y * 192) / std::max<int>(height, 1)));
            const int direct3DScale = stackRoleUpscaled ? std::max<int>(1, width / 256) : 1;
            const int directX = x + (ScanlineConfig.uScanline[line].BGOffset[0][0] * direct3DScale);
            const int directY = y;
            if (directX < 0 || directX >= width || directY < 0 || directY >= height)
                return false;

            const int x0 = std::min<int>(stackRole3DWidth - 1, std::max<int>(0, (directX * stackRole3DWidth) / width));
            const int y0 = std::min<int>(stackRole3DHeight - 1, std::max<int>(0, (directY * stackRole3DHeight) / height));
            const int x1 = std::min<int>(stackRole3DWidth, std::max<int>(x0 + 1, ((directX + 1) * stackRole3DWidth + width - 1) / width));
            const int y1 = std::min<int>(stackRole3DHeight, std::max<int>(y0 + 1, ((directY + 1) * stackRole3DHeight + height - 1) / height));

            for (int sampleY = y0; sampleY < y1; sampleY++)
            {
                for (int sampleX = x0; sampleX < x1; sampleX++)
                {
                    const u32 sample = stackRole3DRGBA[sampleY * stackRole3DWidth + sampleX];
                    const u8* sampleChan = reinterpret_cast<const u8*>(&sample);
                    const u8 presence = stackRole3DUsesSemantics
                        ? std::max(sampleChan[0], sampleChan[2])
                        : sampleChan[3];
                    if (presence != 0)
                        return true;
                }
            }

            return false;
        };

        auto nativeRoleTexturePixelAt = [&](const std::vector<u32>& texRGBA,
                                            int texWidth,
                                            int texHeight,
                                            int x,
                                            int y,
                                            u32& sample) -> bool
        {
            if (texRGBA.empty() || texWidth <= 0 || texHeight <= 0)
                return false;

            const int sampleX = std::min<int>(
                texWidth - 1,
                std::max<int>(0, (x * texWidth) / std::max<int>(width, 1)));
            const int sampleY = std::min<int>(
                texHeight - 1,
                std::max<int>(0, (y * texHeight) / std::max<int>(height, 1)));
            sample = texRGBA[sampleY * texWidth + sampleX];
            return true;
        };

        auto stackRoleMetaAt = [&](int x, int y) -> u32
        {
            if (!stackRoleUpscaled || stackRoleMetaRGBA.empty() || stackRoleMetaWidth <= 0 || stackRoleMetaHeight <= 0)
                return rgba[y * width + x];

            const int metaX = std::min<int>(
                stackRoleMetaWidth - 1,
                std::max<int>(0, (x * stackRoleMetaWidth) / std::max<int>(width, 1)));
            const int metaY = std::min<int>(
                stackRoleMetaHeight - 1,
                std::max<int>(0, (y * stackRoleMetaHeight) / std::max<int>(height, 1)));
            return stackRoleMetaRGBA[metaY * stackRoleMetaWidth + metaX];
        };

        for (int y = 0; y < height; y++)
        {
            for (int x = 0; x < width; x++)
            {
                u32& pixel = rgba[y * width + x];
                const u32 metaPixel = stackRoleMetaAt(x, y);
                const u8* metaChan = reinterpret_cast<const u8*>(&metaPixel);
                const int sourceMask1 = metaChan[0];
                const int sourceMask2 = metaChan[1];
                const int packedInfo = metaChan[2];
                const int packedFlags = metaChan[3];
                const int sourcePrio1 = (packedInfo >> 2) & 0x7;
                const int sourcePrio2 = (packedInfo >> 5) & 0x7;
                const int nativeEffect = (packedFlags >> 2) & 0x7;
                const bool bg0Allowed = (packedFlags & 0x1) != 0;
                const bool blendAllowed = (packedFlags & 0x2) != 0;
                const bool direct3DEnabled = direct3DDisplayEnabled && bg0Allowed;
                const bool direct3DPresent = direct3DEnabled && direct3DPresentAt(x, y);
                const bool direct3DTop = direct3DPresent &&
                    IsInFrontCPU(direct3DPrio, direct3DMask, sourcePrio1, sourceMask1);
                const bool direct3DSecond = direct3DPresent && !direct3DTop &&
                    IsInFrontCPU(direct3DPrio, direct3DMask, sourcePrio2, sourceMask2);

                if (!direct3DEnabled)
                    countNoDirect3D++;
                else if (direct3DTop)
                    countDirect3DFront++;
                else if (direct3DSecond)
                    count2DAbove3D++;
                else
                    countDirect3DHidden++;

                int stackMask1 = sourceMask1;
                int stackMask2 = sourceMask2;
                int stackSpecialType = packedInfo & 0x3;
                if (direct3DTop)
                {
                    stackMask2 = stackMask1;
                    stackMask1 = direct3DMask;
                    stackSpecialType = 1;
                }
                else if (direct3DSecond)
                {
                    stackMask2 = direct3DMask;
                }

                const DebugStackEffectClass stackEffect = ClassifyStackEffectCPU(
                    BlendCnt,
                    blendEffect,
                    blendAllowed,
                    stackSpecialType,
                    stackMask1,
                    stackMask2,
                    EVY);
                const bool native2DEffect = nativeEffect != 0 || stackEffect == DebugStackEffectClass::Native2D;
                const bool direct3DEffect = stackEffect == DebugStackEffectClass::Direct3D;
                bool direct3DEffectKnown = false;
                bool direct3DEffectNeutral = false;
                if (direct3DEffect)
                {
                    u32 topPixel = 0;
                    u32 secondPixel = 0;
                    u32 direct3DPixel = 0;
                    const bool hasDirect3DColor = direct3DTexturePixelAt(
                        stackRole3DColorRGBA,
                        stackRole3DColorWidth,
                        stackRole3DColorHeight,
                        x,
                        y,
                        direct3DPixel);

                    if (direct3DTop && hasDirect3DColor)
                    {
                        topPixel = direct3DPixel;
                        direct3DEffectKnown = nativeRoleTexturePixelAt(
                            stackRoleTopColorRGBA,
                            stackRoleTopColorWidth,
                            stackRoleTopColorHeight,
                            x,
                            y,
                            secondPixel);
                    }
                    else if (direct3DSecond && hasDirect3DColor)
                    {
                        secondPixel = direct3DPixel;
                        direct3DEffectKnown = nativeRoleTexturePixelAt(
                            stackRoleTopColorRGBA,
                            stackRoleTopColorWidth,
                            stackRoleTopColorHeight,
                            x,
                            y,
                            topPixel);
                    }

                    if (direct3DEffectKnown)
                    {
                        const DebugQuantizedColor topColor = QuantizeDebugColorCPU(topPixel);
                        const DebugQuantizedColor secondColor = QuantizeDebugColorCPU(secondPixel);
                        const DebugStackEffectInfo effectInfo = ResolveStackEffectInfoCPU(
                            BlendCnt,
                            blendEffect,
                            blendAllowed,
                            stackSpecialType,
                            stackMask1,
                            stackMask2,
                            topColor,
                            EVA,
                            EVB,
                            EVY);
                        if (effectInfo.effect != 0)
                        {
                            const DebugQuantizedColor effectColor = ApplyStackEffectCPU(topColor, secondColor, effectInfo);
                            direct3DEffectNeutral = MaxDebugRGBDeltaCPU(effectColor, topColor) <= 1;
                        }
                        else
                        {
                            direct3DEffectKnown = false;
                        }
                    }
                }

                DebugRGB color = {48, 48, 48};
                if (!direct3DEnabled)
                {
                    color = {48, 48, 48};
                }
                else if (direct3DEffect)
                {
                    color = direct3DEffectNeutral ? DebugRGB{160, 80, 0} : DebugRGB{255, 128, 0};
                    countDirect3DEffect++;
                    if (!direct3DEffectKnown)
                        countDirect3DEffectUnknown++;
                    else if (direct3DEffectNeutral)
                        countDirect3DEffectNeutral++;
                    else
                        countDirect3DEffectActive++;
                }
                else if (native2DEffect)
                {
                    color = {255, 220, 0};
                    countNativeEffect++;
                }
                else if (direct3DTop)
                {
                    color = {255, 0, 255};
                }
                else if (direct3DSecond)
                {
                    color = {0, 220, 255};
                }
                else
                {
                    color = {48, 96, 255};
                }

                u8* outChan = reinterpret_cast<u8*>(&pixel);
                outChan[0] = color.r;
                outChan[1] = color.g;
                outChan[2] = color.b;
                outChan[3] = 255;
            }
        }

        if (status)
        {
            *status = stackRoleUpscaled
                ? "Upscaled 3D stack role classification.\n"
                : "Native 3D stack role classification.\n";
            *status += "  magenta: Direct3D foreground\n";
            *status += "  cyan: non-3D 2D above Direct3D\n";
            *status += stackRoleUpscaled
                ? "  blue: Direct3D enabled but absent from this upscaled pixel, hidden below the top two layers, or unknown\n"
                : "  blue: Direct3D enabled but absent from this native pixel, hidden below the top two layers, or unknown\n";
            *status += "  yellow: native 2D special blend/effect region\n";
            *status += "  orange: Direct3D is targeted by a native blend/brightness/special effect and appears active or unknown\n";
            *status += "  dark orange: Direct3D is targeted, but native blend math appears visually neutral\n";
            *status += "  gray: BG0/Direct3D disabled or window-excluded for that native pixel\n";
            if (stackRoleUpscaled)
                *status += "Upscaled view uses native stack metadata per native cell plus high-resolution Direct3D coverage per upscaled pixel.\n";
            *status += "BLDCNT ownership: effect ";
            *status += BlendEffectName(blendEffect);
            *status += "; target1 ";
            *status += FormatHex(blendTarget1, 2);
            *status += "; target2 ";
            *status += FormatHex(blendTarget2, 2);
            *status += "; BG0 target1 ";
            *status += (blendTarget1 & direct3DMask) ? "yes" : "no";
            *status += "; BG0 target2 ";
            *status += (blendTarget2 & direct3DMask) ? "yes" : "no";
            *status += ".\n";
            if (!direct3DDisplayEnabled && nativeEffectStateActive)
            {
                *status += "Pure/non-3D native effect state is active; Direct3D is disabled for this role view, so pixels remain gray.\n";
            }
            *status += "Base role counts before effect coloring: foreground ";
            *status += std::to_string(countDirect3DFront);
            *status += ", 2D-over-3D ";
            *status += std::to_string(count2DAbove3D);
            *status += ", hidden/unknown ";
            *status += std::to_string(countDirect3DHidden);
            *status += ", no Direct3D/window-excluded ";
            *status += std::to_string(countNoDirect3D);
            *status += ".\n";
            *status += "Effect overlay counts: native-effect ";
            *status += std::to_string(countNativeEffect);
            *status += ", Direct3D-effect ";
            *status += std::to_string(countDirect3DEffect);
            *status += " (active/non-neutral ";
            *status += std::to_string(countDirect3DEffectActive);
            *status += ", neutral/no-op ";
            *status += std::to_string(countDirect3DEffectNeutral);
            *status += ", unknown ";
            *status += std::to_string(countDirect3DEffectUnknown);
            *status += ")";
            *status += ".\n";
        }
    }
    else if (decodeMeta)
    {
        for(u32& pixel:rgba)pixel=DecodeNativeLayerMeta(pixel);
    }

    if (status)
    {
        if (view == WholeScene2DDebugView::Direct3D)
            *status = "Direct 3D texture.";
        else if (view == WholeScene2DDebugView::StrictAffineCandidate)
        {
            switch (WholeSceneTrace.StrictAffineSourceEnhancement)
            {
            case StrictAffineSourceEnhancementDecision::Spline36Inline:
                *status = "Strict output-resolution affine candidate with Spline36-filtered affine source reconstruction.";
                break;
            case StrictAffineSourceEnhancementDecision::ArtCNNCachedAffineSources:
                *status = "Strict output-resolution affine candidate sampling an ArtCNN-reconstructed affine source.";
                break;
            case StrictAffineSourceEnhancementDecision::CuNNyCachedAffineSources:
                *status = "Strict output-resolution affine candidate sampling a CuNNy-reconstructed affine source.";
                break;
            case StrictAffineSourceEnhancementDecision::NNEDI3CachedAffineSources:
                *status = "Strict output-resolution affine candidate sampling an NNEDI3-reconstructed affine source.";
                break;
            case StrictAffineSourceEnhancementDecision::XBRZCachedAffineSources:
                *status = "Strict output-resolution affine candidate sampling an xBRZ-reconstructed affine source.";
                break;
            default:
                *status = "Strict output-resolution affine candidate with nearest source-layer sampling.";
                break;
            }
            if (WholeSceneTrace.StrictAffineConstantBackdropCompositeBGMask != 0)
                *status += " Proven constant-backdrop layers were precomposed before reconstruction and retain separate logical-map domain coverage.";
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::StrictAffineNativeReference)
        {
            *status = "Independent native compositor reference for the strict affine paired evaluator.";
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::StrictAffineDownsampleDifference)
        {
            *status = "Absolute RGB difference between the box-downsampled strict affine candidate and the independent native reference. Black is exact; channel brightness is the unamplified byte difference.";
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::StrictAffineEnhancedBG2Source ||
                 view == WholeScene2DDebugView::StrictAffineEnhancedBG3Source)
        {
            const int bg = view == WholeScene2DDebugView::StrictAffineEnhancedBG2Source
                ? 2
                : 3;
            const auto& source = LayerConfig.uBGConfig[bg];
            const int sourceScale = source.Size[0] > 0
                ? static_cast<int>(EnhancedBGLayerWidth[bg]) / source.Size[0]
                : 0;
            const bool spline36 =
                WholeSceneTrace.StrictAffineSourceEnhancement ==
                StrictAffineSourceEnhancementDecision::Spline36Inline;
            *status = (spline36 ? "Spline36 BG" : "Enhanced BG") +
                std::to_string(bg) +
                (spline36
                    ? " logical source debug reconstruction before screen-space sampling ("
                    : " logical source cache before screen-space sampling (") +
                std::to_string(sourceScale) + "x, " +
                std::to_string(width) + "x" + std::to_string(height) + ").";
            *status += " RGB forced opaque is shown on the left; reconstructed alpha is shown on the right.";
            if (spline36)
                *status += " Production evaluates the same kernel inline at affine sample positions; this regular-grid texture is generated only for inspection.";
            if (EnhancedBGLayerBackdropPrecomposed[bg])
                *status += " The proven constant backdrop was precomposed before source reconstruction.";
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::StrictAffineAssembledOBJSourceAtlas)
        {
            *status = "Assembled normal sources: RGB left, alpha right. Each slot is 64 native texels times the cache scale; up to 16 slots per row.\n" +
                OpaqueOBJAssemblyDescription;
        }
        else if (view == WholeScene2DDebugView::NativeOBJSourceAtlas ||
                 view == WholeScene2DDebugView::StrictAffineEnhancedOBJSourceAtlas)
        {
            const int sourceScale = view == WholeScene2DDebugView::NativeOBJSourceAtlas
                ? 1 : static_cast<int>(EnhancedSpriteSourceScale);
            *status = "Current source atlas: RGB left, alpha right; 16 compact slots per row, 64 native texels per slot. Source scale=" +
                std::to_string(sourceScale) + ". Inactive/invalid slots and unused slot areas are shown black; connected enhanced sources retain their full joined context.\n";
            *status += "slot,oam,x,y,width,height,bound_width,bound_height,matrix,pa,pb,pc,pd,mode,type,palette,tile,stride,priority,cache_valid\n";
            for (int sprite = 0; sprite < NumSprites; sprite++)
            {
                const auto& s = SpriteConfig.uOAM[sprite];
                *status += std::to_string(sprite) + "," + std::to_string(SpriteOAMIndex[sprite]);
                auto add = [&](s64 v) { *status += "," + std::to_string(v); };
                add(s.Position[0]); add(s.Position[1]); add(s.Size[0]); add(s.Size[1]);
                add(s.BoundSize[0]); add(s.BoundSize[1]); add(int(s.Rotscale));
                for (int c = 0; c < 4; c++) add(s.Rotscale < 32 ? SpriteConfig.uRotscale[s.Rotscale][c] : 0);
                add(s.OBJMode); add(s.Type); add(s.PalOffset); add(s.TileOffset); add(s.TileStride); add(s.BGPrio);
                add(IsEnhancedOBJSourceValid(sprite, BuildEnhancedOBJSourceKey(sprite)));
                *status += "\n";
            }
        }
        else if (view == WholeScene2DDebugView::StrictAffineEnhancedOBJSource)
        {
            const auto& source = SpriteConfig.uOAM[selectedAffineOBJ];
            *status = "Enhanced affine OBJ source cache before OAM sampling (RGB forced opaque on the left; source alpha on the right): compact slot " +
                std::to_string(selectedAffineOBJ) + ", native size " +
                std::to_string(source.Size[0]) + "x" +
                std::to_string(source.Size[1]) + ", cache scale " +
                std::to_string(EnhancedSpriteSourceScale) + "x, exported size " +
                std::to_string(width) + "x" + std::to_string(height) +
                ". Selection is the first active strict-path affine OBJ in OAM order with a valid cache product.";
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view >= WholeScene2DDebugView::StrictAffineOverlapSemantic &&
                 view <= WholeScene2DDebugView::StrictAffineOverlapSubpixelCoverage)
        {
            *status += "\nImmediate compositor overlap snapshot; input color premultiplied: ";
            *status += WholeSceneDebugProducts.AffineOverlapPremultiplied ? "yes" : "no";
            *status += ". Raw RGBA bytes, including alpha, are preserved. Decision R/G/B/A correspond to GL taps (0,0)/(1,0)/(0,1)/(1,1).";
        }
        else if (view == WholeScene2DDebugView::StrictAffineTransformedOBJColor)
        {
            *status = WholeSceneTrace.StrictAffineResolvedOBJMergeExecuted
                ? "Unified output-resolution OBJ RGB after authoritative all-OBJ winner selection. Ordinary winners use the reconstructed ordinary surface; affine winners retain enhanced affine sampling. Debug alpha is forced opaque so fringe RGB remains visible; use Transformed OBJ coverage for support."
                : "Genuinely transformed affine OBJ RGB after output-resolution OAM sampling, before scene priority composition and masked edge AA. Debug alpha is forced opaque so fringe RGB remains visible; use Transformed OBJ coverage for support.";
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::StrictAffineTransformedOBJCoverage)
        {
            *status = WholeSceneTrace.StrictAffineResolvedOBJMergeExecuted
                ? "Unified OBJ support before final composition: red is presentation coverage, green identifies an affine semantic winner, and blue carries normalized OAM identity. Ordinary winners are therefore red/blue; affine winners add green."
                : "Transformed affine OBJ support before final composition: red is reconstructed source coverage and green is semantic affine presence. Yellow agreement means both are present; red-only or green-only contours expose the exact coverage mismatch.";
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::StrictAffineOrdinaryOBJBand0Color ||
                 view == WholeScene2DDebugView::StrictAffineOrdinaryOBJBand0Coverage)
        {
            const auto& summary = OrdinaryOBJBandProducts.Summary;
            const auto& band = OrdinaryOBJBandProducts.Bands.front();
            *status = view == WholeScene2DDebugView::StrictAffineOrdinaryOBJBand0Color
                ? "Diagnostic native color for assembled ordinary-OBJ band 0."
                : "Diagnostic native source coverage for assembled ordinary-OBJ band 0.";
            *status += " Members: " + std::to_string(band.MemberCount) +
                "; total-priority range " +
                std::to_string(band.MinTotalPriority) + "-" +
                std::to_string(band.MaxTotalPriority) +
                "; recipe bands " + std::to_string(summary.BandCount) +
                "; affine BG mask " + FormatHex(summary.AffineBGMask, 1) +
                "; preserved special OBJ behind " +
                std::to_string(band.PreservedBehindOAMMask[0]) + ":" +
                std::to_string(band.PreservedBehindOAMMask[1]) +
                "; classification hash " +
                std::to_string(summary.ClassificationHash) +
                ". This product is rendered from its member OAM set and " +
                (OrdinaryOBJBandPresentationConsumed
                    ? "is consumed by the bounded ordinary-OBJ-over-affine-BG presentation path."
                    : "is not consumed by final output.");
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::StrictAffineOrdinaryOBJBand0Scaled)
        {
            const auto& summary = OrdinaryOBJBandProducts.Summary;
            const auto& band = OrdinaryOBJBandProducts.Bands.front();
            *status = "Diagnostic selected-scaler reconstruction of assembled ordinary-OBJ band 0. Members: " +
                std::to_string(band.MemberCount) +
                "; total-priority range " +
                std::to_string(band.MinTotalPriority) + "-" +
                std::to_string(band.MaxTotalPriority) +
                "; reconstructed size " + std::to_string(width) + "x" +
                std::to_string(height) +
                "; recipe bands " + std::to_string(summary.BandCount) +
                "; affine BG mask " + FormatHex(summary.AffineBGMask, 1) +
                "; preserved special OBJ behind " +
                std::to_string(band.PreservedBehindOAMMask[0]) + ":" +
                std::to_string(band.PreservedBehindOAMMask[1]) +
                "; classification hash " +
                std::to_string(summary.ClassificationHash) +
                ". Every band member was scaled together; this product " +
                (OrdinaryOBJBandPresentationConsumed
                    ? "is consumed by the bounded ordinary-OBJ-over-affine-BG presentation path."
                    : "is not consumed by final output.");
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::StrictAffineResolvedOrdinaryOBJ)
        {
            *status = "Selected-scaler reconstruction of the complete native OAM-resolved ordinary-OBJ surface used by the unified OBJ merge (" +
                std::to_string(width) + "x" + std::to_string(height) +
                "). All ordinary sprites are resolved together before scaling; authored material/effect metadata remains authoritative in the separate merged OBJ surface.";
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::NativeExactFinal)
        {
            *status = (CompositionMode() == RendererSettings::WholeScene2DScaleMode::OverlayOperatorUpscale)
                ? "Native exact final texture. In presentation overlay upscale mode this is the black-underlay endpoint used as overlay contribution."
                : "Native exact final texture used as the source for postprocessing upscale.";
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::Native3DResolve)
        {
            *status = "Native 3D visual resolve texture generated from high-resolution Direct3D before native final compositing. Alpha carries visual coverage.";
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::Native3DSemantics)
        {
            *status = "Native 3D semantics texture. Red is visual coverage, green is native material alpha, and blue is native presence.";
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::FinalNative3DInput)
        {
            *status = "3D texture used by the native-stage final-native/overlay compositor. In high-res resolved mode, RGB comes from the visual resolve and alpha comes from native 3D semantics.";
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::Native3DStackRole ||
                 view == WholeScene2DDebugView::Upscaled3DStackRole)
        {
            if (!status->empty())
                *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::OverlayTrueNativeFinal)
        {
            *status = "Overlay true native final texture: the native final result with the selected native-stage 3D underlay.";
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::HybridSelector)
        {
            if (PreparedPresentation.Path == WholeSceneRenderPath::StrictAffineHighRes)
            {
                *status = "Strict high-resolution affine semantic selector before later ordered operands and masked output AA. Orange = BG3, blue = BG2, green = BG1, red/orange = BG0, magenta = Direct3D, yellow = OBJ, gray = backdrop. Intermediate colors are the compositor's actual fractional presentation coverage between the selected semantic owner and its immediate underlay.";
                *status += "\n";
                *status += DescribeWholeSceneScaleState(context);
                return true;
            }
            *status = "Hybrid selector debug. Magenta = high-resolution foreground compositor, cyan = overlay assist. Fallback pixels are bright when the overlay operator is visible and dim otherwise: gray = no Direct3D, blue = Direct3D absent from the native cell, yellow = native 2D effect, purple = Direct3D hidden below the top two layers, orange = Direct3D effect-blocked, teal = safe window-excluded 3D fallback, red = unknown fallback.";
            *status += "\n";
            *status += WholeSceneScaleHybridWindowEdgeAssist
                ? "Hybrid window-edge assist is enabled, so teal fallback can become cyan overlay assist when selected by the shader.\n"
                : "Hybrid window-edge assist is disabled, so teal fallback remains true native presentation.\n";
            *status += WholeSceneScaleHybridTarget2AlphaBlendAssist
                ? "Hybrid target2 alpha-blend assist is enabled, so modeled Direct3D-under-2D alpha blends can become cyan overlay assist.\n"
                : "Hybrid target2 alpha-blend assist is disabled, so Direct3D-targeted alpha blends remain native fallback.\n";
            *status += WholeSceneScaleHybridNativeEffectGuard
                ? "Hybrid native-effect guard is enabled, so foreground Direct3D replacement falls back near native 2D special-effect cells.\n"
                : "Hybrid native-effect guard is disabled, so native 2D special-effect neighbors do not block foreground replacement.\n";
            *status += WholeSceneScaleHybridForeground2DBase
                ? "Hybrid foreground boundary 2D base is enabled, so narrow Direct3D-absent fallback halos beside safe foreground Direct3D can use a BG0/Direct3D-excluded high-resolution 2D base.\n"
                : "Hybrid foreground boundary 2D base is disabled, so Direct3D-absent fallback pixels use true native presentation.\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::HybridCoverageMiss)
        {
            *status = "Hybrid coverage miss debug. Red = high-resolution Direct3D coverage exists but the hybrid selector falls back to native presentation. Magenta = selected high-resolution foreground, cyan = overlay assist, and dim fallback colors identify fallback reasons with no high-resolution coverage at that pixel.";
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::HybridForegroundAlpha)
        {
            if (PreparedPresentation.Path == WholeSceneRenderPath::StrictAffineHighRes)
            {
                *status = "Strict high-resolution affine post-MLAA selector coverage for the enhanced text-BG union. White = selected text BG, black = its completed underlay, gray = the actual directional blend weight written across the semantic boundary. Compare with Hybrid selector to distinguish source coverage from post-AA repair.";
                *status += "\n";
                *status += DescribeWholeSceneScaleState(context);
                return true;
            }
            *status = "Hybrid foreground alpha debug. Magenta = selected high-resolution foreground with full Direct3D alpha, yellow/orange = selected foreground with fractional Direct3D alpha, red = selected foreground with zero Direct3D alpha, cyan = overlay assist, and dim blue = non-selected fallback.";
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::HybridFinalSource)
        {
            *status = "Hybrid final source debug. Cyan = overlay operator result, pink = hybrid foreground compositor texture, blue = high-resolution foreground-boundary 2D base, gray = native fallback.";
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (view == WholeScene2DDebugView::SandwichLower2D ||
                 view == WholeScene2DDebugView::SandwichUpper2D ||
                 view == WholeScene2DDebugView::SandwichEligibility)
        {
            if (!status->empty())
                *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (nativeLayerDebugView)
        {
            *status = "Native screen-space layer debug view after scroll/affine, mosaic, window selection, and layer enable checks.";
            *status += "\n";
            *status += DescribeWholeSceneScaleState(context);
        }
        else if (highResDebugView)
            *status = "High-resolution compositor debug texture.";
        else
            *status = DescribeWholeSceneScaleState(context);
    }

    return true;
}

void GLRenderer2D::RenderNativeLayerDebugView(int debugLayer) const
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, NativeLayerDebugFB);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glViewport(0, 0, 256, 192);
    glDisable(GL_SCISSOR_TEST);

    if (ForcedBlank || !UnitEnabled)
    {
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        return;
    }

    glUseProgram(NativePrepassShader);
    glUniform1i(NativePrepassScaleULoc, 1);
    glUniform1i(NativePrepassDebugLayerULoc, debugLayer);

    glBindBufferBase(GL_UNIFORM_BUFFER, 20, LayerConfigUBO);
    glBindBufferBase(GL_UNIFORM_BUFFER, 22, ScanlineConfigUBO);
    glBindBufferBase(GL_UNIFORM_BUFFER, 23, CompositorConfigUBO);

    for (int i = 0; i < 4; i++)
    {
        glActiveTexture(GL_TEXTURE0 + i);
        if ((i == 0) && !GPU2D.Num && (DispCnt & (1<<3)))
            glBindTexture(GL_TEXTURE_2D, BlankColorTex);
        else
            glBindTexture(GL_TEXTURE_2D, BGLayerTex[i]);

        GLint wrapmode = LayerConfig.uBGConfig[i].Clamp ? GL_CLAMP_TO_BORDER : GL_REPEAT;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrapmode);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrapmode);
    }

    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D_ARRAY, NativeOBJLayerTex);

    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D_ARRAY, Parent.CaptureOutput128Tex);

    glActiveTexture(GL_TEXTURE6);
    glBindTexture(GL_TEXTURE_2D_ARRAY, Parent.CaptureOutput256Tex);

    glActiveTexture(GL_TEXTURE7);
    glBindTexture(GL_TEXTURE_2D, MosaicTex);

    glBindBuffer(GL_ARRAY_BUFFER, Parent.RectVtxBuffer);
    glBindVertexArray(Parent.RectVtxArray);
    glDrawArrays(GL_TRIANGLES, 0, 2*3);

    glUniform1i(NativePrepassDebugLayerULoc, -1);
}

void GLRenderer2D::PoisonWholeSceneDebugTexture(GLuint texture, int width, int height, bool forceAlphaOpaque)
{
    if (!texture || width <= 0 || height <= 0)
        return;

    GLint prevActiveTexture = 0;
    GLint prevTextureBinding2D = 0;
    GLint prevPackAlignment = 0;
    GLint prevUnpackAlignment = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTexture);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTextureBinding2D);
    glGetIntegerv(GL_PACK_ALIGNMENT, &prevPackAlignment);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &prevUnpackAlignment);

    std::vector<u8> rgba(width * height * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glBindTexture(GL_TEXTURE_2D, texture);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());

    const int cell = std::max(8, ScaleFactor * 8);
    for (int y = 0; y < height; y++)
    {
        for (int x = 0; x < width; x++)
        {
            const bool checker = (((x / cell) ^ (y / cell)) & 1) != 0;
            const int offset = (y * width + x) * 4;
            rgba[offset + 0] = checker ? 255 : 0;
            rgba[offset + 1] = checker ? 0 : 255;
            rgba[offset + 2] = checker ? 255 : 0;
            if (forceAlphaOpaque)
                rgba[offset + 3] = 255;
        }
    }

    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());

    glPixelStorei(GL_PACK_ALIGNMENT, prevPackAlignment);
    glPixelStorei(GL_UNPACK_ALIGNMENT, prevUnpackAlignment);
    glBindTexture(GL_TEXTURE_2D, prevTextureBinding2D);
    glActiveTexture(prevActiveTexture);
}

namespace
{
struct TextureContentStats
{
    bool Valid = false;
    int Width = 0;
    int Height = 0;
    int AlphaMin = 0;
    int AlphaMax = 0;
    double AlphaAvg = 0.0;
    double AlphaCoveredPct = 0.0;
    double IntraNativeCellDiff = 0.0;
    double NativeEdgeDiff = 0.0;
    u32 RGBHash = 0;
};

// Slow diagnostic readback. Keep this out of normal render paths.
void ReadTextureRGBA8(GLuint texture, int width, int height, std::vector<u8>& rgba)
{
    GLint prevActiveTexture = 0;
    GLint prevTextureBinding2D = 0;
    GLint prevPackAlignment = 0;

    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTexture);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTextureBinding2D);
    glGetIntegerv(GL_PACK_ALIGNMENT, &prevPackAlignment);

    rgba.resize(width * height * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glBindTexture(GL_TEXTURE_2D, texture);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());

    glPixelStorei(GL_PACK_ALIGNMENT, prevPackAlignment);
    glBindTexture(GL_TEXTURE_2D, prevTextureBinding2D);
    glActiveTexture(prevActiveTexture);
}

TextureContentStats ReadTextureContentStats(GLuint texture)
{
    TextureContentStats stats;
    if (!texture)
        return stats;

    GLint prevActiveTexture = 0;
    GLint prevTextureBinding2D = 0;
    GLint prevPackAlignment = 0;

    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTexture);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTextureBinding2D);
    glGetIntegerv(GL_PACK_ALIGNMENT, &prevPackAlignment);

    glBindTexture(GL_TEXTURE_2D, texture);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &stats.Width);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &stats.Height);

    if (stats.Width <= 0 || stats.Height <= 0 || stats.Width > 4096 || stats.Height > 4096)
    {
        glPixelStorei(GL_PACK_ALIGNMENT, prevPackAlignment);
        glBindTexture(GL_TEXTURE_2D, prevTextureBinding2D);
        glActiveTexture(prevActiveTexture);
        return stats;
    }

    std::vector<u8> rgba(stats.Width * stats.Height * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());

    glPixelStorei(GL_PACK_ALIGNMENT, prevPackAlignment);
    glBindTexture(GL_TEXTURE_2D, prevTextureBinding2D);
    glActiveTexture(prevActiveTexture);

    stats.Valid = true;
    stats.AlphaMin = 255;
    stats.AlphaMax = 0;
    u64 alphaSum = 0;
    u64 covered = 0;
    u32 hash = 2166136261u;
    const int pixels = stats.Width * stats.Height;
    for (int i = 0; i < pixels; i++)
    {
        const int offset = i * 4;
        const int alpha = rgba[offset + 3];
        stats.AlphaMin = std::min(stats.AlphaMin, alpha);
        stats.AlphaMax = std::max(stats.AlphaMax, alpha);
        alphaSum += alpha;
        if (alpha > 8)
            covered++;

        hash ^= rgba[offset + 0];
        hash *= 16777619u;
        hash ^= rgba[offset + 1];
        hash *= 16777619u;
        hash ^= rgba[offset + 2];
        hash *= 16777619u;
    }
    stats.RGBHash = hash;
    stats.AlphaAvg = double(alphaSum) / double(std::max(pixels, 1));
    stats.AlphaCoveredPct = (double(covered) * 100.0) / double(std::max(pixels, 1));

    auto rgbDiff = [&](int a, int b)
    {
        const int ao = a * 4;
        const int bo = b * 4;
        return std::abs(int(rgba[ao + 0]) - int(rgba[bo + 0])) +
               std::abs(int(rgba[ao + 1]) - int(rgba[bo + 1])) +
               std::abs(int(rgba[ao + 2]) - int(rgba[bo + 2]));
    };

    u64 nativeEdgeSum = 0;
    u64 nativeEdgeCount = 0;
    for (int y = 0; y < stats.Height; y++)
    {
        for (int x = 0; x < stats.Width; x++)
        {
            const int i = y * stats.Width + x;
            if (x + 1 < stats.Width)
            {
                nativeEdgeSum += rgbDiff(i, i + 1);
                nativeEdgeCount++;
            }
            if (y + 1 < stats.Height)
            {
                nativeEdgeSum += rgbDiff(i, i + stats.Width);
                nativeEdgeCount++;
            }
        }
    }
    stats.NativeEdgeDiff = nativeEdgeCount ? double(nativeEdgeSum) / double(nativeEdgeCount * 3) : 0.0;

    if (stats.Width >= 256 && stats.Height >= 192 && (stats.Width % 256) == 0 && (stats.Height % 192) == 0)
    {
        const int scaleX = stats.Width / 256;
        const int scaleY = stats.Height / 192;
        if (scaleX > 1 || scaleY > 1)
        {
            u64 intraSum = 0;
            u64 intraCount = 0;
            for (int ny = 0; ny < 192; ny++)
            {
                for (int nx = 0; nx < 256; nx++)
                {
                    const int baseX = nx * scaleX;
                    const int baseY = ny * scaleY;
                    for (int y = 0; y < scaleY; y++)
                    {
                        for (int x = 0; x < scaleX; x++)
                        {
                            const int px = baseX + x;
                            const int py = baseY + y;
                            const int i = py * stats.Width + px;
                            if (x + 1 < scaleX)
                            {
                                intraSum += rgbDiff(i, i + 1);
                                intraCount++;
                            }
                            if (y + 1 < scaleY)
                            {
                                intraSum += rgbDiff(i, i + stats.Width);
                                intraCount++;
                            }
                        }
                    }
                }
            }
            stats.IntraNativeCellDiff = intraCount ? double(intraSum) / double(intraCount * 3) : 0.0;
        }
    }

    return stats;
}

std::string FormatTextureContentStats(const char* label, GLuint texture)
{
    TextureContentStats stats = ReadTextureContentStats(texture);
    std::string out = "\n  ";
    out += label;
    out += ": ";
    if (!stats.Valid)
        return out + "unavailable";

    char buffer[256];
    std::snprintf(buffer, sizeof(buffer),
                  "%dx%d, alpha min/max/avg %d/%d/%.1f, alpha covered %.1f%%, RGB hash %08X, edge %.2f, intra-native-cell %.2f",
                  stats.Width,
                  stats.Height,
                  stats.AlphaMin,
                  stats.AlphaMax,
                  stats.AlphaAvg,
                  stats.AlphaCoveredPct,
                  stats.RGBHash,
                  stats.NativeEdgeDiff,
                  stats.IntraNativeCellDiff);
    out += buffer;
    return out;
}
}

}
