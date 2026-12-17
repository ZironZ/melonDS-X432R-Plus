// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "WholeSceneCoordinator.h"
#include "DisplayCaptureLayout.h"
#include "CapturePresentation.h"

#include <algorithm>
#include <utility>

namespace melonDS
{
namespace
{

bool UsesStrictAffineOrdinaryScaling(StrictAffineSourceEnhancementDecision scaling)
{
    using Decision = StrictAffineSourceEnhancementDecision;
    return scaling == Decision::Spline36Inline ||
           scaling == Decision::ArtCNNCachedAffineSources ||
           scaling == Decision::CuNNyCachedAffineSources ||
           scaling == Decision::NNEDI3CachedAffineSources ||
           scaling == Decision::XBRZCachedAffineSources;
}

WholeSceneOutputPlanInputs MakePlanInputs(const WholeScenePlanRangeFacts& range)
{
    WholeSceneOutputPlanInputs inputs = {};
    inputs.YStart = range.YStart;
    inputs.YEnd = range.YEnd;
    inputs.OutputScale = range.OutputScale;
    inputs.RepresentationSourceGeneration = range.SourceGeneration;
    inputs.RepresentationRowEpochIdentity = range.RowEpochIdentity;
    inputs.RequiredChannels = range.RequiredChannels;
    inputs.BlendCnt = range.BlendCnt;
    inputs.EVA = range.EVA;
    inputs.EVB = range.EVB;
    inputs.EVY = range.EVY;
    inputs.SemiTransparentOBJModeMask = range.SemiTransparentOBJModeMask;
    inputs.MasterBrightness = range.MasterBrightness;
    if (range.FrameStartMasterBrightness == range.MasterBrightness)
    {
        inputs.MasterBrightnessYStart = 0;
        inputs.MasterBrightnessYEnd = 192;
    }
    inputs.CaptureCnt = range.CaptureCnt;
    inputs.DisplayMode = range.DisplayMode;
    inputs.PhysicalTarget = !range.RouteUniform
        ? WholeScenePhysicalTarget::Mixed
        : (range.MainEngine != range.ScreenSwap
            ? WholeScenePhysicalTarget::Bottom
            : WholeScenePhysicalTarget::Top);
    return inputs;
}

u32 ConsideredRepresentationMask(
    const WholeScenePathDecisionInputs& pathInputs,
    const WholeSceneScaleCandidateInputs& scaleInputs,
    bool nativeExactFloorAvailable)
{
    u32 mask = WholeSceneOutputRepresentationBit(
        WholeSceneOutputRepresentationKind::Current);
    auto addPath = [&](WholeSceneRenderPath path)
    {
        mask |= WholeSceneOutputRepresentationBit(
            WholeSceneOutputRepresentationForPath(path));
    };
    auto addCapturePlan = [&](const WholeSceneCaptureBackedPlan& plan)
    {
        addPath(WholeSceneRenderPathForCaptureBackedPlanKind(plan.Kind));
    };

    if (pathInputs.CanUseScalePath)
        addPath(WholeSceneRenderPath::LegacyNativeUpscale);
    if (scaleInputs.HighResCompositorAvailable)
        addPath(WholeSceneRenderPath::HighResCompositor);
    if (scaleInputs.StrictAffineHighResAvailable)
        addPath(WholeSceneRenderPath::StrictAffineHighRes);
    // The exact native compositor product is a producible later-stage
    // candidate for every ordinary whole-scene scale path, not only when the
    // user selected Final Native Upscale as the initial preference.
    if (pathInputs.CanUseScalePath)
        addPath(WholeSceneRenderPath::FinalNativeUpscale);
    if (scaleInputs.OverlayOperatorAvailable)
    {
        addPath(scaleInputs.ConservativeHybridMode
            ? WholeSceneRenderPath::ConservativeHybridUpscale
            : WholeSceneRenderPath::OverlayOperatorUpscale);
    }
    if (pathInputs.PhysicalFinalPostprocessNativeInputAvailable)
        addPath(WholeSceneRenderPath::PhysicalFinalPostprocessInput);
    if (nativeExactFloorAvailable)
        addPath(WholeSceneRenderPath::NativeExactFloor);

    addCapturePlan(pathInputs.CapturePlan);
    addCapturePlan(scaleInputs.CapturePlan);

    return mask;
}

}

u64 RequiredWholeSceneOutputChannels(const WholeSceneRequiredChannelFacts& facts)
{
    using BG = WholeSceneBackgroundGeometry;
    const auto channel = [](WholeSceneOutputChannel value)
    {
        return static_cast<u64>(value);
    };

    u64 required = 0;
    u32 participantCount = 0;
    bool paletteSource = false;
    bool mosaicActive = false;
    for (const auto& background : facts.Backgrounds)
    {
        switch (background.Geometry)
        {
        case BG::Disabled:
            continue;
        case BG::Direct3D:
            required |= channel(WholeSceneOutputChannel::Direct3D);
            break;
        case BG::Text:
            required |= channel(WholeSceneOutputChannel::TextBGGeometry);
            break;
        case BG::Affine:
            required |= channel(WholeSceneOutputChannel::AffineBGGeometry);
            break;
        }
        participantCount++;
        paletteSource |= background.Paletted;
        mosaicActive |= background.Mosaic;
    }

    if (facts.OBJVisible)
    {
        required |= channel(WholeSceneOutputChannel::OBJGeometry);
        participantCount++;
        if (facts.AffineOBJ)
            required |= channel(WholeSceneOutputChannel::AffineOBJGeometry);
        if (facts.SemiTransparentOBJ)
            required |= channel(WholeSceneOutputChannel::SemiTransparentOBJ);
        paletteSource |= facts.PalettedOBJ;
        mosaicActive |= facts.OBJMosaic;
    }

    if (participantCount > 1)
        required |= channel(WholeSceneOutputChannel::Priority);
    if (facts.WindowsEnabled)
        required |= channel(WholeSceneOutputChannel::Windows);
    if (facts.ActiveOBJWindow)
        required |= channel(WholeSceneOutputChannel::OBJWindow);
    if (mosaicActive)
        required |= channel(WholeSceneOutputChannel::Mosaic);
    if (paletteSource)
        required |= channel(WholeSceneOutputChannel::Palette);

    const u32 blendMode = (facts.BlendCnt >> 6) & 0x3u;
    const u32 target1 = facts.BlendCnt & 0x3Fu;
    if ((blendMode == 2 || blendMode == 3) && facts.EVY > 0 && target1 != 0)
        required |= channel(WholeSceneOutputChannel::ColorEffect);
    if (blendMode == 1 && target1 != 0 && ((facts.BlendCnt >> 8) & 0x3Fu) != 0)
        required |= channel(WholeSceneOutputChannel::AlphaBlend);

    const int captureHeight = DisplayCaptureLayout::Decode(facts.CaptureCnt).Height();
    const bool captureRangeActive = facts.YStart < captureHeight && facts.YEnd > 0;
    if (facts.MainEngine && facts.CaptureEnabled && captureRangeActive)
    {
        required |= channel(WholeSceneOutputChannel::DisplayCapture);
        const auto sources = DisplayCaptureLayout::DecodeSources(facts.CaptureCnt);
        if (sources.UsesB() && !sources.FIFO)
            required |= channel(WholeSceneOutputChannel::CaptureFeedback);
    }
    if (facts.MainEngine && facts.DisplayMode == 2)
        required |= channel(WholeSceneOutputChannel::VRAMDisplay);

    // These stages are explicit even when their selected state is the normal
    // no-op route. This keeps their line/chunk ownership visible in the plan.
    required |= channel(WholeSceneOutputChannel::DisplaySelection);
    required |= channel(WholeSceneOutputChannel::PhysicalRouting);

    if (CapturePresentation::MasterActive(facts.MasterBrightness))
        required |= channel(WholeSceneOutputChannel::MasterBrightness);

    return required;
}

WholeSceneOutputPlan CoordinateWholeSceneOutput(
    const WholeScenePlanRangeFacts& range, const WholeSceneOrdinaryPlanFacts& facts)
{
    auto inputs = MakePlanInputs(range);
    inputs.PathDecisionInputs = facts.Path;
    inputs.HighResCaptureAffineOBJReady = facts.HighResCaptureAffineOBJReady;
    inputs.ScaleCandidateInputs = facts.ScaleCandidates;
    inputs.ConsideredRepresentationMask = ConsideredRepresentationMask(
        facts.Path, facts.ScaleCandidates, facts.NativeExactFloorAvailable);
    inputs.SelectorConfigured =
        facts.ScaleCandidates.OverlayOperatorAvailable ||
        facts.Path.CapturePlan.Kind != WholeSceneCaptureBackedPlanKind::None ||
        facts.ScaleCandidates.CapturePlan.Kind != WholeSceneCaptureBackedPlanKind::None;
    inputs.WindowEdgeAssist = facts.WindowEdgeAssist;
    inputs.Target2AlphaBlendAssist = facts.Target2AlphaBlendAssist;
    inputs.NativeEffectGuard = facts.NativeEffectGuard;
    inputs.CleanLegacyCandidateEnabled = facts.CleanLegacy.CandidateEnabled;
    inputs.CleanLegacyBlockReason = ChooseHybridCleanLegacyBlockReason(facts.CleanLegacy);
    // Earlier scanline batches can feed a final selector with different register state.
    // At VBlank its choice is settled. Diagnostic views can still request the raw candidates.
    const bool cleanLegacy = facts.FinalizingHybridDisplay &&
        inputs.CleanLegacyBlockReason == HybridCleanLegacyBlockReason::None;
    const bool forceOverlay = facts.FinalizingHybridDisplay && facts.ForceHybridOverlayAssist;
    inputs.HybridDecision = ChooseHybridSourceDecision(facts.Hybrid, cleanLegacy, forceOverlay);
    inputs.HasPhysicalPresentationBrightness = facts.HasPhysicalPresentationBrightness;
    inputs.PhysicalPresentationBrightness = facts.PhysicalPresentationBrightness;
    inputs.PhysicalPresentationBrightnessYEnd = 192;
    return BuildWholeSceneOutputPlan(inputs);
}

WholeSceneOutputPlan CoordinateDeferredStrictAffineOutput(
    const WholeScenePlanRangeFacts& frame)
{
    if (frame.YStart != 0 || frame.YEnd != 192)
        return {};

    auto inputs = MakePlanInputs(frame);
    inputs.PathDecisionInputs.CanUseScalePath = true;
    inputs.ScaleCandidateInputs.StrictAffineHighResAvailable = true;
    inputs.ScaleCandidateInputs.StrictAffineBlockReason = StrictAffineHighResBlockReason::None;
    inputs.ScaleCandidateInputs.ConservativeHybridMode = true;
    inputs.ScaleCandidateInputs.FinalNativeAvailable = true;
    inputs.ConsideredRepresentationMask =
        WholeSceneOutputRepresentationBit(WholeSceneOutputRepresentationKind::StrictAffineHighRes) |
        WholeSceneOutputRepresentationBit(WholeSceneOutputRepresentationKind::FinalNative);
    return BuildWholeSceneOutputPlan(inputs);
}

WholeSceneCompositorRecipe CoordinateStrictAffineSemanticRecipe(
    const WholeSceneStrictAffineRecipeFacts& facts)
{
    WholeSceneSemanticCompositorRecipeInputs inputs;
    inputs.YStart = facts.YStart;
    inputs.YEnd = facts.YEnd;
    inputs.OutputScale = facts.OutputScale;
    inputs.RowEpochIdentity = facts.RowEpochIdentity;
    inputs.EnabledBGMask = facts.LayerEnable & 0xFu;
    inputs.Direct3DBGMask = facts.Direct3DBGMask;
    inputs.BGProductsAvailableMask = inputs.EnabledBGMask & ~facts.Direct3DBGMask;
    std::copy(facts.BGSourceGeneration.begin(), facts.BGSourceGeneration.end(), inputs.BGSourceGeneration);
    inputs.Direct3DProductAvailable = true;

    const bool ordinaryScaled = UsesStrictAffineOrdinaryScaling(facts.OrdinaryScaling);
    const bool cached = IsStrictAffineCachedSource(facts.SourceEnhancement);
    const u32 blendEffect = (facts.BlendCnt >> 6) & 0x3u;
    const auto& strictEligibilityInputs = facts.Eligibility;
    const bool resolvedBitmapOBJMaterial =
        HasStrictAffineResolvedBitmapOBJMaterial(strictEligibilityInputs);
    const bool resolvedTextBGAlphaBlend =
        HasStrictAffineResolvedTextBGAlphaBlend(strictEligibilityInputs);
    const bool inertAlphaBlend =
        HasStrictAffineInertAlphaBlend(strictEligibilityInputs);
    const u32 companionTextBGMask =
        ChooseStrictAffineCompanionTextBGMask(
            facts.LayerEnable,
            facts.TextBGMask,
            facts.TopTextBGEnabled,
            blendEffect,
            resolvedBitmapOBJMaterial,
            resolvedTextBGAlphaBlend,
            inertAlphaBlend);
    inputs.EnhancedBGMask = (cached ? facts.AffineBGMask : 0u) |
        (ordinaryScaled ? companionTextBGMask : 0u);
    const u32 enhancedTextBGMask =
        inputs.EnhancedBGMask & companionTextBGMask;
    const u32 reconstructedCoverageEligibleTextBGMask =
        blendEffect == 1 ? 0u : enhancedTextBGMask;
    const u32 bilinearResolvedTextBGCoverageMask =
        ChooseStrictAffineResolvedTextBGBilinearCoverageMask(
            enhancedTextBGMask,
            strictEligibilityInputs.AlphaBlendTarget1Mask,
            ordinaryScaled,
            resolvedTextBGAlphaBlend);
    inputs.ReconstructedBGCoverageMask =
        reconstructedCoverageEligibleTextBGMask | bilinearResolvedTextBGCoverageMask;

    inputs.OBJEnabled = facts.OBJEnabled;
    inputs.ResolvedOBJProduct = ShouldResolveOrdinaryOBJSurface(
        facts.OBJEnabled, facts.HasOrdinaryOBJ, ordinaryScaled,
        facts.ActiveOBJWindow, facts.YStart, facts.YEnd);
    inputs.OBJProductAvailable = facts.OBJEnabled;
    inputs.OBJSourceGeneration = facts.OBJSourceGeneration;
    inputs.EffectState = facts.EffectState;
    return BuildWholeSceneSemanticCompositorRecipe(inputs);
}

WholeSceneOrderedOBJRecipeGate AssessWholeSceneOrderedOBJRecipe(
    const WholeSceneOrderedOBJRecipeFacts& facts)
{
    WholeSceneOrderedOBJRecipeGate gate;
    const bool ordinaryScaled = UsesStrictAffineOrdinaryScaling(facts.OrdinaryScaling);
    const bool geometryOnlyOrderedPresentation = facts.StrictPathSelectedOverride &&
        facts.SourceEnhancement == StrictAffineSourceEnhancementDecision::Disabled;
    const bool fullFrame = facts.YStart == 0 && facts.YEnd == 192;
    const bool resolvedOBJExpected = ShouldResolveOrdinaryOBJSurface(
        facts.OBJVisible, facts.HasOrdinaryOBJ, ordinaryScaled,
        facts.ActiveOBJWindow, facts.YStart, facts.YEnd);
    const u32 target1Mask = facts.BlendCnt & 0x3Fu;
    const u32 blendEffect = (facts.BlendCnt >> 6) & 0x3u;
    const bool orderedOBJEffectSupported =
        (target1Mask & (1u << 4)) == 0 ||
        blendEffect == 0 || blendEffect == 2 || blendEffect == 3;
    gate.OrdinaryBandEligible =
        facts.OBJVisible && facts.HasOrdinaryOBJ && facts.HasAffineBG &&
        !facts.HasUnmergeableOrdinaryOBJ &&
        !facts.HasOrdinaryEquivalentAffineOBJ && !facts.HasTransformedAffineOBJ &&
        fullFrame &&
        !facts.ActiveOBJWindow &&
        orderedOBJEffectSupported && ordinaryScaled;
    gate.NoAffineExtensionEligible =
        gate.OrdinaryBandEligible &&
        facts.HasSpecialOrdinaryOBJ && !facts.HasSemanticAffineOBJ;
    const bool orderedEligible =
        facts.OBJVisible && (facts.HasOrdinaryOBJ || facts.HasSemanticAffineOBJ) &&
        (facts.HasSemanticAffineOBJ || gate.NoAffineExtensionEligible) &&
        !facts.HasUnmergeableOrdinaryOBJ &&
        fullFrame &&
        // WIN0/WIN1 are retained per row by the presentation operators.
        // OBJ-window still needs the semantic OBJ-window mask as an operand.
        !facts.ActiveOBJWindow &&
        orderedOBJEffectSupported &&
        (ordinaryScaled || geometryOnlyOrderedPresentation);
    gate.NeedsBandClassification = orderedEligible;
    gate.PlannedOrderedRequested =
        orderedEligible &&
        (facts.HasSemanticAffineOBJ || !resolvedOBJExpected);
    if (!orderedEligible)
    {
        if (!facts.OBJVisible || !facts.HasSemanticAffineOBJ)
            gate.RejectionMask |=
                OBJOperandPlanRejectNoAffineOBJ;
        if (facts.HasUnmergeableOrdinaryOBJ ||
            facts.ActiveOBJWindow ||
            !orderedOBJEffectSupported)
        {
            gate.RejectionMask |=
                OBJOperandPlanRejectUnsupportedSpecial;
        }
        if (!fullFrame ||
            (!ordinaryScaled && !geometryOnlyOrderedPresentation))
            gate.RejectionMask |=
                OBJOperandPlanRejectClassification;
    }
    return gate;
}

StrictAffineOrderedRecipeIntent CoordinateStrictAffineOrderedRecipe(
    const WholeSceneOrderedOBJRecipeFacts& facts,
    const WholeSceneOrderedOBJRecipeGate& gate,
    WholeSceneCompositorRecipe semanticBase,
    WholeSceneOBJBandClassification classification)
{
    StrictAffineOrderedRecipeIntent intent;
    intent.Assessed = true;
    intent.SemanticBaseRecipe = std::move(semanticBase);
    intent.OrdinaryBandEligible = gate.OrdinaryBandEligible;
    intent.NoAffineExtensionEligible = gate.NoAffineExtensionEligible;
    intent.PlannedOrderedRequested = gate.PlannedOrderedRequested;
    if (!gate.NeedsBandClassification)
    {
        intent.OperandPlan.RejectionMask = gate.RejectionMask;
        return intent;
    }

    intent.Classification = std::move(classification);
    const u32 enabledBGMask = facts.LayerEnable & 0xFu;
    const u32 blendEffect = (facts.BlendCnt >> 6) & 0x3u;
    // Resolve the ordered sprite band once after composing its subpixels.
    const bool affineSubpixel2x = facts.OBJSubpixel2xEnabled &&
        (facts.SourceEnhancement == StrictAffineSourceEnhancementDecision::Spline36Inline ||
         IsStrictAffineCachedSource(facts.SourceEnhancement));

    WholeSceneOBJOperandPlanOptions options;
    options.AllowNoAffineOBJ = intent.NoAffineExtensionEligible;
    options.SpecialIsolationMargin = 8;
    intent.OperandPlan =
        BuildWholeSceneOBJForegroundOperandPlan(
            intent.Classification, enabledBGMask, facts.BGPriority, options);
    intent.AtomicRecipe = IsWholeSceneOBJBandSingleForegroundRecipe(
        intent.Classification, enabledBGMask, facts.BGPriority);
    intent.PreservedBehindRecipe =
        IsWholeSceneOBJBandSingleForegroundPreservedBehindRecipe(
            intent.Classification, enabledBGMask, facts.BGPriority);

    WholeSceneCompositorRecipeInputs recipeInputs;
    recipeInputs.YStart = facts.YStart;
    recipeInputs.YEnd = facts.YEnd;
    recipeInputs.OutputScale = facts.OutputScale;
    recipeInputs.RowEpochIdentity =
        intent.SemanticBaseRecipe.RowEpochIdentity;
    recipeInputs.Capabilities.CompletedBase = true;
    recipeInputs.Capabilities.OrdinaryOBJBand = true;
    recipeInputs.Capabilities.AffineOBJGroup = true;
    recipeInputs.AffineOBJSubpixel2x = affineSubpixel2x;
    // The special-OBJ operator validates the actual native underlay mask at
    // each output pixel, so support does not require every possible DS layer
    // (including an unreachable backdrop) to be configured as Target 2.
    recipeInputs.Capabilities.SemiTransparentOBJ = true;
    recipeInputs.CompletedBaseIdentity =
        intent.OperandPlan.PlanHash ^
        (static_cast<u64>(facts.LayerEnable) << 32) ^ facts.DispCnt;
    recipeInputs.CompletedBaseRecipeHash =
        intent.SemanticBaseRecipe.RecipeHash;
    for (int layer = 0; layer < 4; layer++)
    {
        recipeInputs.CompletedBaseIdentity *= 1099511628211ull;
        recipeInputs.CompletedBaseIdentity ^=
            facts.BGSourceGeneration[layer];
    }
    recipeInputs.SourceGeneration = facts.OBJSourceGeneration;
    recipeInputs.EffectState = facts.EffectState;
    intent.OrderedRecipe = BuildWholeSceneOBJCompositorRecipe(
        intent.OperandPlan, recipeInputs);

    WholeSceneOperandExcludedOverlayInputs overlayInputs;
    overlayInputs.Requested =
        intent.PlannedOrderedRequested && facts.HasDirect3D && !facts.HasAffineBG;
    overlayInputs.OrderedProductsAvailable = intent.OrderedRecipe.Ready;
    overlayInputs.Direct3D = facts.HasDirect3D;
    overlayInputs.AffineBG = facts.HasAffineBG;
    overlayInputs.WindowActive = (facts.DispCnt & 0xE000u) != 0;
    const bool noopBrightness = facts.AllowNoopBrightness &&
        (blendEffect == 2 || blendEffect == 3) && facts.EVY == 0;
    overlayInputs.EffectActive =
        (blendEffect != 0 && !noopBrightness) ||
        facts.HasSemiTransparentAffineOBJ;
    overlayInputs.YStart = facts.YStart;
    overlayInputs.YEnd = facts.YEnd;
    overlayInputs.OutputScale = facts.OutputScale;
    intent.OverlayRecipe = BuildWholeSceneOperandExcludedOverlayRecipe(
        intent.OrderedRecipe, overlayInputs);
    return intent;
}

WholeSceneOutputRecipePreparation CoordinateWholeSceneRecipeBindings(
    const WholeSceneOutputPlan& plan,
    const WholeSceneCompositorRecipe& semanticIntent,
    const StrictAffineOrderedRecipeIntent& orderedIntent)
{
    WholeSceneOutputRecipePreparation recipes;
    recipes.Compositor = PrepareWholeSceneCompositorRecipeBinding(plan, semanticIntent);
    if (orderedIntent.PlannedOrderedRequested && orderedIntent.OrderedRecipe.Ready)
    {
        recipes.OrderedPresentation = PrepareWholeSceneOrderedPresentationRecipeBinding(
            plan, recipes.Compositor, orderedIntent.SemanticBaseRecipe, orderedIntent.OrderedRecipe);
    }
    if (orderedIntent.OverlayRecipe.Ready)
    {
        recipes.OperandExcludedOverlay = PrepareWholeSceneOperandExcludedOverlayRecipeBinding(
            plan, recipes.Compositor, recipes.OrderedPresentation, orderedIntent.OverlayRecipe);
    }
    return recipes;
}

WholeSceneCapturePreparationRequirements DescribeWholeSceneCapturePreparation(
    const WholeSceneOutputPlan& plan)
{
    const bool directSourceA = plan.SelectedPath == WholeSceneRenderPath::SourceACaptureReplacement;
    return {
        directSourceA || plan.CapturePlan.Kind == WholeSceneCaptureBackedPlanKind::SourceACaptureReplacement,
        plan.ExecutionKind == WholeSceneOutputExecutionKind::CaptureBackedPlan &&
            plan.CapturePlan.Kind == WholeSceneCaptureBackedPlanKind::CaptureEpochOverlay,
        directSourceA,
    };
}

void ObserveWholeSceneRangeExecution(
    const WholeSceneOutputPlan& plan,
    WholeSceneOutputExecutionTrace& trace,
    const WholeSceneRangeExecutionObservation& executed)
{
    const u64 colorEffectBit = static_cast<u64>(WholeSceneOutputChannel::ColorEffect);
    if ((plan.RequiredChannels & colorEffectBit) != 0)
    {
        WholeSceneOutputTransformObservation effect = {};
        effect.Kind = WholeSceneOutputTransformKind::CompositorColorEffect;
        effect.YStart = executed.YStart;
        effect.YEnd = executed.YEnd;
        effect.State = executed.BlendCnt;
        effect.AuxState = executed.EVY;
        effect.PlanApplied = IsWholeSceneOutputTransformPlanExecuted(
            plan, trace, effect.Kind, effect.YStart, effect.YEnd, effect.State, effect.AuxState);
        effect.LegacyApplied = executed.LegacyColorEffectApplied && !effect.PlanApplied;
        ObserveWholeSceneOutputTransform(plan, trace, effect);
    }
    ObserveWholeSceneOutputPlanExecution(plan, trace, executed.Path, executed.CurrentReason, executed.Kind);
}

}
