// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <memory>
#include "HybridDemandShadow.h"
#include "VRAMDisplayAuthority.h"

namespace melonDS
{
class GPU;

// Optional CPU-side observation of one renderer on the calling thread.
// A session covers a scanout (or a sequence of complete scanouts).
class LCDRouteShadow
{
public:
    enum class Source : u8 { Unknown, Off, White, Graphics, VRAM, FIFO, Capture, Reseed, RetainedLCD, FilteredLCD };
    enum class Brightness : u8 { None, Physical, InSource };
    enum class Phase : u8 { Native, Presentation, FinalFilter, Count };
    static constexpr u8 Unknown = 0xff;
    enum class Replacement : u8 { None, TrackedBank, DisplayEpoch, FeedbackReseed, PrecisionBlock,
                                  PreviousOverlay, PreviousLCD, PendingGuest };
    struct Demand
    {
        u16 brightness = 0;
        Source source = Source::Unknown;
        u8 engine = Unknown, bank = Unknown;
        bool enabled = false, forcedBlank = false;
        s16 vcountOffset = 0; // VCOUNT minus physical row, stable across normal spans.
        VRAMDisplayAuthority::Row capture {};
        bool operator==(const Demand& other) const
        {
            return source == other.source && engine == other.engine && bank == other.bank &&
                   brightness == other.brightness && enabled == other.enabled && forcedBlank == other.forcedBlank &&
                   vcountOffset == other.vcountOffset && capture == other.capture;
        }
    };
    struct Selected
    {
        Source source = Source::Unknown;
        Brightness owner = Brightness::None;
        u8 engine = Unknown, bank = Unknown;
        u16 brightness = 0;
        Replacement replacement = Replacement::None;
        // Backend-local capture generation. Zero means no generation was identified.
        u64 generation = 0;
        VRAMDisplayAuthority::Row capture {};
        bool operator==(const Selected& other) const
        {
            return source == other.source && owner == other.owner && engine == other.engine &&
                   bank == other.bank && brightness == other.brightness && generation == other.generation &&
                   replacement == other.replacement && capture == other.capture;
        }
    };

    static_assert(sizeof(Selected) <= 24);
    VRAMDisplayAuthority authority;
    // Resource-local observations. A seeded bank can contain several producer events.
    std::array<std::array<VRAMDisplayAuthority::Row,256>,4> glBank {};
    std::array<std::array<VRAMDisplayAuthority::Row,192>,2> vkReader {};
    std::array<u32,4> glFull {}, glEpoch {};
    std::array<bool,256> glAuxPending {};
    void ResetGLProducts() { glBank = {}; glFull = {}; glEpoch = {}; glAuxPending = {}; }
    u32 FullGLBankEvent(u32 bank) const;
    enum class CaptureVerdict : u8 { Outside, Guest, ProvenRow, MissingEvidence, WrongEvent, WrongAddress, WrongRoute, PendingGuest };
    static CaptureVerdict CompareCapture(const Demand& requested, const Selected& observed);
    LCDRouteShadow() = default;
    class Scope
    {
    public:
        // Standalone presentation tests can observe routes without a guest GPU.
        explicit Scope(LCDRouteShadow& shadow, GPU* gpu = nullptr);
        ~Scope();
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
    private:
        friend class LCDRouteShadow;
        static void Activate(Scope* scope);
        LCDRouteShadow& shadow;
        GPU* gpu;
        Scope* previous;
    };
    enum class Verdict : u8 { Unobserved, Compatible, NeedsCaptureProof, Conflict };
    static Verdict Compare(Demand requested, Selected observed);
    void SelectNativeGraphics(unsigned lcd, unsigned y, u8 engine, u16 masterBrightness);
    void ForwardNative(unsigned lcd, unsigned first, unsigned end);
    LCDRouteShadow(const LCDRouteShadow&) = delete;
    LCDRouteShadow& operator=(const LCDRouteShadow&) = delete;
    static LCDRouteShadow* Current() { return active ? &active->shadow : nullptr; }

    std::unique_ptr<HybridDemandShadow> hybridDemand;
    static HybridDemandShadow* Hybrid() { return active ? active->shadow.hybridDemand.get() : nullptr; }
    void BeginScanout()
    {
        demand = {}; selected = {}; vkReader = {};
        if (hybridDemand) *hybridDemand = {};
    }
    void Latch(const GPU& gpu, unsigned line);
    void Select(Phase phase, unsigned lcd, unsigned first, unsigned end, Selected selected);
    Demand Requested(unsigned lcd, unsigned y) const { return demand[lcd][y]; }
    Selected Observed(Phase phase, unsigned lcd, unsigned y) const { return selected[unsigned(phase)][lcd][y]; }
    // Do not coalesce over a change in requested engine, source or brightness.
    template<typename Visitor>
    void Visit(Phase phase, unsigned lcd, Visitor visitor) const
    {
        for (unsigned first = 0; first < 192;)
        {
            const auto request = Requested(lcd, first);
            const auto result = Observed(phase, lcd, first);
            unsigned end = first + 1;
            while (end < 192 && Requested(lcd, end) == request && Observed(phase, lcd, end) == result)
                ++end;
            visitor(first, end, request, result);
            first = end;
        }
    }
    static u16 BrightnessValue(unsigned mode, unsigned factor);
    static Source DisplayMode(unsigned mode);
private:
    static thread_local Scope* active;
    std::array<std::array<Demand,192>,2> demand {};
    std::array<std::array<std::array<Selected,192>,2>,unsigned(Phase::Count)> selected {};
};
}
