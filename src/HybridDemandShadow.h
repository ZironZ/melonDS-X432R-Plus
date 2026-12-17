// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include "WholeSceneScalePolicy.h"

namespace melonDS
{
// Candidate pixels a consumer can select. The masks say nothing about
// texture residency, dirty inputs, dispatch extent or filter support rows.
struct HybridDemandShadow
{
    enum Product : u8 { Black = 1, White = 2, Fallback = 4, Foreground = 8,
                        Base = 16, History = 32 };
    enum class Route : u8 { Unobserved, Other, EndpointOperator, Selector,
                            FallbackOnly, ForegroundOnly, PreviousPresentation, BlackAsFallback, DirectComposition, NativeUpscale,
                            PhysicalNative, StrictAffine, CapturePresentation };
    struct Row
    {
        Route route {};
        u8 historyWrite {};
        u8 diagnostic {};
        u8 offered {};       // Named candidate from the producer, including retained inputs.
        u8 checked {};       // Which producer bits were observed.
        u8 ordinary {};      // 1 Vulkan ordinary plane, 2 direct backdrop, 3 GL native top/second stack.
        bool baseEnabled {};
        bool legacyWinsBase {};
        u8 Presentation() const { return HybridDemandShadow::Presentation(route, baseEnabled, legacyWinsBase); }
        bool operator==(const Row& r) const
        {
            return route == r.route && historyWrite == r.historyWrite &&
                   diagnostic == r.diagnostic && offered == r.offered && checked == r.checked && ordinary == r.ordinary &&
                   baseEnabled == r.baseEnabled && legacyWinsBase == r.legacyWinsBase;
        }
    };

    // Both selectors return role zero and fallback reason one without a
    // participating BG0/3D row. Diagnostic tint can still use endpoints.
    static constexpr Route Selector(bool direct3D, bool tint)
    {
        return ChooseHybridSelectorPath(true, direct3D, tint) == HybridSelectorPath::NativeFallback
            ? Route::FallbackOnly : Route::Selector;
    }

    static constexpr u8 Presentation(Route route, bool baseEnabled, bool legacyWinsBase)
    {
        switch (route)
        {
        case Route::PreviousPresentation: return History;
        case Route::FallbackOnly: return Fallback;
        case Route::ForegroundOnly: return Foreground;
        case Route::BlackAsFallback: return Black;
        case Route::EndpointOperator: return Black | White;
        case Route::Selector:
            // Legacy wins a selected foreground pixel and disables the only
            // other foreground read (the native alpha-boundary comparison).
            if (HybridSelectorUsesLayerCandidates(legacyWinsBase, false))
                return Black | White | Fallback | Foreground | (baseEnabled ? Base : 0);
            return Black | White | Fallback;
        default: return 0;
        }
    }

    // GL supplies logical-engine intervals; Vulkan supplies physical-LCD rows.
    // The exporter uses the already latched gate-1 route for each scanline.
    std::array<u8, 192> guestCapture {}; // Selected DS sources, independent of an enhanced representation.
    bool logical = false;
    std::array<std::array<Row, 192>, 2> rows {};
};
}
