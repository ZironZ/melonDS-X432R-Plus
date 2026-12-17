// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "DisplayCaptureLayout.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <vector>

namespace melonDS
{
// A game can read an enhanced direct capture back, mix its native words
// with a bitmap in RAM, and scan out the result via LCDC. Only the LCD can
// reuse the enhanced endpoint. Neither capture storage nor VRAM is modified.
class CaptureCrossfade
{
public:
    static constexpr u32 Pixels = 256 * 192;
    static constexpr u32 Bytes = Pixels * sizeof(u16);

    // Same rounding and scanline boundaries on both graphics APIs.
    static constexpr char Shader[] = R"(
uvec3 crossfade(uvec3 a, uvec3 b, uvec2 pos, uvec4 cuts, uvec2 weights)
{
    uvec2 native = pos / cuts.w;
    uint pixel = native.y * 256u + native.x;
    uint phase = uint(pixel >= cuts.x) + uint(pixel >= cuts.y) + uint(pixel >= cuts.z);
    uint w = weights[phase & 1u];
    return (a * (32u - w) + b * w + 16u) >> 5u;
}
)";

    struct Blend
    {
        // Native pixel indices of changes between two consecutive weights.
        // A write racing scanout can also split the boundary row itself.
        std::array<u32, 3> Cuts {Pixels, Pixels, Pixels};
        u32 Initial = 0, Alternate = 0;
        bool First = false;
    };

    void Reset()
    {
        Bank = Screen = -1;
        Source.clear();
        Bitmap.clear();
        Last.clear();
        Weight = 0;
    }

    void Capture(u32 bank, u32 start, u32 size, u32 control)
    {
        Reset();
        const auto sources = DisplayCaptureLayout::DecodeSources(control);
        if (!start && size == 3 && sources.Direct3D && sources.Mode == 0)
            Bank = int(bank);
    }

    bool Watching() const { return Bank >= 0; }
    bool Displaying() const { return Screen >= 0; }
    bool Armed() const { return !Source.empty(); }

    void Displayed(u32 bank, u32 screen)
    {
        if (Bank == int(bank) && !Armed()) Screen = int(screen);
        else Reset();
    }

    // Called only on invalidation of a complete bank, before the CPU write.
    void OnSync(u32 bank, u32 start, u32 size, bool complete, bool invalidate,
                CaptureSync reason, const u8* native)
    {
        if (Bank != int(bank) || !invalidate) return;
        if (!complete || start || size != 3 || reason != CaptureSync::BeforeWrite)
            return Reset();
        if (Screen < 0 || Armed()) return Reset();
        Source.resize(Pixels);
        std::memcpy(Source.data(), native, Bytes);
    }

    // Feed the actual latched scanlines, never a later snapshot of VRAM.
    template<class Row>
    std::optional<Blend> Observe(u32 bank, u32 screen, Row row, const u8* ram, u32 ramBytes)
    {
        if (Bank != int(bank) || Screen != int(screen) || !Armed()) return Reject();
        Current.resize(Pixels);
        for (u32 y = 0; y < 192; ++y)
            std::memcpy(Current.data() + 256*y, row(y), 512);

        if (!Last.empty() && std::memcmp(Last.data(), Current.data(), Bytes) == 0)
            return Previous;

        Blend plan;
        if (Bitmap.empty())
        {
            if (!FindBitmap(ram, ramBytes)) return Reject();
            plan.First = true;
            plan.Initial = plan.Alternate = Weight;
        }
        else if (!MatchScanout(plan))
            return Reject();

        Last.swap(Current);
        Previous = plan;
        Previous.First = false;
        return plan;
    }

    // Raw VRAM display expands each five-bit code to an even RGB6 code.
    // GL filters the expanded LCD. Vulkan filters shifted BGRA before its
    // normal LCD expansion pass.
    void WriteBitmap(u32* output, bool bgra) const
    {
        for (u32 i = 0; i < Pixels; ++i)
        {
            const u32 c = Bitmap[i];
            const u32 r = (c & 31) << 3, g = ((c >> 5) & 31) << 3, b = ((c >> 10) & 31) << 3;
            const u32 rgb = r | (g << 8) | (b << 16);
            output[i] = 0xff000000u | (bgra ? b | (g << 8) | (r << 16) : rgb | ((rgb >> 6) & 0x030303u));
        }
    }

private:
    int Bank = -1, Screen = -1;
    std::vector<u16> Source, Bitmap, Current, Last;
    Blend Previous;
    u32 Weight = 0; // contribution of the bitmap, in thirty-seconds

    std::optional<Blend> Reject() { Reset(); return {}; }

    // Each product fits in ten bits. The LCD ignores the alpha bit.
    static u32 Lanes(u32 c) { return (c & 31) | ((c & 992) << 5) | ((c & 31744) << 10); }
    static bool Matches(u16 a, u16 b, u16 result, u32 weight)
    {
        return ((Lanes(a) * (32-weight) + Lanes(b) * weight) >> 5 & 0x01f07c1fu) == Lanes(result);
    }

    // Only after an intact displayed capture is read and replaced. Infer
    // the smallest possible step from RGB555 bounds. If it is ambiguous or
    // no bitmap proves that step, keep ordinary scaling for the transition.
    bool FindBitmap(const u8* ram, u32 ramBytes)
    {
        if (!ram || ramBytes < Bytes) return false;
        u32 weight = 0, changed = 0;
        for (u32 i = 0; i < Pixels; i += 17)
        {
            if (!((Source[i] ^ Current[i]) & 0x7fff)) continue;
            ++changed;
            for (int shift : {0, 5, 10})
            {
                int a = (Source[i] >> shift) & 31, c = (Current[i] >> shift) & 31;
                if (c > a) weight = std::max(weight, u32(((c-a)*32 + 30-a)/(31-a)));
                if (c < a) weight = std::max(weight, u32(((a-c-1)*32)/a + 1));
            }
        }
        if (weight < 2 || weight > 16 || changed < Pixels/68) return false;

        // No game addresses or recurring RAM scan. Probe aligned candidates
        // once on entry, bounding the work even for repetitive input.
        u32 budget = 4 * Pixels;
        for (u32 offset = 0; offset <= ramBytes - Bytes; offset += 4)
        {
            const auto matches = [&](u32 i) {
                u16 b;
                std::memcpy(&b, ram + offset + 2*i, sizeof(b));
                return Matches(Source[i], b, Current[i], weight);
            };
            if (!matches(0) || !matches(16383) || !matches(32768) || !matches(Pixels-1)) continue;
            u32 i = 0;
            for (; i < Pixels; ++i)
            {
                if (!budget--) return false;
                if (!matches((i * 7919) % Pixels)) break;
            }
            if (i != Pixels) continue;
            Bitmap.resize(Pixels);
            std::memcpy(Bitmap.data(), ram + offset, Bytes);
            Weight = weight;
            return true;
        }
        return false;
    }

    bool MatchScanout(Blend& plan)
    {
        const auto matches = [&](u32 i, u32 k) { return Matches(Source[i], Bitmap[i], Current[i], k); };
        // All pixels that contradict the preceding weight must agree on
        // exactly one other coefficient. Reject a local edit or third layer.
        u64 possible = (u64(1) << 33) - 1;
        u32 changes = 0;
        for (u32 i = 0; i < Pixels; ++i)
        {
            if (matches(i, Weight)) continue;
            ++changes;
            for (u64 bits = possible; bits; bits &= bits-1)
            {
                const u32 k = __builtin_ctzll(bits);
                if (!matches(i, k)) possible &= ~(u64(1) << k);
            }
            if (!possible) return false;
        }
        plan.Initial = plan.Alternate = Weight;
        if (!changes) return true;
        if (changes < 256 || (possible & (possible-1))) return false;
        const u32 next = __builtin_ctzll(possible);
        u32 active = Weight, cuts = 0;
        for (u32 i = 0; i < Pixels; ++i)
        {
            if (matches(i, active)) continue;
            if (cuts == plan.Cuts.size()) return false;
            plan.Cuts[cuts++] = i;
            active = active == Weight ? next : Weight;
        }
        plan.Alternate = next;
        Weight = next;
        return true;
    }
};
}
