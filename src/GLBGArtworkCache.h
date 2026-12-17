// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "BGArtworkDependencies.h"
#include "GLBGVRAMUploadCache.h"
#include "TextureSourceSnapshot.h"
namespace melonDS
{
// Preserve the OpenGL adapter name while sharing exact artwork dependencies.
using GLBGArtworkCache = BGArtworkDependencies;

// Only a completed, enhanced bitmap can be reused. The native prerender,
// per-row source generations and guest-visible capture remain independent.
class GLBitmapArtworkCache
{
public:
    using Config = TiledBGSourceLayout;
    void Reset() { Valid = false; }

    void Record(const Config& config, const VRAMUploadSnapshot& memory, const u16* palette)
    {
        Reset();
        if ((config.Type != 4 && config.Type != 5) || !config.Width || !config.Height ||
            config.Width > 1024 || config.Height > 1024)
            return;
        const bool direct = config.Type == 5;
        if (!direct && (!palette || config.PalOffset != 0)) return;
        TextureSourceLayout layout {};
        layout.Format = direct ? 7 : 4;
        layout.Texture[0] = {config.MapOffset, config.Width * config.Height * (direct ? 2u : 1u)};
        if (!Blocks.Capture(layout, memory, memory)) return;
        if (!direct) std::copy_n(palette, Colors.size(), Colors.begin());
        Source = config;
        Valid = true;
    }

    bool Matches(const Config& config, const VRAMUploadSnapshot& memory, const u16* palette) const
    {
        return Valid && config == Source && Blocks.MatchesTexture(memory) &&
            (config.Type == 5 || (palette && std::equal(Colors.begin(), Colors.end(), palette)));
    }

private:
    TextureSourceSnapshot Blocks;
    Config Source {};
    std::array<u16, 256> Colors {};
    bool Valid = false;
};
}
