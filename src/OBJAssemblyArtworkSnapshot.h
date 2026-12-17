// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "OBJArtworkSnapshot.h"

namespace melonDS
{
struct OBJAssemblyPart
{
    OBJSourceLayout Source;
    u32 X, Y;
    bool operator==(const OBJAssemblyPart& b) const { return Source==b.Source && X==b.X && Y==b.Y; }
};
struct OBJAssemblyLayout
{
    u32 Width = 0, Height = 0;
    std::vector<OBJAssemblyPart> Parts; // Front to back, original OAM order.
    bool operator==(const OBJAssemblyLayout& b) const
    { return Width==b.Width && Height==b.Height && Parts==b.Parts; }
};

// API-independent native opaque composition and exact source dependencies.
// Like the GL opaque assembly pass, first nontransparent OAM wins. It does not
// blend DS operators or decide whether moving members to a root is admissible.
class OBJAssemblyArtworkSnapshot
{
public:
    bool Matches(const OBJAssemblyLayout& layout,const VRAMUploadSnapshot& memory,
        const u16* palette,u64 epoch,const u16* extended,u64 extendedEpoch) const
    {
        if (!Valid || !(layout==Layout)) return false;
        for (u32 i=0;i<layout.Parts.size();++i)
        {
            const auto& source=layout.Parts[i].Source;
            if (!Dependencies[i].Matches(source,memory,source.ExtendedPalette?extended:palette,
                source.ExtendedPalette?extendedEpoch:epoch)) return false;
        }
        return true;
    }
    bool Decode(const OBJAssemblyLayout& layout,const VRAMUploadSnapshot& memory,
        const u16* palette,u64 epoch,const u16* extended,u64 extendedEpoch)
    {
        Valid=false;Layout=layout;Dependencies.clear();
        if (!layout.Width || !layout.Height || layout.Width>64 || layout.Height>64 ||
            layout.Parts.size()<2 || layout.Parts.size()>128) return false;
        Pixels.assign(layout.Width*layout.Height,0);
        for (const auto& part:layout.Parts)
        {
            const auto& s=part.Source;
            if (s.Format>1 || part.X>layout.Width || part.Y>layout.Height ||
                s.Width>layout.Width-part.X || s.Height>layout.Height-part.Y) return false;
            OBJArtworkSnapshot decoded;
            if (!decoded.Decode(s,memory,s.ExtendedPalette?extended:palette,s.ExtendedPalette?extendedEpoch:epoch)) return false;
            const auto& input=decoded.GetPixels();
            for (u32 y=0;y<s.Height;++y) for (u32 x=0;x<s.Width;++x)
            {
                auto& output=Pixels[(y+part.Y)*layout.Width+x+part.X];
                const u32 color=input[y*s.Width+x];
                if (!(output>>24) && (color>>24)) output=color;
            }
            // Retain dependencies, not N redundant decoded images per entry.
            decoded.ReleasePixels();
            Dependencies.push_back(std::move(decoded));
        }
        Valid=true;return true;
    }
    const std::vector<u32>& GetPixels() const { return Pixels; }
private:
    OBJAssemblyLayout Layout;
    std::vector<OBJArtworkSnapshot> Dependencies;
    std::vector<u32> Pixels;
    bool Valid=false;
};
}
