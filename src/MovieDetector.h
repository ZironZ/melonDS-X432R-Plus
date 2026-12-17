// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "types.h"
#include <memory>
namespace melonDS
{
class GPU;
struct Polygon;
struct MoviePicture
{
    const u16 *pixels = nullptr;
    u32 width = 0, height = 0;
    u64 generation = 0;
    const u32 *rgba888 = nullptr;
};
// An opaque direct-colour sheet containing a verified live movie.
struct MovieTextureAtlas
{
    enum class Gradients { FragmentQuad, CoveredSpans };
    u32 key = 0, movieHeight = 0;
    u32 ArtworkParam(const Polygon &poly, unsigned filteredScale, unsigned minMipDimension,
                     Gradients gradients, bool nativeProjection) const;
};
class MovieDetector
{
  public:
    MovieDetector();
    ~MovieDetector();
    // Full-colour LCD playback is automatic. Polygon video is optional.
    bool Configure(bool textures);
    void Reset();
    void CaptureWrite(unsigned bank);
    void BankMapping(u32 bank);
    void Write(GPU &, u32 bank, u32 offset, u32 bytes);
    void CardRead(const u8 *rom, u32 size, u32 address, u32 frame);
    void CompletedDMA(GPU &, u32 source, u32 destination, u32 bytes);
    MoviePicture Converted(const GPU &, unsigned bank, u32 &base) const;
    MoviePicture Present(const GPU &, unsigned engine, unsigned bank, bool relatch = false);
    MoviePicture Bitmap(const GPU &, unsigned engine, u32 &bank);
    void BeginFrame(GPU &);
    void ObserveReturn(GPU &, u32 pc, u32 from);
    MoviePicture Display(const GPU &, u32 bank) const;
    MovieTextureAtlas TextureAtlas(const GPU &) const;
    MoviePicture Texture(const GPU &, const Polygon &);
    // Physical ITCM offsets of the fingerprinted DSMD tile converter and copies.
    // Zero disables the extra dispatch check outside DSMD playback.
    u32 DSMDTileSite = 0;
    void ObserveDSMD(GPU&, u32 site);
    u32 PreviousPC = 0, ReturnSite = 0, CopyReturn = 0;
    bool WatchRAM = true;

  private:
    bool TexturesEnabled = true;
    struct State;
    std::unique_ptr<State> Data;
};
} // namespace melonDS
