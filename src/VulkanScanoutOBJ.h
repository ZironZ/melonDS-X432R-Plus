// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "GPU2D.h"
#include "OBJSourceLayout.h"
#include "LocalizedOBJPresentation.h"
#include <array>
#include <cstring>

namespace melonDS
{
// Prefetch latches OAM, mapping and source geometry. Texel and window decisions
// are made on the device when the row is composed.
struct ScanoutOBJ
{
    s32 Left, Right, X, Y, DX, DY, StepYX, StepYY;
    u32 Size, Base, Stride, Format, PaletteBase, Flags, Artwork, ArtworkRegion;
};
struct ScanoutOBJPrefetch
{
    std::array<ScanoutOBJ,128> Objects;
    std::array<u8,128> Indices;
    u32 Count = 0;
    u32 Line = ~0u, Control = 0;
    bool HasBitmapStack = false;
    bool HasBitmapMosaic = false;
    LocalizedAffineArtwork AffineArtwork;
    LocalizedOBJMarker Marker;

    void LatchLocalizedMarker(const u16* oam)
    {
        if (MarkerOAMValid && std::memcmp(MarkerOAM.data(),oam,sizeof(MarkerOAM))==0) return;
        MarkerOAMValid=true;
        std::memcpy(MarkerOAM.data(),oam,sizeof(MarkerOAM));
        Marker=FindLocalizedOBJMarker(oam);
        AffineArtwork=FindLocalizedAffineArtwork(oam);
    }

    // Classify the entire OAM snapshot so LCD reconstruction keeps one
    // route on rows between visible bitmap objects. This is not a texel pass.
    void LatchBitmapStack(const u16* oam,u32 display)
    {
        if (BitmapStackDisplay==display && std::memcmp(BitmapStackOAM.data(),oam,sizeof(BitmapStackOAM))==0) return;
        BitmapStackDisplay=display;
        std::memcpy(BitmapStackOAM.data(),oam,sizeof(BitmapStackOAM));
        HasBitmapStack=false;
        bool ordinary=false,affineBitmap=false;
        for (u32 i=0;i<128;++i)
        {
            const auto* attr=oam+4*i;
            const u32 transform=(attr[0]>>8)&3u, mode=(attr[0]>>10)&3u;
            if (transform==2 || (mode==2 && !(display&0x8000)) ||
                (mode==3 && (!(attr[2]>>12) || (display&0x60)==0x60))) continue;
            const auto box=OBJGeometry::Decode(attr[0],attr[1]);
            const s32 x=int(attr[1]&255)-int(attr[1]&256), y=attr[0]&255;
            if (x<=-box.BoundWidth || (y>=192 && y+box.BoundHeight<=256)) continue;
            if ((attr[0]&0x1000u) || !(mode==3 || (mode==0 && !(transform&1u)))) return;
            ordinary|=!(transform&1u);
            affineBitmap|=bool(transform&1u);
        }
        HasBitmapStack=ordinary && affineBitmap;
    }

private:
    std::array<u16,512> MarkerOAM {};
    bool MarkerOAMValid=false;
    std::array<u16,512> BitmapStackOAM {};
    u32 BitmapStackDisplay=~0u;
public:
    void Latch(const GPU2D& engine, const u16* oam, u32 line)
    {
        if (!engine.Enabled) return; // the DS retains the previous OBJ line
        Count = 0;
        HasBitmapMosaic = false;
        Line = line;
        Control = engine.DispCnt;
        if (!engine.OBJEnable) return;
        for (unsigned id=0; id<128; ++id) {
            const auto* attr=oam+4*id;
            const u32 transform=(attr[0]>>8)&3;
            if (transform==2) continue;
            const auto g=OBJGeometry::Decode(attr[0],attr[1]);
            const int left=int(attr[1]&511) - ((attr[1]&256) ? 512 : 0);
            int sy=(line-(attr[0]&255))&255;
            if (sy>=g.BoundHeight || left+g.BoundWidth<=0) continue;
            const auto layout=OBJSourceLayout::Decode(attr[0],attr[1],attr[2],engine.DispCnt);
            const u32 mode=(attr[0]>>10)&3;
            if (!layout.Valid || (mode==3 && (attr[2]>>12)==0)) continue;
            const bool mosaic=mode!=2 && (attr[0]&0x1000);
            const int originalY=sy;
            if (mosaic) {
                sy=(engine.OBJMosaicLine-(attr[0]&255))&255;
                if (sy>=g.BoundHeight) sy=0;
            }
            Indices[Count]=id;
            auto& o=Objects[Count++];
            o.Left=left; o.Right=left+g.BoundWidth;
            if (transform&1) {
                const auto* m=oam+16*((attr[1]>>9)&31)+3;
                o.DX=s16(m[0]); o.DY=s16(m[8]);
                o.StepYX=s16(m[4]); o.StepYY=s16(m[12]);
                o.X=(g.Width<<7)-(g.BoundWidth/2)*o.DX+(sy-g.BoundHeight/2)*s16(m[4]);
                o.Y=(g.Height<<7)-(g.BoundWidth/2)*o.DY+(sy-g.BoundHeight/2)*s16(m[12]);
            } else {
                o.X=(attr[1]&0x1000) ? (g.Width-1)*256 : 0;
                o.DX=(attr[1]&0x1000) ? -256 : 256;
                o.Y=((attr[1]&0x2000) ? g.Height-1-sy : sy)*256;
                o.DY=0;
                o.StepYX=0; o.StepYY=(attr[1]&0x2000) ? -256 : 256;
            }
            o.Size=layout.Width | (layout.Height<<16);
            o.Base=layout.Base; o.Stride=layout.Stride; o.Format=layout.Format;
            o.PaletteBase=layout.PaletteBase;
            o.Artwork=~0u;
            o.ArtworkRegion=0;
            // Bitmap mosaic has no cached artwork region. Preserve the two
            // source origins so presentation can clamp in pre-transform space
            // without changing the integer origin used by the guest.
            if (mosaic && mode==3) {
                const int center=(transform&1) ? g.BoundHeight/2 : 0;
                HasBitmapMosaic=true;
                o.ArtworkRegion=((originalY-center)&255u) | (((sy-center)&255u)<<8);
            }
            const u32 tag=mode==3 ? 0xc0+1+(attr[2]>>12) : mode==1 ? 0x80 : 0x10;
            // Filtered boundary samples can come from a neighboring row,
            // whose compact list may omit different OAM entries.
            o.Flags=(tag<<24) | (id<<8) | ((attr[2]>>10)&3) | (mosaic ? 4:0) |
                    (mode==2 ? 8:0) | (layout.ExtendedPalette ? 16:0) | ((transform&1) ? 32:0);
        }
    }
};

inline bool ScanoutRangeCaptured(const int* pages,u32 mask,u32 start,u32 bytes) {
    const u32 end=(start+bytes+0x3fff)>>14;
    for (u32 page=start>>14;page<end;++page)
        if (pages[page&mask]!=-1) return true;
    return false;
}

inline bool ScanoutOBJCaptureBacked(const GPU2D& engine,u32 layers,u32 display,const ScanoutOBJPrefetch& sprites)
{
    int pages[16];
    if (!engine.OBJEnable || !(layers&16) || (display&0x40)) return false;
    bool objPagesLoaded=false;
    for (u32 i=0;i<sprites.Count;++i)
    {
        const auto& source=sprites.Objects[i];
        if (source.Format!=2 || source.Left>=256) continue;
        if (!objPagesLoaded) { engine.GetCaptureInfo_OBJ(pages); objPagesLoaded=true; }
        if (ScanoutRangeCaptured(pages,engine.Num ? 7 : 15,source.Base,(source.Size>>16)*source.Stride)) return true;
    }
    return false;
}
}
