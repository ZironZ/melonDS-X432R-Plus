// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef WHOLE_SCENE_COORDINATOR_H
#define WHOLE_SCENE_COORDINATOR_H

#include <array>

#include "WholeSceneOutputPlan.h"

namespace melonDS
{

enum class WholeSceneBackgroundGeometry : u8
{
    Disabled,
    Text,
    Affine,
    Direct3D,
};

struct WholeSceneBackgroundChannelFacts
{
    WholeSceneBackgroundGeometry Geometry = WholeSceneBackgroundGeometry::Disabled;
    bool Paletted = false;
    bool Mosaic = false;
};

struct WholeSceneRequiredChannelFacts
{
    std::array<WholeSceneBackgroundChannelFacts, 4> Backgrounds {};
    int YStart = 0;
    int YEnd = 0;
    u32 CaptureCnt = 0;
    u32 DisplayMode = 0;
    u16 BlendCnt = 0;
    u16 MasterBrightness = 0;
    u8 EVY = 0;
    bool MainEngine = true;
    bool CaptureEnabled = false;
    bool WindowsEnabled = false;
    bool ActiveOBJWindow = false;
    bool OBJVisible = false;
    bool AffineOBJ = false;
    bool SemiTransparentOBJ = false;
    bool PalettedOBJ = false;
    bool OBJMosaic = false;
};

u64 RequiredWholeSceneOutputChannels(const WholeSceneRequiredChannelFacts& facts);

// Snapshot of the DS state for the requested rows. It carries no textures
// or backend commands. Uniform routing is determined from the recorded rows.
struct WholeScenePlanRangeFacts
{
    int YStart = 0;
    int YEnd = 0;
    int OutputScale = 1;
    u64 SourceGeneration = 0;
    u64 RowEpochIdentity = 0;
    u64 RequiredChannels = 0;
    u16 BlendCnt = 0;
    u8 EVA = 0;
    u8 EVB = 0;
    u8 EVY = 0;
    u8 SemiTransparentOBJModeMask = 0;
    u16 MasterBrightness = 0;
    u16 FrameStartMasterBrightness = 0;
    u32 CaptureCnt = 0;
    u32 DisplayMode = 0;
    bool MainEngine = true;
    bool RouteUniform = true;
    bool ScreenSwap = false;
};

struct WholeSceneOrdinaryPlanFacts
{
    WholeScenePathDecisionInputs Path;
    WholeSceneScaleCandidateInputs ScaleCandidates;
    HybridSourceDecisionInputs Hybrid;
    HybridCleanLegacyEligibilityInputs CleanLegacy;
    bool HighResCaptureAffineOBJReady = false;
    bool FinalizingHybridDisplay = false;
    bool ForceHybridOverlayAssist = false;
    bool NativeExactFloorAvailable = false;
    bool WindowEdgeAssist = false;
    bool Target2AlphaBlendAssist = false;
    bool NativeEffectGuard = false;
    bool HasPhysicalPresentationBrightness = false;
    u16 PhysicalPresentationBrightness = 0;
};

WholeSceneOutputPlan CoordinateWholeSceneOutput(
    const WholeScenePlanRangeFacts& range, const WholeSceneOrdinaryPlanFacts& facts);

// The caller supplies the already assessed full-frame range. Source identity
// comes from recorded rows. The caller also reports effects and routing.
WholeSceneOutputPlan CoordinateDeferredStrictAffineOutput(
    const WholeScenePlanRangeFacts& frame);

// Recipe intent is derived from emulated state. Actual prepared texture
// readiness is reported separately by the executor.
struct WholeSceneStrictAffineRecipeFacts
{
    int YStart = 0;
    int YEnd = 0;
    int OutputScale = 1;
    u64 RowEpochIdentity = 0;
    u32 LayerEnable = 0;
    u32 AffineBGMask = 0;
    u32 TextBGMask = 0;
    u32 Direct3DBGMask = 0;
    std::array<u64, 4> BGSourceGeneration {};
    u64 OBJSourceGeneration = 0;
    u16 BlendCnt = 0;
    bool TopTextBGEnabled = false;
    bool OBJEnabled = false;
    bool HasOrdinaryOBJ = false;
    bool ActiveOBJWindow = false;
    StrictAffineSourceEnhancementDecision SourceEnhancement =
        StrictAffineSourceEnhancementDecision::Disabled;
    StrictAffineSourceEnhancementDecision OrdinaryScaling =
        StrictAffineSourceEnhancementDecision::Disabled;
    StrictAffineHighResEligibilityInputs Eligibility;
    WholeSceneCompositorEffectState EffectState;
};

WholeSceneCompositorRecipe CoordinateStrictAffineSemanticRecipe(
    const WholeSceneStrictAffineRecipeFacts& facts);

struct StrictAffineOrderedRecipeIntent
{
    bool Assessed = false;
    bool OrdinaryBandEligible = false;
    bool NoAffineExtensionEligible = false;
    bool PlannedOrderedRequested = false;
    bool AtomicRecipe = false;
    bool PreservedBehindRecipe = false;
    WholeSceneOBJBandClassification Classification;
    WholeSceneOBJOperandPlan OperandPlan;
    WholeSceneCompositorRecipe SemanticBaseRecipe;
    WholeSceneCompositorRecipe OrderedRecipe;
    WholeSceneOperandExcludedOverlayRecipe OverlayRecipe;
};

// The renderer summarizes emulated OAM and BG state for this range.
// Band classification is only needed after the inexpensive topology gate.
struct WholeSceneOrderedOBJRecipeFacts
{
    int YStart = 0;
    int YEnd = 0;
    int OutputScale = 1;
    u32 LayerEnable = 0;
    u32 DispCnt = 0;
    u16 BlendCnt = 0;
    u8 EVY = 0;
    u32 BGPriority[4] {};
    std::array<u64, 4> BGSourceGeneration {};
    u64 OBJSourceGeneration = 0;
    WholeSceneCompositorEffectState EffectState;
    StrictAffineSourceEnhancementDecision SourceEnhancement =
        StrictAffineSourceEnhancementDecision::Disabled;
    StrictAffineSourceEnhancementDecision OrdinaryScaling =
        StrictAffineSourceEnhancementDecision::Disabled;
    bool StrictPathSelectedOverride = false;
    bool AllowNoopBrightness = false;
    bool OBJSubpixel2xEnabled = false;
    bool OBJVisible = false;
    bool HasOrdinaryOBJ = false;
    bool HasSpecialOrdinaryOBJ = false;
    bool HasUnmergeableOrdinaryOBJ = false;
    bool HasOrdinaryEquivalentAffineOBJ = false;
    bool HasTransformedAffineOBJ = false;
    bool HasSemanticAffineOBJ = false;
    bool HasSemiTransparentAffineOBJ = false;
    bool ActiveOBJWindow = false;
    bool HasDirect3D = false;
    bool HasAffineBG = false;
};

struct WholeSceneOrderedOBJRecipeGate
{
    bool NeedsBandClassification = false;
    bool OrdinaryBandEligible = false;
    bool NoAffineExtensionEligible = false;
    bool PlannedOrderedRequested = false;
    u32 RejectionMask = 0;
};

WholeSceneOrderedOBJRecipeGate AssessWholeSceneOrderedOBJRecipe(
    const WholeSceneOrderedOBJRecipeFacts& facts);

StrictAffineOrderedRecipeIntent CoordinateStrictAffineOrderedRecipe(
    const WholeSceneOrderedOBJRecipeFacts& facts,
    const WholeSceneOrderedOBJRecipeGate& gate,
    WholeSceneCompositorRecipe semanticBase,
    WholeSceneOBJBandClassification classification);

// Bind semantic intent and dependencies. The backend separately prepares
// textures and can report a different effective recipe on resource failure.
WholeSceneOutputRecipePreparation CoordinateWholeSceneRecipeBindings(
    const WholeSceneOutputPlan& plan,
    const WholeSceneCompositorRecipe& semanticIntent,
    const StrictAffineOrderedRecipeIntent& orderedIntent);

struct WholeSceneCapturePreparationRequirements
{
    bool SourceA = false;
    bool EpochOverlay = false;
    bool DirectSourceAExecution = false;
};

WholeSceneCapturePreparationRequirements DescribeWholeSceneCapturePreparation(
    const WholeSceneOutputPlan& plan);

struct WholeSceneRangeExecutionObservation
{
    WholeSceneRenderPath Path = WholeSceneRenderPath::None;
    WholeSceneCurrentPathReason CurrentReason = WholeSceneCurrentPathReason::None;
    WholeSceneOutputExecutionKind Kind = WholeSceneOutputExecutionKind::None;
    int YStart = 0;
    int YEnd = 0;
    u16 BlendCnt = 0;
    u8 EVY = 0;
    bool LegacyColorEffectApplied = false;
};

void ObserveWholeSceneRangeExecution(
    const WholeSceneOutputPlan& plan,
    WholeSceneOutputExecutionTrace& trace,
    const WholeSceneRangeExecutionObservation& executed);

}

#endif
