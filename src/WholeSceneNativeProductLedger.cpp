// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "WholeSceneNativeProductLedger.h"

namespace melonDS
{

void WholeSceneNativeProductLedger::Reset()
{
    Rows = {};
    Frame = {};
    EligibilityInitialized = false;
    PathInitialized = false;
}

void WholeSceneNativeProductLedger::RecordEligibility(WholeSceneScaleEligibility eligibility,
                                                    bool benignTransition)
{
    if (!EligibilityInitialized)
    {
        EligibilityInitialized = true;
        Frame.FrameEligibility = eligibility;
    }
    else if (Frame.FrameEligibility != eligibility && !benignTransition)
        InvalidateEpoch(WholeSceneNativeProductEpochInvalidEligibility);
    Frame.LastEligibility = eligibility;
}

void WholeSceneNativeProductLedger::RecordPath(WholeSceneRenderPath path)
{
    if (!PathInitialized)
    {
        PathInitialized = true;
        Frame.FramePath = path;
    }
    else if (Frame.FramePath != path)
        InvalidateEpoch(WholeSceneNativeProductEpochInvalidPath);
    Frame.LastPath = path;
    Frame.FinalizerPathSeen |= WholeSceneRenderPathUsesFullFrameFinalizer(path);
}

void WholeSceneNativeProductLedger::InvalidateEpoch(WholeSceneNativeProductEpochInvalidReason reason)
{
    Frame.EpochValid = false;
    Frame.EpochInvalidReason |= reason;
}

bool WholeSceneNativeProductLedger::CanFinalize() const
{
    return CanFinalizeWholeSceneRowOwnedNativeProduct({
        Frame.FinalizerPathSeen,
        Frame.EpochValid,
        Frame.EpochInvalidReason,
        Frame.RowIdentityValid,
        Frame.IdentityRows,
        Frame.FrameIdentity,
        Frame.PixelsComplete(),
    });
}

void WholeSceneNativeProductLedger::UpdateFrameIdentity()
{
    Frame.FrameIdentity = 0;
    if (Frame.PixelsComplete() &&
        Frame.RowIdentityValid &&
        Frame.IdentityRows == RowCount)
    {
        constexpr u64 offset = 1469598103934665603ull;
        constexpr u64 prime = 1099511628211ull;
        u64 hash = offset;
        auto mix = [&](u64 value)
        {
            for (int byte = 0; byte < 8; byte++)
            {
                hash ^= value & 0xFFu;
                hash *= prime;
                value >>= 8;
            }
        };
        for (int y = 0; y < RowCount; y++)
        {
            const auto& identity = Rows[y];
            mix(static_cast<u64>(y));
            mix(static_cast<u64>(identity.ProductYStart));
            mix(static_cast<u64>(identity.ProductYEnd));
            mix(static_cast<u64>(identity.Representation));
            mix(static_cast<u64>(identity.Path));
            mix(identity.SourceGeneration);
            mix(identity.RowEpochIdentity);
            mix(identity.ProductIdentity);
        }
        Frame.FrameIdentity = hash ? hash : 1;
    }
}

}
