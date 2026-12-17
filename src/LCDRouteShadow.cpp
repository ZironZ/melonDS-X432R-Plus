// SPDX-License-Identifier: GPL-3.0-or-later
#include "LCDRouteShadow.h"
#include "GPU.h"
#include <algorithm>

namespace melonDS
{
thread_local LCDRouteShadow::Scope* LCDRouteShadow::active = nullptr;

LCDRouteShadow::Scope::Scope(LCDRouteShadow& shadow, GPU* gpu)
    : shadow(shadow), gpu(gpu), previous(active)
{
    Activate(this);
}

LCDRouteShadow::Scope::~Scope()
{
    Activate(previous);
}

void LCDRouteShadow::Scope::Activate(Scope* scope)
{
    if (active && active->gpu)
        active->gpu->VRAMWriteObserver = nullptr;
    active = scope;
    if (scope && scope->gpu)
        scope->gpu->VRAMWriteObserver = &scope->shadow.authority;
}

LCDRouteShadow::Verdict LCDRouteShadow::Compare(Demand request, Selected result)
{
    if (request.source == Source::Unknown || result.source == Source::Unknown)
        return Verdict::Unobserved;
    if (result.engine != Unknown && result.engine != request.engine)
        return Verdict::Conflict;
    if (request.bank != Unknown && result.bank != Unknown && result.bank != request.bank)
        return Verdict::Conflict;
    if (result.source == Source::RetainedLCD || result.source == Source::Capture || result.source == Source::Reseed)
    {
        if ((request.source != Source::Graphics && request.source != Source::VRAM) ||
            result.brightness != request.brightness || (request.brightness && result.owner == Brightness::None))
            return Verdict::Conflict;
        return Verdict::NeedsCaptureProof;
    }
    if (result.source == Source::FilteredLCD)
        return Verdict::Unobserved; // The filter boundary has no input-route identity.
    if (result.source != request.source || result.brightness != request.brightness ||
        (request.brightness && result.owner == Brightness::None))
        return Verdict::Conflict;
    return Verdict::Compatible;
}

u32 LCDRouteShadow::FullGLBankEvent(u32 bank) const
{
    const auto event = glBank[bank][0].event;
    if (!event) return 0;
    for (unsigned y = 0; y < 192; ++y)
        if (!(glBank[bank][y] == VRAMDisplayAuthority::ProductRow(event, bank, y))) return 0;
    return event;
}

LCDRouteShadow::CaptureVerdict LCDRouteShadow::CompareCapture(const Demand& request, const Selected& observed)
{
    if (request.engine != 0 || request.source != Source::VRAM) return CaptureVerdict::Outside;
    const auto route = Compare(request, observed);
    if (route == Verdict::Unobserved) return CaptureVerdict::MissingEvidence;
    if (route == Verdict::Conflict) return CaptureVerdict::WrongRoute;
    if (observed.source == Source::VRAM)
        return observed.replacement == Replacement::PendingGuest ? CaptureVerdict::PendingGuest : CaptureVerdict::Guest;
    if (observed.source != Source::Capture || !observed.capture.event) return CaptureVerdict::MissingEvidence;
    if (request.capture.state == VRAMDisplayAuthority::State::Unmapped ||
        request.capture.state == VRAMDisplayAuthority::State::GuestWrite ||
        request.capture.state == VRAMDisplayAuthority::State::Partial) return CaptureVerdict::WrongEvent;
    if (!request.capture.event) return CaptureVerdict::MissingEvidence;
    if (request.capture.event != observed.capture.event) return CaptureVerdict::WrongEvent;
    if (request.capture.origin != observed.capture.origin) return CaptureVerdict::WrongAddress;
    return CaptureVerdict::ProvenRow;
}

void LCDRouteShadow::SelectNativeGraphics(unsigned lcd, unsigned y, u8 engine, u16 masterBrightness)
{
    const u16 brightness = BrightnessValue(masterBrightness >> 14, masterBrightness & 31);
    Select(Phase::Native, lcd, y, y + 1,
           {Source::Graphics, brightness ? Brightness::Physical : Brightness::None, engine, Unknown, brightness});
}

void LCDRouteShadow::ForwardNative(unsigned lcd, unsigned first, unsigned end)
{
    for (unsigned y = first; y < end; ++y)
    {
        auto result = Observed(Phase::Native, lcd, y);
        if (result.brightness) result.owner = Brightness::InSource;
        Select(Phase::Presentation, lcd, y, y + 1, result);
    }
}

LCDRouteShadow::Source LCDRouteShadow::DisplayMode(unsigned mode)
{
    constexpr Source sources[] = {Source::White, Source::Graphics, Source::VRAM, Source::FIFO};
    return sources[mode & 3];
}

u16 LCDRouteShadow::BrightnessValue(unsigned mode, unsigned factor)
{
    return (mode == 1 || mode == 2) && factor ? u16((mode << 14) | std::min(factor, 16u)) : 0;
}

void LCDRouteShadow::Latch(const GPU& gpu, unsigned line)
{
    if (line >= 192) return;
    if (hybridDemand && gpu.CaptureEnable)
    {
        const u32 control = gpu.CaptureCnt;
        const auto layout = DisplayCaptureLayout::Decode(control);
        if (gpu.VCount < layout.Height() && (gpu.VRAMMap_LCDC & (1u << layout.Bank)))
        {
            const auto mode = (control >> 29) & 3u;
            hybridDemand->guestCapture[line] =
                (mode != 1 ? ((control & (1u << 24)) ? 2 : 1) : 0) |
                (mode != 0 ? ((control & (1u << 25)) ? 8 : 4) : 0);
        }
    }
    for (unsigned engine = 0; engine < 2; ++engine)
    {
        const auto& regs = engine ? gpu.GPU2D_B : gpu.GPU2D_A;
        const unsigned mode = (regs.DispCnt >> 16) & (engine ? 1 : 3);
        const auto source = gpu.ScreensEnabled ? DisplayMode(mode) : Source::Off;
        const auto state = engine ? gpu.MasterBrightnessB : gpu.MasterBrightnessA;
        const u16 brightness = mode && gpu.ScreensEnabled ? BrightnessValue(state >> 14, state & 31) : 0;
        const u8 bank = source == Source::VRAM ? u8((regs.DispCnt >> 18) & 3) : Unknown;
        auto& request = demand[engine ^ unsigned(!gpu.ScreenSwap)][line];
        request = {brightness, source, u8(engine), bank,
                                                            bool(regs.Enabled), bool(regs.ForcedBlank),
                                                            s16(int(gpu.VCount) - int(line))};
        if (source == Source::VRAM)
            request.capture = authority.Read(bank, gpu.VCount, gpu.VRAMMap_LCDC).RelativeTo(line);
    }
}

void LCDRouteShadow::Select(Phase phase, unsigned lcd, unsigned first, unsigned end, Selected value)
{
    if (lcd >= 2 || first >= end || end > 192) return;
    auto& plane = selected[unsigned(phase)][lcd];
    std::fill(plane.begin() + first, plane.begin() + end, value);
}
}
