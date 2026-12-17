// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "Profile.h"
#include "RomModules.h"

namespace melonDS::WideGamePatches
{
// Overlay 0 camera entry points from spirit-tracks-recomp (6228697b).
// zeldaret/st's usa, eur and eur1 ov000 relocations identify the literal
// targets for the initialization flags, visibility table and final main pointer.
struct SpiritTracksCamera
{
    u32 Function, Guards, Table, MainLiteral;
};
inline constexpr SpiritTracksCamera SpiritTracksUSA{0x020764A0, 0x020B5350, 0x020B2430, 0x0203E93C};
inline constexpr SpiritTracksCamera SpiritTracksEUR{0x020764C0, 0x020B5370, 0x020B2450, 0x0203E964};
inline constexpr SpiritTracksCamera SpiritTracksEUR1{0x020764F4, 0x020B53B8, 0x020B2490, 0x0203E964};

inline constexpr SpiritTracksCamera SpiritTracksUSA1{0x020764D4, 0x020B5398, 0x020B2470, 0x0203E93C};
inline constexpr SpiritTracksCamera SpiritTracksJPN{0x02077B78, 0x020B6B78, 0x020B3C50, 0x0203FEB0};

// Additional whole-dump fingerprints from zeldaret/st's st_eur1.sha1.
inline constexpr RomSHA1 SpiritTracksEUR1AlternateHashes[] = {
    {0xB9,0x09,0x6F,0x46,0xE9,0x16,0x37,0x50,0xA9,0xE3,
     0xF6,0xC2,0xFC,0x07,0x58,0xE6,0x09,0x4B,0x61,0x35},
    {0xB0,0x28,0x8A,0x88,0x04,0x98,0xC1,0x25,0x08,0xE5,
     0x3F,0x43,0x73,0x08,0x5E,0xB8,0x89,0x55,0xE1,0x4B},
    {0x4E,0xFB,0xFF,0x9A,0x26,0x3F,0xE6,0x22,0xF3,0xF7,
     0xE7,0xCF,0xB7,0xBE,0xA8,0x04,0x6B,0x86,0xE5,0x7D},
    {0x52,0xD7,0xF2,0x22,0x55,0xD5,0xD8,0x6F,0xC4,0x0D,
     0x3A,0x43,0xC7,0xDE,0x96,0x9E,0x03,0x65,0xFF,0x7D}};

// Both camera functions reference the same table. Check both literal pools
// while outside the functions, then adjust the reciprocal and its Q12 square.
template<typename Read,typename Write>
bool ApplySpiritTracksPlanes(const SpiritTracksCamera& camera,int width,u32 pc,Read read,Write write)
{
    const u32 fn=camera.Function, guards=camera.Guards, table=camera.Table;
    // The preceding camera function is 0x1DC bytes. Account for the ARM
    // pipeline PC (+8) at the end of the 0x1D4-byte hooked function.
    if (width<256 || width>768 || width%2 || (pc>=fn-0x1DC && pc<fn+0x1D4+8)) return false;
    if (read(fn-0x0C)!=guards || read(fn-0x08)!=table ||
        read(fn+0x1C8)!=guards || read(fn+0x1CC)!=table || read(fn+0x1D0)!=camera.MainLiteral)
        return false;
    // Wait for the game to finish initializing both words. Only update
    // the completed pair, including a valid value retained in a save state.
    if (!(read(guards+8)&1) || !(read(guards+12)&1)) return false;
    auto inverse=[](u32 w){return (192u*4096+w/2)/w;};
    auto square=[](u32 v){return (v*v+2048)>>12;};
    const u32 old=read(table+4), desired=inverse(width);
    if (old==desired || old<1024 || old>3072 || read(table)!=square(old)) return false;
    const u32 oldWidth=(192u*4096+old/2)/old;
    if (oldWidth%2 || inverse(oldWidth)!=old) return false;
    write(table,square(desired));
    write(table+4,desired);
    return true;
}

inline bool MatchesFix(Bytes rom, const NDSHeader& h, const SpiritTracksCamera* camera)
{
    Module overlay;
    if (!LoadOverlay(rom, h, 0, overlay)) return false;
    const u32 fn = camera->Function;
    if (!overlay.View().Contains(fn-0x1DC-overlay.Base, 0x3B0)) return false;
    for (const u32 pool : {fn-12, fn+0x1C8})
    {
        if (overlay.Read(pool) != camera->Guards || overlay.Read(pool+4) != camera->Table ||
            overlay.Read(pool+8) != camera->MainLiteral) return false;
        for (u32 i = 0; i < 12; i += 4) PutWord(overlay, pool+i, 0);
    }
    // Canonicalize the two camera routines' BLs to absolute ITCM targets.
    // All other instructions, including the call between them, match exactly.
    for (const int offset : {-0x188,-0x17C,-0x14C,-0x140,-0xBC,-0xB8,-0x78,-0x74,
                              0x9C,0xA0,0xE8,0xEC,0xFC,0x100})
    {
        const u32 pc = fn + offset, word = overlay.Read(pc);
        if (word >> 24 != 0xEB) return false;
        const u32 delta = (word & 0xFFFFFF) << 2;
        PutWord(overlay, pc, pc + 8 + delta - ((delta & 0x2000000) ? 0x4000000 : 0));
    }
    return overlay.Matches(fn-0x1DC, 0x3B0, 0x9133F566);
}


template<class Read, class Write>
FrameUpdate ApplyFrame(const SpiritTracksCamera* layout, bool enabled, int width, int, u32 pc, Read read, Write write)
{
    // Restore the native camera table when the fix is disabled.
    if (ApplySpiritTracksPlanes(*layout, enabled ? width : 256, pc, read, write))
        return {1, "Spirit Tracks actor visibility table updated"};
    return {};
}

inline constexpr VisibilityProfile SpiritTracksProfiles[] = {
    {"Zelda: Spirit Tracks", "BKIE", 1, 0, {}, {},
        &SpiritTracksUSA1},
    {"Zelda: Spirit Tracks", "BKIJ", 0, 0, {}, {},
        &SpiritTracksJPN},
    {"Zelda: Spirit Tracks", "BKIE", 0, 134217728,
        {0x1F,0x09,0x21,0xB5,0xE9,0x9D,0xB9,0xD9,0x2D,0x24,
         0x71,0x0F,0x1B,0x00,0x4E,0x4F,0x3C,0x99,0x7B,0x73},
        {0x72,0x11,0x55,0xB3,0x51,0x87,0x96,0x55,0xBB,0x50,
         0xAD,0x5C,0xA6,0x77,0x2C,0x91,0x6C,0x50,0x11,0x12},
        &SpiritTracksUSA},
    {"Zelda: Spirit Tracks", "BKIP", 0, 134217728,
        {0x9E,0x99,0xCC,0x80,0x3A,0x14,0xCE,0x03,0x8E,0xB9,
         0x08,0xDB,0x58,0x54,0x31,0xF8,0x25,0x4F,0x09,0xEE},
        {0x69,0x80,0x6C,0xD8,0xD7,0xBD,0x10,0x40,0x25,0x68,
         0xDC,0x36,0x06,0x4E,0xE5,0xB9,0xD3,0x12,0xA9,0x4F},
        &SpiritTracksEUR},
    {"Zelda: Spirit Tracks", "BKIP", 1, 134217728,
        {0xDC,0xB2,0x21,0xA8,0x9A,0xCB,0x89,0x45,0x03,0xA4,
         0x61,0xC2,0xC7,0xD4,0xCF,0xDA,0xD9,0xA0,0x6B,0x68},
        {0x58,0x00,0x4E,0x1B,0x3D,0x98,0x04,0x37,0x4A,0x73,
         0x1B,0x9F,0x4A,0xA8,0x1E,0x9C,0x3D,0xAC,0xBD,0x67},
        &SpiritTracksEUR1,
        SpiritTracksEUR1AlternateHashes, std::size(SpiritTracksEUR1AlternateHashes)}
};
}
