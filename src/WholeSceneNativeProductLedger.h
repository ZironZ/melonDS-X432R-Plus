// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef WHOLE_SCENE_NATIVE_PRODUCT_LEDGER_H
#define WHOLE_SCENE_NATIVE_PRODUCT_LEDGER_H

#include <algorithm>
#include <array>

#include "WholeSceneOutputPlan.h"

namespace melonDS
{

// Coverage, per-row identity and frame epoch are independent proofs.
class WholeSceneNativeProductLedger
{
public:
    static constexpr int RowCount = 192;

    struct Summary
    {
        u32 ChunkPasses = 0;
        u32 FinalizerPasses = 0;
        u32 ValidRows = 0;
        u32 IdentityRows = 0;
        u64 FrameIdentity = 0;
        bool RowIdentityValid = true;
        WholeSceneNativeProductRowIdentityInvalidReason RowIdentityFailure =
            WholeSceneNativeProductRowIdentityInvalidReason::None;
        bool EpochValid = true;
        u32 EpochInvalidReason = WholeSceneNativeProductEpochInvalidNone;
        WholeSceneScaleEligibility FrameEligibility = WholeSceneScaleEligibility::ScreenUnavailable;
        WholeSceneScaleEligibility LastEligibility = WholeSceneScaleEligibility::ScreenUnavailable;
        WholeSceneRenderPath FramePath = WholeSceneRenderPath::None;
        WholeSceneRenderPath LastPath = WholeSceneRenderPath::None;
        bool FinalizerPathSeen = false;

        bool PixelsComplete() const { return ValidRows == RowCount; }
        bool IdentityComplete() const
        {
            return RowIdentityValid && IdentityRows == RowCount && FrameIdentity != 0;
        }
    };

    void Reset();
    void RecordEligibility(WholeSceneScaleEligibility eligibility, bool benignTransition);
    void RecordPath(WholeSceneRenderPath path);
    void InvalidateEpoch(WholeSceneNativeProductEpochInvalidReason reason);
    void RecordFinalizerPass() { ++Frame.FinalizerPasses; }
    bool EligibilityChanged(WholeSceneScaleEligibility eligibility) const
    {
        return EligibilityInitialized && Frame.FrameEligibility != eligibility;
    }
    bool CanFinalize() const;
    const Summary& State() const { return Frame; }
    bool RowIdentified(int y) const { return Rows[y].Covered && Rows[y].Valid; }
    u64 RowSourceGeneration(int y) const { return Rows[y].SourceGeneration; }

    template<typename SourceGeneration>
    bool RecordChunk(int ystart, int yend, const WholeSceneOutputRepresentationProduct& product,
                     WholeSceneRenderPath path, SourceGeneration&& sourceGeneration)
    {
        ystart = std::clamp(ystart, 0, RowCount);
        yend = std::clamp(yend, 0, RowCount);
        if (ystart >= yend)
            return false;

        ++Frame.ChunkPasses;
        const bool descriptorValid = product.Valid &&
            product.ValidYStart == ystart && product.ValidYEnd == yend &&
            product.Kind != WholeSceneOutputRepresentationKind::None &&
            product.SourceGeneration != 0 && product.RowEpochIdentity != 0 &&
            product.ProductIdentity != 0;
        if (!descriptorValid)
            RejectIdentity(WholeSceneNativeProductRowIdentityInvalidReason::DescriptorScopeMismatch);

        for (int y = ystart; y < yend; ++y)
        {
            RowIdentity identity;
            identity.Covered = true;
            if (descriptorValid)
            {
                identity.Valid = true;
                identity.ProductYStart = ystart;
                identity.ProductYEnd = yend;
                identity.Representation = product.Kind;
                identity.Path = path;
                identity.SourceGeneration = sourceGeneration(y);
                identity.RowEpochIdentity = product.RowEpochIdentity;
                identity.ProductIdentity = product.ProductIdentity;
            }

            auto& row = Rows[y];
            if (row.Covered)
            {
                if (!row.Matches(identity))
                    RejectIdentity(WholeSceneNativeProductRowIdentityInvalidReason::OverlapIdentityMismatch);
                continue;
            }
            row = identity;
            ++Frame.ValidRows;
            if (identity.Valid)
                ++Frame.IdentityRows;
        }

        UpdateFrameIdentity();
        return true;
    }

private:
    struct RowIdentity
    {
        bool Covered = false;
        bool Valid = false;
        int ProductYStart = 0;
        int ProductYEnd = 0;
        WholeSceneOutputRepresentationKind Representation = WholeSceneOutputRepresentationKind::None;
        WholeSceneRenderPath Path = WholeSceneRenderPath::None;
        u64 SourceGeneration = 0;
        u64 RowEpochIdentity = 0;
        u64 ProductIdentity = 0;

        bool Matches(const RowIdentity& other) const
        {
            return Valid == other.Valid &&
                   ProductYStart == other.ProductYStart &&
                   ProductYEnd == other.ProductYEnd &&
                   Representation == other.Representation &&
                   Path == other.Path &&
                   SourceGeneration == other.SourceGeneration &&
                   RowEpochIdentity == other.RowEpochIdentity &&
                   ProductIdentity == other.ProductIdentity;
        }
    };

    void RejectIdentity(WholeSceneNativeProductRowIdentityInvalidReason reason)
    {
        Frame.RowIdentityValid = false;
        if (Frame.RowIdentityFailure == WholeSceneNativeProductRowIdentityInvalidReason::None)
            Frame.RowIdentityFailure = reason;
    }
    void UpdateFrameIdentity();

    std::array<RowIdentity, RowCount> Rows {};
    Summary Frame {};
    bool EligibilityInitialized = false;
    bool PathInitialized = false;
};

}

#endif
