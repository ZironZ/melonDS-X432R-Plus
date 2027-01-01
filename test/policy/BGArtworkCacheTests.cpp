// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "GLBGArtworkCache.h"
#include "TiledBGArtworkSnapshot.h"
#include "TextBGScanline.h"

using namespace melonDS;

POLICY_TEST(TextBGFilterIncludesColourPaddingAndIndependentMask)
{
    using Algorithm = RendererSettings::GLScaleAlgorithm;
    using Alpha = RendererSettings::AffineAlphaReconstruction;
    for (int scale : {2, 4})
    {
        CHECK(TextBGFilterMargin(Algorithm::Spline36, Alpha::Automatic, scale) == 7);
        CHECK(TextBGFilterMargin(Algorithm::XBRZ, Alpha::Automatic, scale) == 4);
        CHECK(TextBGFilterMargin(Algorithm::NNEDI3, Alpha::NativeMask, scale) == (scale == 2 ? 8 : 10));
        CHECK(TextBGFilterMargin(Algorithm::ArtCNN, Alpha::Automatic, scale) == (scale == 2 ? 12 : 14));
        CHECK(TextBGFilterMargin(Algorithm::ArtCNNDN, Alpha::Bilinear, scale) == (scale == 2 ? 12 : 14));
        CHECK(TextBGFilterMargin(Algorithm::CuNNy4x32, Alpha::Automatic, scale) == 16);
        CHECK(!TextBGHistory::Fits(TextBGFilterMargin(Algorithm::CuNNy4x32, Alpha::Automatic, scale)));
        for (auto filter : {Algorithm::ArtCNN, Algorithm::ArtCNNDN, Algorithm::NNEDI3, Algorithm::XBRZ, Algorithm::Spline36})
            CHECK(TextBGHistory::Fits(TextBGFilterMargin(filter, Alpha::Automatic, scale)));
        CHECK(TextBGFilterMargin(Algorithm::XBRZ, Alpha::NNEDI3, scale) == (scale == 2 ? 7 : 9));
    }
    CHECK(!TextBGHistory::Fits(0));
    CHECK(!TextBGHistory::Fits(TextBGHistory::Half));
    CHECK(!TextBGHistory::Contains(15) && TextBGHistory::Contains(16));
    CHECK(TextBGHistory::Contains(239) && !TextBGHistory::Contains(240));
    CHECK(!TextBGFilterMargin(Algorithm(99), Alpha::Automatic, 4));
    CHECK(!TextBGFilterMargin(Algorithm::Spline36, Alpha(99), 4));
    CHECK(!TextBGFilterMargin(Algorithm::Spline36, Alpha::Automatic, 1));
}

POLICY_TEST(TextBGScanlineTracksScrollWrapAndDeferredWrites)
{
    constexpr u32 bytes = 128*1024;
    TiledBGSourceLayout layout {512,512,0,0,bytes-16384,bytes-2048,0};
    std::vector<u8> current(bytes);
    // Bottom-right screen block wraps the map. Tile 769 wraps the tile
    // data to byte 8224, beyond the wrapped map. With vertical flip, its first source row reads row 7.
    const u32 map = layout.MapAddress(504, 504) % bytes;
    current[map] = 1;
    current[map+1] = 0x0f;
    VRAMUploadSnapshot upload;
    NonStupidBitField<1024> all(0, bytes / VRAMUploadSnapshot::BlockSize);
    upload.Observe(current.data(), bytes, all);
    const auto matches = [&](int y, int margin = 16) {
        return TextBGScanlineUnchanged(layout, y, upload.UploadedBytes().data(), current.data(), bytes, margin, &upload);
    };
    CHECK(matches(504));
    current[8224 + 7*4 + 3] ^= 1;
    CHECK(!matches(487, 0));
    CHECK(matches(499, 4));
    CHECK(!matches(499, 9));
    CHECK(matches(487));
    CHECK(!matches(488)); // enters the band without another write
    CHECK(!matches(8));   // wraps from row 0 to the last screen block
    CHECK(matches(9));
    current[63] ^= 1; // also part of the wrapped upper-right screen block
    CHECK(!matches(9));
    current[63] ^= 1;
    current[8224 + 7*4 + 3] ^= 1;
    CHECK(matches(504));
    current[map+1] ^= 0x10; // palette bank only
    CHECK(!matches(504));
    CHECK(matches(100));
    upload.Reset();
    CHECK(!matches(100));
}

POLICY_TEST(TextBGScanlineMatchesPerPixelReads)
{
    for (u32 bytes : {128u*1024, 512u*1024})
    for (u32 type : {0u, 1u})
    for (u32 size : {256u, 512u})
    {
        TiledBGSourceLayout layout {size, size, type, 0, bytes-16384, 0, 0};
        std::vector<u8> previous(bytes);
        for (u32 i=0; i<bytes; ++i) previous[i] = u8(i*37 + (i>>7));
        auto current = previous;
        for (int margin : {4, 7, 9, 14, 16})
        for (u32 center : {0u, 17u, 99u, 250u, 511u})
        {
            std::vector<bool> read(bytes);
            for (int dy=-margin; dy<=margin; ++dy)
            for (u32 x=0; x<size; ++x)
            {
                const u32 y = (center+dy) % size;
                const u32 addr = layout.MapAddress(x,y) % bytes;
                read[addr] = read[addr+1] = true;
                const u32 map = previous[addr] | (u32(previous[addr+1])<<8);
                read[(layout.PixelAddress(map,x,y) >> (type==0)) % bytes] = true;
            }
            for (u32 i=0; i<bytes; i+=983)
            {
                current[i] ^= 1;
                CHECK(TextBGScanlineUnchanged(layout, center, previous.data(), current.data(), bytes, margin) == !read[i]);
                current[i] ^= 1;
            }
        }
        layout.Type = 2;
        CHECK(!TextBGScanlineUnchanged(layout, 0, previous.data(), current.data(), bytes, 16));
    }
}

POLICY_TEST(TiledBGSourceAddressesMatchSourcePrepassForBlocksFlipsAndPaletteBanks)
{
    for (u32 type=0;type<4;++type) for (u32 width : {128u,256u,512u,1024u})
    for (u32 height : {128u,256u,512u,1024u}) for (u32 palOffset : {0u,49u})
    {
        TiledBGSourceLayout source {width,height,type,palOffset,0x1FFC0,0x7FFE0,0};
        if (type<2 && (width>512||height>512)) continue;
        CHECK(source.Supported());
        for (u32 x : {0u,7u,255u,width-1}) for (u32 y : {0u,7u,255u,height-1})
        {
            // The frozen source-prepass uses 32x32-tile text screen blocks,
            // while affine maps are linear arrays of 8/16-bit tile IDs.
            u32 expected=source.MapOffset;
            if (type<2)
            {
                expected+=((x>>3)&31)*2+((y>>3)&31)*64;
                if (height==512)
                    expected+=(y>>8)*(width==512?4096:2048);
                if (width==512) expected+=(x>>8)*2048;
            }
            else expected+=((y>>3)*(width/8)+(x>>3))*(type==2?1:2);
            CHECK_EQ(source.MapAddress(x,y),expected);
        }
        for (u32 flags=0;flags<64;++flags) for (u32 x=0;x<8;++x) for (u32 y=0;y<8;++y)
        {
            const u32 map=type==2?127u:511u|(flags<<10);
            const u32 tile=type==2?127u:511u;
            const u32 sx=type!=2&&(map&0x400)?7-x:x, sy=type!=2&&(map&0x800)?7-y:y;
            CHECK_EQ(source.PixelAddress(map,x,y),source.TileOffset*(type==0?2:1)+tile*64+sy*8+sx);
            const u32 bank=type==0||((type==1||type==3)&&palOffset)?map>>12:0;
            CHECK_EQ(source.PaletteIndex(map,7),palOffset*256+bank*(type==0?16:256)+7);
        }
    }
}

namespace
{
struct Fixture
{
    GLBGVRAMUploadCache Upload;
    GLBGArtworkCache Art;
    std::vector<u8> VRAM;
    std::array<u16, 256 * 65> Palette{};
    GLBGArtworkCache::Config Config{256, 256, 0, 0, 65536, 0, 0};
    Fixture(u32 size = 512 * 1024) : VRAM(size)
    {
        std::fill(VRAM.begin()+65536, VRAM.begin()+65536+64, 0x11);
        Commit();
    }
    void Commit()
    {
        NonStupidBitField<1024> dirty(0, 1024);
        Upload.FilterUnchanged(VRAM.data(), VRAM.size(), dirty);
        Upload.RecordUpload(VRAM.data(), 0, VRAM.size());
    }
    bool Changed() { return Art.Update(Config, Upload, Palette.data(), Palette.size()); }
};
}

POLICY_TEST(BitmapArtworkFollowsUploadedWrappedBytesAndIndexedPalette)
{
    for (u32 size : {128u * 1024, 512u * 1024})
    for (u32 type : {4u, 5u})
    {
        Fixture f(size);
        GLBitmapArtworkCache cache;
        GLBitmapArtworkCache::Config cfg{128, 128, type, 0, 0, size - 512, 0};
        const auto matches = [&] { return cache.Matches(cfg, f.Upload, f.Palette.data()); };
        CHECK(!matches());
        cache.Record(cfg, f.Upload, f.Palette.data());
        CHECK(matches());
        cfg.MapOffset = 0;
        CHECK(!matches());
        cfg.MapOffset = size - 512;
        f.VRAM[65536] ^= 1;
        f.Upload.RecordUpload(f.VRAM.data(), 65536, 512);
        CHECK(matches());
        f.Palette[255] ^= 1;
        CHECK_EQ(matches(), type == 5);
        f.Palette[255] ^= 1;
        const u32 end = 128 * 128 * (type == 5 ? 2 : 1) - 512;
        f.VRAM[end - 1] ^= 0x80;
        CHECK(matches());
        f.Upload.RecordUpload(f.VRAM.data(), end - 512, 512);
        CHECK(!matches());
        cache.Record(cfg, f.Upload, f.Palette.data());
        CHECK(matches());
        cache.Reset();
        CHECK(!matches());
    }
}

POLICY_TEST(BitmapArtworkRejectsIncompleteOrInvalidatedLargeSources)
{
    Fixture f;
    GLBitmapArtworkCache cache;
    GLBitmapArtworkCache::Config cfg{512, 1024, 4, 0, 0, 0, 0};
    const auto matches = [&] { return cache.Matches(cfg, f.Upload, f.Palette.data()); };
    cache.Record(cfg, f.Upload, nullptr);
    CHECK(!matches());
    cache.Record(cfg, f.Upload, f.Palette.data());
    CHECK(matches());
    f.VRAM.back() = 0xff;
    f.Upload.RecordUpload(f.VRAM.data(), 512 * 1024 - 512, 512);
    CHECK(!matches());
    cache.Record(cfg, f.Upload, f.Palette.data());
    CHECK(matches());
    f.Upload.Reset();
    CHECK(!matches());
    f.Upload.RecordUpload(f.VRAM.data(), 0, 512);
    cache.Record(cfg, f.Upload, f.Palette.data());
    CHECK(!matches());
}

POLICY_TEST(BGArtworkDependenciesIgnoreUnusedMemoryAndPalette)
{
    for (u32 size : {128u * 1024, 512u * 1024})
    for (u32 type = 0; type < 4; ++type)
    {
        Fixture f(size); f.Config.Type = type;
        CHECK(f.Changed()); CHECK(!f.Changed());
        f.VRAM.back() ^= 1; f.Commit();
        CHECK(!f.Changed());
        f.Palette[250] ^= 0xFFFF;
        CHECK(!f.Changed());
        const u32 index = type == 0 ? 1 : 0x11;
        f.Palette[index] ^= 0x8000;
        CHECK(f.Changed()); CHECK(!f.Changed());
        f.VRAM[65536] = 0; f.Commit();
        CHECK(f.Changed()); CHECK(!f.Changed());
        f.Palette[0] ^= 0x8000; // transparent RGB is still a reconstruction input
        CHECK(f.Changed()); CHECK(!f.Changed());
        f.VRAM[65536] = 0x22; // CPU writes are irrelevant until actually uploaded
        CHECK(!f.Changed());
        f.Commit(); CHECK(f.Changed());
        f.Art.Reset(); CHECK(f.Changed());
        f.Upload.Reset(); CHECK(f.Changed()); CHECK(f.Changed());
    }
}

POLICY_TEST(TiledArtworkUploadMatchesPointDecodeAcrossFlipsAndBanks)
{
    Fixture f(128 * 1024);
    const u32 mask = u32(f.VRAM.size() - 1);
    for (u32 i = 0; i < f.Palette.size(); ++i) f.Palette[i] = u16(i * 719);
    for (u32 i = 0; i < f.VRAM.size(); ++i) f.VRAM[i] = u8(i * 13);
    for (u32 type = 0; type < 4; ++type)
    {
        TiledBGSourceLayout layout{32,16,type,type == 2 ? 0u : 49u,mask-31,1024,0};
        for (u32 tile = 0; tile < 8; ++tile)
        {
            const u32 addr = layout.MapAddress((tile%4)*8,(tile/4)*8);
            f.VRAM[addr] = u8(tile);
            if (type != 2) f.VRAM[addr+1] = u8((tile << 4) | ((tile & 3) << 2));
        }
        f.Commit();
        std::vector<u32> encoded(layout.Width * layout.Height);
        TiledBGArtworkSnapshot snapshot;
        CHECK(snapshot.Decode(layout,f.Upload,f.Palette.data(),u32(f.Palette.size()),1,encoded.data()));
        for (u32 y = 0; y < layout.Height; ++y) for (u32 x = 0; x < layout.Width; ++x)
        {
            const u32 addr = layout.MapAddress(x,y);
            const u32 map = f.VRAM[addr] | (type == 2 ? 0u : u32(f.VRAM[addr+1]) << 8);
            const u32 pixel = layout.PixelAddress(map,x,y);
            const u32 index = type == 0 ? (f.VRAM[(pixel/2)&mask] >> (4*(pixel&1))) & 15 :
                f.VRAM[pixel&mask];
            const u32 color = PackBGOBJColor(f.Palette[layout.PaletteIndex(map,index)],0);
            CHECK(encoded[y*layout.Width+x] == EncodeNativeArtworkColor(color | (index ? 0xFF000000u : 0u)));
        }
    }
}

POLICY_TEST(SparseAffineTileBoundsFollowMapAndTexelChanges)
{
    Fixture f(128 * 1024);
    std::fill(f.VRAM.begin(), f.VRAM.end(), 0);
    TiledBGSourceLayout layout{32,32,2,0,65536,0,1};
    TiledBGArtworkSnapshot source;
    std::array<u32, 1024> encoded;
    const auto decode = [&] {
        f.Commit();
        CHECK(source.Decode(layout, f.Upload, f.Palette.data(), u32(f.Palette.size()), 1, encoded.data()));
        return source.SparseAffineBounds();
    };
    const auto* bounds = decode();
    CHECK(bounds && bounds->Left >= bounds->Right);
    f.VRAM[layout.TileOffset + 64 + 63] = 1;
    f.VRAM[layout.MapAddress(8,16)] = 1;
    bounds = decode();
    CHECK(bounds && bounds->Left == 8 && bounds->Right == 16 && bounds->Top == 16 && bounds->Bottom == 24);
    f.VRAM[layout.MapAddress(0,0)] = f.VRAM[layout.MapAddress(24,24)] = 1;
    CHECK(!decode());
    f.VRAM[layout.TileOffset + 64 + 63] = 0;
    bounds = decode();
    CHECK(bounds && bounds->Left >= bounds->Right);
}

POLICY_TEST(OccupiedTextTileBoundsIgnoreTransparentPaletteEntriesAndFollowTiles)
{
    Fixture f;
    std::fill(f.VRAM.begin(),f.VRAM.end(),0);
    for (u32 type : {0u,1u})
    {
        TiledBGSourceLayout layout{256,256,type,0,65536,0,0};
        TiledBGArtworkSnapshot source;
        std::vector<u32> encoded(layout.Width*layout.Height);
        const u32 map=layout.MapAddress(248,80);
        f.VRAM[map]=255;
        f.VRAM[map+1]=0x1f; // Last tile, both flips and a nonzero palette bank.
        f.Palette[0]=f.Palette[16]=0x7fff;
        const auto decode=[&] {
            f.Commit();
            CHECK(source.Decode(layout,f.Upload,f.Palette.data(),u32(f.Palette.size()),1,encoded.data()));
            return source.OccupiedBounds();
        };
        CHECK(decode().Left>=256);
        const u32 last=layout.TileOffset+1024*(type==0 ? 32 : 64)-1;
        f.VRAM[last]=type==0 ? 0x10 : 1;
        const auto bounds=decode();
        CHECK(bounds.Left==248 && bounds.Right==256 && bounds.Top==80 && bounds.Bottom==88);
        f.VRAM[last]=0;
        CHECK(decode().Left>=256);
    }
}

POLICY_TEST(AffineRowClippingMatchesIndividualNativeSamples)
{
    for (int x : {-100000, -257, 0, 2047, 2048, 4095, 4096, 200000})
    for (int a : {-32768, -257, -1, 0, 1, 257, 32767})
    for (int c : {-257, 0, 509})
    {
        int first = 0, end = 256;
        AffineTileBounds::Clip(x, a, 8, 16, first, end);
        AffineTileBounds::Clip(3750, c, 0, 23, first, end);
        for (int i = 0; i < 256; ++i)
        {
            const int sx = x + a*i, sy = 3750 + c*i;
            CHECK((i >= first && i < end) == (sx >= 8*256 && sx < 16*256 && sy >= 0 && sy < 23*256));
        }
    }
}

POLICY_TEST(TiledArtworkRevisionsReuseOpenGLDependenciesWithoutAdvancingOnMatches)
{
    for (u32 type=0;type<4;++type) for (u32 size : {128u*1024,512u*1024})
    {
        Fixture f(size); f.Config.Type=type;
        const u32 used=type==0?1:17;
        f.Palette[used]=0x83E0;
        TiledBGArtworkSnapshot source;
        CHECK(source.Decode(f.Config,f.Upload,f.Palette.data(),u32(f.Palette.size()),1));
        const auto saved=source.GetPixels();
        CHECK_EQ(saved[0],0xFF003F00u);
        CHECK(source.Matches(f.Config,f.Upload,f.Palette.data(),u32(f.Palette.size()),1));
        f.VRAM.back()^=1; f.Commit();
        f.Palette[250]^=0xFFFF;
        CHECK(source.Matches(f.Config,f.Upload,f.Palette.data(),u32(f.Palette.size()),2));
        f.Palette[used]^=0x4000;
        CHECK(!source.Matches(f.Config,f.Upload,f.Palette.data(),u32(f.Palette.size()),3));
        CHECK(source.GetPixels()==saved);
        CHECK(source.Decode(f.Config,f.Upload,f.Palette.data(),u32(f.Palette.size()),3));
        CHECK(source.GetPixels()!=saved);
        f.VRAM[65536]^=1;
        CHECK(source.Matches(f.Config,f.Upload,f.Palette.data(),u32(f.Palette.size()),3));
        f.Commit();
        CHECK(!source.Matches(f.Config,f.Upload,f.Palette.data(),u32(f.Palette.size()),3));
        f.Upload.Reset();
        CHECK(!source.Decode(f.Config,f.Upload,f.Palette.data(),u32(f.Palette.size()),3));
    }
}

POLICY_TEST(BGArtworkDependenciesFollowTextScreenBlocksAndTileBanks)
{
    for (u32 type : {0u, 1u})
    for (u32 width : {256u, 512u})
    for (u32 height : {256u, 512u})
    {
        Fixture f;
        f.Config.Type = type; f.Config.Width = width; f.Config.Height = height;
        f.Config.PalOffset = type == 1 ? 49 : 0;
        const u32 last = width * height / 64 * 2 - 2;
        f.VRAM[last] = 1; f.VRAM[last+1] = 0xFC; // flips + last palette bank
        std::fill(f.VRAM.begin()+65536+(type == 0 ? 32 : 64),
                  f.VRAM.begin()+65536+(type == 0 ? 64 : 128), 0x22);
        f.Commit(); CHECK(f.Changed()); CHECK(!f.Changed());
        const u32 bank = type == 0 ? 15 * 16 : 64 * 256;
        f.Palette[bank+(type == 0 ? 2 : 0x22)] ^= 0x8000;
        CHECK(f.Changed()); CHECK(!f.Changed());
        f.VRAM[last+1] ^= 4; f.Commit(); // horizontal flip changes placement
        CHECK(f.Changed()); CHECK(!f.Changed());
        f.VRAM[65536+(type == 0 ? 32 : 64)] ^= 1; f.Commit();
        CHECK(f.Changed());
        f.Config.Clamp ^= 1; CHECK(f.Changed());
    }
}

POLICY_TEST(BGArtworkDependenciesWrapVRAMAndFailClosedForUnknownInputs)
{
    for (u32 size : {128u * 1024, 512u * 1024})
    for (u32 type : {2u, 3u})
    {
        Fixture f(size); f.Config.Type = type;
        f.Config.Width = f.Config.Height = 1024;
        f.Config.MapOffset = size - 32;
        f.Config.TileOffset = size - 32;
        f.Commit(); CHECK(f.Changed()); CHECK(!f.Changed());
        f.VRAM[0] ^= 1; f.Commit(); CHECK(f.Changed()); CHECK(!f.Changed());
        f.Config.MapOffset += size; f.Config.TileOffset += size;
        CHECK(f.Changed()); CHECK(!f.Changed());
        f.Config.Type = 4; CHECK(f.Changed()); CHECK(f.Changed());
        f.Config.Type = type; f.Config.PalOffset = 65;
        CHECK(f.Changed()); CHECK(f.Changed());
    }
}

POLICY_TEST(BGArtworkCurrentMemoryProofDoesNotAdvanceUploadedDependencies)
{
    for (u32 type = 0; type < 4; ++type)
    {
        Fixture f; f.Config.Type = type; CHECK(f.Changed());
        const auto matches = [&] { return f.Art.MatchesCurrent(f.Config, f.VRAM.data(),
            f.VRAM.size(), f.Palette.data(), f.Palette.size()); };
        CHECK(matches());
        f.VRAM.back() ^= 1; CHECK(matches());
        f.VRAM[65536] ^= 1; CHECK(!matches());
        // A speculative current-memory check must not alter the uploaded key.
        CHECK(!f.Changed());
        f.VRAM[65536] ^= 1; CHECK(matches());
        f.Palette[type == 0 ? 1 : 0x11] ^= 0x8000; CHECK(!matches());
        f.Palette[type == 0 ? 1 : 0x11] ^= 0x8000; CHECK(matches());
        CHECK(!f.Art.MatchesCurrent(f.Config, nullptr, f.VRAM.size(),
            f.Palette.data(), f.Palette.size()));
        CHECK(!f.Art.MatchesCurrent(f.Config, f.VRAM.data(), f.VRAM.size()/2,
            f.Palette.data(), f.Palette.size()));
        f.Art.Reset(); CHECK(!matches());
    }
}
