// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "Profile.h"
#include "RomModules.h"

namespace melonDS::WideGamePatches
{
inline constexpr WordPatch LegacyZeldaCull[] = {
    {0x02088014,0xE92D41F8,0xE3A00001}, {0x02088018,0xE24DD00C,0xE12FFF1E}};
// Phantom Hourglass also computes a map-cell window by unprojecting the four
// native screen corners onto two ground planes (0208A404). Its scenery drawing
// loop at 02111BF0 only visits that window, independently of the sphere test.
// Expand those corners, retaining the game's camera transform, grid conversion,
// world clamps and one-cell drawing padding. Do not draw the entire map.
inline constexpr WordPatch ZeldaCameraSites[] = {
    {0x0208A488,0xE3A00000,0}, {0x0208A4AC,0xE1A01000,0},
    {0x0208A4B0,0xE1A02000,0}, {0x0208A4B4,0xE58D0014,0},
    {0x0208A4C8,0xE3A01000,0}, {0x0208A4EC,0xE1A02001,0},
    {0x0208A4F0,0xE58D1014,0}, {0x0208A4F4,0xE3A000FF,0},
    {0x0208A528,0xE3A00000,0}, {0x0208A52C,0xE58D0014,0},
    {0x0208A530,0xE3A010BF,0}, {0x0208A534,0xE1A02000,0},
    {0x0208A570,0xE3A000FF,0}, {0x0208A574,0xE3A010BF,0},
    {0x0208A608,0xE1A01000,0}, {0x0208A610,0xE58D0014,0},
    {0x0208A644,0xE3A01000,0}, {0x0208A64C,0xE58D1014,0},
    {0x0208A650,0xE3A000FF,0}, {0x0208A68C,0xE58D0014,0},
    {0x0208A690,0xE3A010BF,0}, {0x0208A6CC,0xE58D0014,0},
    {0x0208A6D0,0xE3A000FF,0}, {0x0208A6D4,0xE3A010BF,0}};

constexpr u32 RotateRight(u32 value, unsigned bits)
{
    return bits ? (value >> bits) | (value << (32-bits)) : value;
}
constexpr u32 CornerMove(int value)
{
    // ARMv5 MOV/MVN immediates are rotated bytes. Round the requested corner
    // outward when necessary, rather than accidentally shortening the view.
    u32 magnitude = value < 0 ? u32(-value-1) : u32(value);
    for (;; ++magnitude)
        for (unsigned rotation=0; rotation<16; ++rotation)
        {
            const u32 immediate = RotateRight(magnitude, (32-rotation*2)&31);
            if (immediate <= 255)
                return (value < 0 ? 0xE3E00000 : 0xE3A00000) | (rotation<<8) | immediate;
        }
}
inline auto ZeldaCameraWords(u32 left, u32 top, u32 right, u32 bottom)
{
    // Preserve the zero stack argument to 01FFB7EC. The second four calls
    // reuse that argument: the helper reads it but never writes it. R0/R1 may
    // now be negative, so they must not also supply the zero argument.
    return std::array<u32,24>{left,top|0x1000,0xE3A02000,0xE58D2014,
        top|0x1000,0xE3A02000,0xE58D2014,right,
        0xE3A02000,0xE58D2014,bottom|0x1000,left,
        right,bottom|0x1000,top|0x1000,left,
        top|0x1000,0xE1A00000,right,left,bottom|0x1000,
        right,0xE1A00000,bottom|0x1000};
}
inline auto BuildZeldaCameraWords(int width, int height)
{
    return ZeldaCameraWords(CornerMove(-(width-256)/2), CornerMove(-(height-192)/2),
        CornerMove(255+(width-256)/2), CornerMove(191+(height-192)/2));
}
inline bool ValidCornerMove(u32 word, int minimum, int maximum)
{
    const u32 opcode = word & 0xFFFFF000;
    if (opcode != 0xE3A00000 && opcode != 0xE3E00000) return false;
    const u32 immediate = RotateRight(word&255, ((word>>8)&15)*2);
    const s32 value = opcode == 0xE3E00000 ? s32(~immediate) : s32(immediate);
    return value >= minimum && value <= maximum;
}

// AZEE overlay 0 builds four normalized sphere-test planes at camera+0x10C.
// Scale the two Q12 division numerators local to this calculation. The game
// keeps its camera aspect and its projection/unprojection matrices for touch.
// The resulting vertical slope scales by 192/height, horizontal by 256/width.
// Round each positive numerator down to an ARM MOV immediate so actors exactly
// on the expanded boundary are retained.
constexpr u32 PlaneNumerator(u32 value)
{
    u32 shift=0;
    while ((value>>shift)>255) shift+=2;
    return CornerMove((value>>shift)<<shift);
}

// The three overlay 0 routines move together within each regional build.
struct PhantomCamera
{
    s32 Offset;
    u32 HorizontalCall, VerticalCall;
    bool MigrateLegacyCull;
    u32 PlaneCRC, SphereCRC, MapWindowCRC;
};
inline constexpr PhantomCamera PhantomUSA{0, 0xEBFDCA15, 0xEBFDCA04, true, 0xDD094303, 0x35911B15, 0xFE302F3A};
inline constexpr PhantomCamera PhantomEUR{0x60, 0xEBFDC9FD, 0xEBFDC9EC, false, 0x0E3CDDEC, 0xF772E6EA, 0x65E99A9E};

inline constexpr PhantomCamera PhantomJPN{-0x330, 0xEBFDCAE1, 0xEBFDCAD0, false, 0x7C1961A9, 0xC1AFF976, 0xD1DEA0C8};
inline constexpr PhantomCamera PhantomJPN1{-0x60, 0xEBFDCA2D, 0xEBFDCA1C, false, 0xA336E17F, 0xD4CF5D6F, 0x1CD8025E};
inline constexpr PhantomCamera PhantomKOR{0xCE4, 0xEBFDC6DC, 0xEBFDC6CB, false, 0xBA6C212D, 0x5AF08EA8, 0x024B5E8B};

template<typename Read,typename Write>
bool ApplyPhantomPlanes(const PhantomCamera& layout,int width,int height,u32 pc,Read read,Write write)
{
    const u32 camera=0x02087070+layout.Offset, horizontal=camera+0x10, vertical=camera+0x54;
    if (width<256 || width>768 || height<192 || height>768 ||
        (pc>=camera && pc<0x02087210+layout.Offset) || (pc>=0x02088014+layout.Offset && pc<0x020880A0+layout.Offset)) return false;
    if (read(camera)!=0xE92D4FF0 || read(horizontal-4)!=0xE5991008 ||
        read(horizontal+4)!=layout.HorizontalCall || read(vertical+4)!=layout.VerticalCall) return false;
    const u32 h=read(horizontal), v=read(vertical);
    if (!ValidCornerMove(h,1360,16384) || !ValidCornerMove(v,1024,4096)) return false;
    const u32 first=read(LegacyZeldaCull[0].Address+layout.Offset), second=read(LegacyZeldaCull[1].Address+layout.Offset);
    const bool legacy=layout.MigrateLegacyCull && first==LegacyZeldaCull[0].Replacement && second==LegacyZeldaCull[1].Replacement;
    if (!legacy && (first!=LegacyZeldaCull[0].Original || second!=LegacyZeldaCull[1].Original)) return false;
    if (legacy) for (const auto& word:LegacyZeldaCull) write(word.Address,word.Original);
    const u32 desiredH=PlaneNumerator(4096u*256*height/(192u*width));
    const u32 desiredV=PlaneNumerator(4096u*192/height);
    if (h!=desiredH) write(horizontal,desiredH);
    if (v!=desiredV) write(vertical,desiredV);
    return legacy || h!=desiredH || v!=desiredV;
}
template<typename Read, typename Write>
bool ApplyZeldaCameraFix(const PhantomCamera& layout, int width, int height, u32 arm9PC, Read read, Write write)
{
    if (width < 256 || width > 768 || height < 192 || height > 768 ||
        width%2 || height%2 || (width==256 && height==192)) return false;
    // Changing half of this calculation while it is executing would mix the
    // old and new corners. Retry outside the entire function, not just entry.
    if (arm9PC >= 0x0208A404+layout.Offset && arm9PC < 0x0208A7E8+layout.Offset) return false;
    const auto desired = BuildZeldaCameraWords(width,height);
    std::array<u32,24> current;
    bool original = true;
    for (unsigned i=0; i<current.size(); ++i)
    {
        current[i] = read(ZeldaCameraSites[i].Address+layout.Offset);
        original &= current[i] == ZeldaCameraSites[i].Original;
    }
    if (current == desired) return false;
    if (!original)
    {
        // Recognize a complete previous version of our generated patch. This
        // supports saved states made at another FOV without accepting a mixed
        // or conflicting patch, or depending on host-side ownership history.
        const u32 left=current[0], top=current[1]&~0x1000u;
        const u32 right=current[7], bottom=current[10]&~0x1000u;
        if (!ValidCornerMove(left,-260,0) || !ValidCornerMove(top,-292,0) ||
            !ValidCornerMove(right,255,512) || !ValidCornerMove(bottom,191,484) ||
            current != ZeldaCameraWords(left,top,right,bottom)) return false;
    }
    for (unsigned i=0; i<current.size(); ++i)
        if (current[i] != desired[i]) write(ZeldaCameraSites[i].Address+layout.Offset,desired[i]);
    return true;
}

inline bool MatchesFix(Bytes rom, const NDSHeader& h, const PhantomCamera* camera)
{
    Module overlay;
    if (!LoadOverlay(rom, h, 0, overlay)) return false;
    const s32 shift = camera->Offset;
    return overlay.Matches(0x02087070+shift, 0x1A0, camera->PlaneCRC) &&
           overlay.Matches(0x02088014+shift, 0x8C, camera->SphereCRC) &&
           overlay.Matches(0x0208A404+shift, 0x3E4, camera->MapWindowCRC);
}

template<class Read, class Write>
FrameUpdate ApplyFrame(const PhantomCamera* layout, bool enabled, int width, int height, u32 pc, Read read, Write write)
{
    if (!enabled) return {};
    u32 mask = 0;
    if (ApplyPhantomPlanes(*layout, width, height, pc, read, write)) mask |= 0x40;
    if (ApplyZeldaCameraFix(*layout, width, height, pc, read, write)) mask |= 0x80;
    return {mask};
}

inline constexpr VisibilityProfile PhantomHourglassProfiles[] = {
    {"Zelda: Phantom Hourglass", "AZEE", 0, 0, {}, {},
        &PhantomUSA},
    {"Zelda: Phantom Hourglass", "AZEP", 0, 0x08000000,
        {0x02,0xBE,0x55,0xDB,0x55,0xCF,0x25,0x4B,0xD0,0x64,
         0xD2,0xB3,0xEB,0x36,0x8B,0x92,0xA5,0xB4,0x15,0x6D},
        {0x65,0x4F,0x03,0xE8,0x79,0x42,0xAF,0xE0,0x76,0x6E,
         0x42,0x00,0x52,0xD7,0x18,0x91,0x5B,0x7E,0x42,0x76},
        &PhantomEUR},
    {"Zelda: Phantom Hourglass", "AZEJ", 0, 0, {}, {},
        &PhantomJPN},
    {"Zelda: Phantom Hourglass", "AZEJ", 1, 0, {}, {},
        &PhantomJPN1},
    {"Zelda: Phantom Hourglass", "AZEK", 0, 0, {}, {},
        &PhantomKOR}
};
}
