// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"
#include "WideWindowPolicy.h"
#include "WidePattern.h"
#include <bitset>

namespace melonDS
{
// Text BGs with the ordinary palette. Inspect the source for each draw so
// palette changes and rewritten tilemaps take effect immediately.
struct WideTextCoverSource
{
    const u8* VRAM;
    u32 Mask;
    const u8* Palette;
    u32 Width, Height, Map, Tiles;
    bool EightBit;

    u16 Read16(u32 address) const
    {
        return VRAM[address & Mask] | (VRAM[(address + 1) & Mask] << 8);
    }

    u16 PaletteColor(u32 index) const
    {
        return Palette[index * 2] | (Palette[index * 2 + 1] << 8);
    }

    u32 PixelIndex(u16 tile, u32 x, u32 y) const
    {
        if (tile & 0x400) x = 7 - x;
        if (tile & 0x800) y = 7 - y;
        const u32 pixel = y * 8 + x;
        const u32 offset = Tiles + (tile & 1023) * (EightBit ? 64 : 32);
        const u32 value = VRAM[(offset + (EightBit ? pixel : pixel / 2)) & Mask];
        return EightBit ? value : (value >> ((pixel & 1) * 4)) & 15;
    }

    static constexpr u32 Transparent = 0x10000;

    u32 ColorAt(u32 x, u32 y) const
    {
        x &= Width - 1; y &= Height - 1;
        const u32 block = (x / 256) + (y / 256) * (Width / 256);
        const u32 entry = block * 1024 + ((y & 255) / 8) * 32 + (x & 255) / 8;
        const u16 tile = Read16(Map + entry * 2);
        const u32 index = PixelIndex(tile, x & 7, y & 7);
        return index ? PaletteColor((EightBit ? 0 : (tile >> 12) * 16) + index) : Transparent;
    }

    bool OpaqueAt(u32 x, u32 y) const { return ColorAt(x,y) != Transparent; }

    // FullDex's HG/SS Fly sky can expose one transparent edge pixel.
    // Match the strips just inside both edges before borrowing their color.
    u32 BandColor(u32 left, u32 y) const
    {
        const u32 color = ColorAt(left+1,y);
        if (color == Transparent || ColorAt(left+254,y) != color) return Transparent;
        for (u32 i = 2; i <= 8; ++i)
            if (ColorAt(left+i,y) != color || ColorAt(left+255-i,y) != color) return Transparent;
        for (u32 x : {left,left+255})
        {
            const u32 edge = ColorAt(x,y);
            if (edge != Transparent && edge != color) return Transparent;
        }
        return color;
    }

    // Clouds can interrupt an edge strip inside an isolated, opaque banner.
    // Require opaque samples across the row and a two-thirds majority before
    // borrowing its background colour. Never continue the cloud as a stripe.
    u32 BannerColor(u32 left, u32 y) const
    {
        u32 samples[32];
        u32 candidate = Transparent;
        int votes = 0;
        for (unsigned i = 0; i < 32; ++i)
        {
            const u32 pixel = ColorAt(left + i*8 + 4, y);
            if (pixel == Transparent) return Transparent;
            samples[i] = pixel;
            if (!votes) candidate = pixel;
            votes += pixel == candidate ? 1 : -1;
        }
        return std::count(std::begin(samples), std::end(samples), candidate) >= 22 ? candidate : Transparent;
    }

    bool UniformColor(u32& color) const
    {
        if ((Width != 256 && Width != 512) || (Height != 256 && Height != 512)) return false;
        std::bitset<16384> checked;
        bool found = false;
        for (u32 entry = 0; entry < Width * Height / 64; ++entry)
        {
            const u16 tile = Read16(Map + entry * 2);
            const u32 bank = EightBit ? 0 : tile >> 12;
            const u32 key = (tile & 1023) + bank * 1024;
            if (checked[key]) continue;
            checked[key] = true;
            for (u32 y = 0; y < 8; ++y)
                for (u32 x = 0; x < 8; ++x)
                {
                    const u32 index = PixelIndex(tile, x, y);
                    if (!index) continue;
                    const u32 value = PaletteColor(bank * 16 + index);
                    if (found && value != color) return false;
                    color = value;
                    found = true;
                }
        }
        return found;
    }
};

// FullDex repeats the outer 16 pixels when the next 16 match, or when the
// outer eight repeat. Read the underlying text BG so badges and moving OBJ
// never get copied into the margins, even when they cover the entire tile.
inline bool WideBannerTile(const WideTextCoverSource& source, u32 x, u32 y, int side,
                           std::array<u32,16>& tile, bool& patterned)
{
    bool periodic=true, adjacent=true;
    for (int k=0; k<16; ++k)
    {
        tile[k]=source.ColorAt(x+k,y);
        if (tile[k]==source.Transparent) return false;
        if (k>=8 && tile[k]!=tile[k-8]) periodic=false;
        if (tile[k]!=tile[0]) patterned=true;
    }
    if (periodic) return true;
    for (int k=0; k<16 && adjacent; ++k)
        adjacent=tile[k]==source.ColorAt(x+k+(side?-16:16),y);
    return adjacent;
}

template<typename Row,typename WindowPixel>
std::array<u16,2> WideBannerPermissions(const Row& row, int y, WindowPixel windowPixel)
{
    std::array<u16,2> result;
    for (int side=0; side<2; ++side)
    {
        const int x=side?255:0;
        u32 permission=WideWindowPermissions(row,x,row.OBJWindowEnabled!=0);
        if (permission==0x100 && (row.OBJWindowEnabled&1))
        {
            const int inside=windowPixel(x,y);
            if (inside>=0) permission=(row.WinRegs>>(inside?8:0))&63;
        }
        result[side]=permission;
    }
    return result;
}

// A higher text layer can be enabled but entirely transparent at this edge.
// Unknown sources (including 3D and mosaics) cannot establish that proof.
template<typename Row>
bool WideBannerVisible(const WideTextCoverSource (&sources)[4], const Row& row,
                       int layer, int edge, u32 permissions)
{
    if (permissions==0x100 || !(permissions&(1u<<layer)) || row.BGPrio[layer]==~0u) return false;
    for (int bg=0; bg<4; ++bg)
    {
        if (bg==layer || !(permissions&(1u<<bg)) || row.BGPrio[bg]>row.BGPrio[layer] ||
            (row.BGPrio[bg]==row.BGPrio[layer] && bg>layer)) continue;
        if (!sources[bg].VRAM || row.BGMosaicEnable[bg] ||
            sources[bg].OpaqueAt(row.BGOffset[bg][0]+edge,row.BGOffset[bg][1])) return false;
    }
    return true;
}

template<typename Row>
void BuildWidePatternBands(const WideTextCoverSource (&sources)[4], const Row* rows, int layer,
                          const WidePatternPermissions& permissions, int ystart, int yend, WidePatternRows& output)
{
    const auto& source=sources[layer];
    // Validate the whole band, including flat strokes. One nonrepeating
    // border or arrow disqualifies its neighboring rows too. Examine source
    // rows beyond this draw batch so splitting a draw cannot hide a border.
    constexpr int maxHeight=100;
    for (int side=0; side<2; ++side)
    {
        int bandEnd=-1;
        u32 bandX=0, bandScroll=0;
        bool valid=false;
        for (int y=ystart; y<yend; ++y)
        {
            const auto& row=rows[y];
            const int edge=side?255:0;
            const u32 region=permissions[y][side];
            // The OBJ window can outlast the banner at either edge. When it
            // toggles only this BG, restore independently proven scenery even
            // on a frame (or draw batch) with no visible banner on this side.
            if (!output[y].Policy[side] && (row.OBJWindowEnabled&1) && row.Enable3D &&
                (((row.WinRegs>>8)^row.WinRegs)&63)==(1u<<layer) &&
                WideBannerVisible(sources,row,0,edge,region))
                output[y].Policy[side]=MakeWideWindowPolicy(row,0,edge,true,false,-1,0,region);
            if (!row.Enable3D || row.BGPrio[0]==~0u || row.BGMosaicEnable[layer] ||
                !WideBannerVisible(sources,row,layer,edge,region)) continue;
            const u32 policy=MakeWideWindowPolicy(row,0,edge,row.OBJWindowEnabled!=0,false,layer,0,region);
            if ((policy&3u)!=1u) continue;
            const u32 x=row.BGOffset[layer][0]+(side?240:0);
            const u32 scroll=u32(row.BGOffset[layer][1])-y;
            const u32 outer=x+(side?15:0);
            if (!source.OpaqueAt(outer,scroll+y)) continue;
            std::array<u32,16> tile;
            if (y>=bandEnd || x!=bandX || scroll!=bandScroll)
            {
                bandX=x; bandScroll=scroll;
                int first=y;
                while (first>0 && y-first<maxHeight && source.OpaqueAt(outer,scroll+first-1)) --first;
                bandEnd=y+1;
                while (bandEnd<192 && source.OpaqueAt(outer,scroll+bandEnd)) ++bandEnd;
                bool pattern=false;
                valid=bandEnd-first<=maxHeight;
                for (int line=first; valid && line<bandEnd; ++line)
                    valid=WideBannerTile(source,x,scroll+line,side,tile,pattern);
                valid=valid && pattern;
            }
            if (!valid) continue;
            auto& result=output[y];
            result.Policy[side]=policy;
            for (int k=0; k<8; ++k)
                result.Colors[side][k]=source.ColorAt(x+2*k,scroll+y) | (source.ColorAt(x+2*k+1,scroll+y)<<16);
        }
    }
}

template<typename Row>
int WideBannerWindow(const Row& row)
{
    const int window = row.WinMask == 2 ? 0 : row.WinMask == 16 ? 1 : -1;
    if (window < 0 || row.WinPos[window*2] > 1 || row.WinPos[window*2+1] != 255 ||
        !(row.WinRegs & 1) || (!(row.OBJWindowEnabled & 2u) && ((row.WinRegs >> 8) & 255) != 255))
        return -1;
    return window;
}

// Perimeter admission and composition are shared; source lifetime, capture
// provenance and sprite storage are supplied by each renderer.
template<typename Row,typename SpriteOverlap>
void BuildWideTextCoverPolicies(const WideTextCoverSource& source,const Row* rows,int layer,u32 color,
    int ystart,int yend,u32 (&policies)[192][2],u32 (*verticalPolicies)[2],SpriteOverlap spriteOverlaps)
{
    auto policyAt = [&](int x, int y, u32 coverColor, u32 verticalOBJProof = 0, int windowPermissions = -1) -> u32
    {
        const auto& row = rows[y];
        if (row.BGMosaicEnable[layer] || row.BGPrio[layer] == 0xFFFFFFFFu) return 0;
        const u32 permissions = windowPermissions >= 0 ? u32(windowPermissions) :
            WideWindowPermissions(row, x, row.OBJWindowEnabled != 0, verticalOBJProof);
        if (permissions == 0x100 || !(permissions & (1u << layer))) return 0;
        for (int other = 0; other < 4; ++other)
            if (other != layer && (permissions & (1u << other)) &&
                (row.BGPrio[other] < row.BGPrio[layer] ||
                 (row.BGPrio[other] == row.BGPrio[layer] && other < layer))) return 0;
        // Sprite bounds are conservative, including transparent texels.
        // An isolated banner supplies only the BG colour in the margins.
        // Native sprites (including its moving clouds) stay in the center.
        if (windowPermissions < 0 && row.EnableOBJ && (permissions & (1u << 4)))
            if (spriteOverlaps(x,y,false)) return 0;
        return MakeWideWindowPolicy(row, 0, x, row.OBJWindowEnabled != 0, false, layer, coverColor,
            verticalOBJProof || windowPermissions >= 0 ? static_cast<int>(permissions) : -1);
    };
    int bandEnd = -1;
    u32 bandX = 0, bandScroll = 0;
    bool tall = false;
    for (int y = ystart; y < yend; ++y)
    {
        const auto& row = rows[y];
        if (row.BGMosaicEnable[layer] || row.BGPrio[layer] == 0xFFFFFFFFu) continue;
        // Require opaque coverage at both native edges on this row;
        // a one-sided panel is insufficient. Interior holes are allowed.
        const u32 left = row.BGOffset[layer][0], sy = row.BGOffset[layer][1];
        // A nearly full-width hardware window can select one text BG and
        // disable 3D just for a banner (the SoulSilver Fly animation).
        // Continue its interior permissions across the single omitted column
        // only when this layer really paints both ends of the native row.
        int bannerPermissions = -1;
        const int window = WideBannerWindow(row);
        if (window >= 0 && !(row.WinRegs & (1u << layer)) &&
            source.OpaqueAt(left,sy) && source.OpaqueAt(left+255,sy))
        {
            const u32 inside = (row.WinRegs >> (24-window*8)) & 63;
            if ((inside & 15u) == (1u << layer)) bannerPermissions = int(inside);
        }
        u32 rowColor = color;
        if (color == WideTextCoverSource::Transparent || !source.OpaqueAt(left,sy) || !source.OpaqueAt(left+255,sy))
        {
            rowColor = source.BandColor(left,sy);
            if (rowColor == WideTextCoverSource::Transparent && bannerPermissions >= 0)
                rowColor = source.BannerColor(left,sy);
            if (rowColor == WideTextCoverSource::Transparent) continue;
            // A dialogue frame can have long horizontal strokes too. Only
            // continue unwindowed artwork when its strips span over 100 rows.
            if (bannerPermissions < 0 && (y >= bandEnd || left != bandX || sy-y != bandScroll))
            {
                int above = 0, below = 0;
                while (below < 191-y && source.BandColor(left,sy+below+1) != WideTextCoverSource::Transparent) ++below;
                while (above < y && above+below < 100 && source.BandColor(left,sy-above-1) != WideTextCoverSource::Transparent) ++above;
                bandX = left;
                bandScroll = sy-y;
                bandEnd = y+below+1;
                tall = above+below >= 100;
            }
            if (!tall && bannerPermissions < 0) continue;
        }
        for (int side = 0; side < 2; ++side)
        {
            const int x = side ? 255 : 0;
            u32 policy = policyAt(x, y, rowColor, 0, bannerPermissions);
            if (!policy) continue;
            // FullDex's Fly overlap: continue an admitted 2D band one pixel
            // inward if that column alone exposes BG0. Prove the layer using
            // the window, text tile and priority data before covering it.
            const u32 outside = WideWindowPermissions(row, x, row.OBJWindowEnabled != 0);
            if ((policy & 3u) == 1 && row.Enable3D && row.BGPrio[0] != ~0u &&
                (outside & 1u) && (!(outside & (1u << layer)) || !source.OpaqueAt(left+x,sy)) &&
                !(row.EnableOBJ && (outside & 16u) && spriteOverlaps(x,y,true)))
            {
                bool exposed = true;
                for (int bg = 1; bg < 4; ++bg)
                    if (bg != layer && (outside & (1u << bg)) && row.BGPrio[bg] < row.BGPrio[0])
                        exposed = false;
                for (int i = 1; exposed && i <= 8; ++i)
                {
                    const int inner = side ? 255-i : i;
                    exposed = (WideWindowPermissions(row, inner, row.OBJWindowEnabled != 0) & (1u << layer)) &&
                              source.OpaqueAt(left+inner,sy);
                }
                if (exposed) policy |= WideCoverEdgePixel;
            }
            policies[y][side] = policy;
        }
    }
    if (!verticalPolicies || color == WideTextCoverSource::Transparent) return;
    for (int x = 0; x < 256; ++x)
    {
        const auto& top = rows[0];
        const auto& bottom = rows[191];
        // A uniform source can contain transparent holes. Prove this
        // column at both ends independently of the left/right row proof.
        if (!source.OpaqueAt(top.BGOffset[layer][0] + x, top.BGOffset[layer][1]) ||
            !source.OpaqueAt(bottom.BGOffset[layer][0] + x, bottom.BGOffset[layer][1])) continue;
        for (int side = 0; side < 2; ++side)
        {
            const int y = side ? 191 : 0;
            if (y < ystart || y >= yend) continue;
            if (const u32 policy = policyAt(x, y, color, side ? WideOBJClearBottom : WideOBJClearTop))
                verticalPolicies[x][side] = policy;
        }
    }

}
}
