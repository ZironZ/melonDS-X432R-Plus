// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "PolicyTestHarness.h"
#include "GPU3D_TexcacheMip.h"
#include "GPU3D_TextureMipPolicy.h"

#include <cstring>
#include <limits>

using namespace melonDS;

POLICY_TEST(TextureSourceMipsUsePowerOfTwoNativeSourceLevels)
{
    for(u32 scale:{0u,1u,2u,3u,4u,5u,8u})for(bool requested:{false,true})for(bool filtered:{false,true})
        CHECK(TextureSourceMipScalingEnabled(requested,filtered,scale)==
            (requested&&filtered&&(scale==2||scale==4||scale==8)));
}

POLICY_TEST(TextureMipDepthPolicyMatchesGLAndAccountsForEveryRetainedLevel)
{
    CHECK(TextureMipmapLevelCount(8,8,1)==4);
    CHECK(TextureMipmapTexels(8,8,4)==85);
    CHECK(TextureMipmapLevelCount(8,8,8)==1);
    CHECK(TextureMipmapLevelCount(16,64,8)==2);
    CHECK(TextureMipmapLevelCount(16,64,32)==1);
    CHECK(TextureMipmapLevelCount(1,16,1)==5);
    CHECK(TextureMipmapTexels(1,16,5)==31);
    CHECK(TextureNativeMipmapLevelCount(256,256,2,1)==2);
    CHECK(TextureNativeMipmapLevelCount(256,256,3,1)==2);
    CHECK(TextureNativeMipmapLevelCount(256,256,4,1)==3);
    CHECK(TextureNativeMipmapLevelCount(16,16,4,16)==1);
    for(u32 width:{1u,8u,16u,64u,1024u})for(u32 height:{1u,8u,32u,256u})
        for(u32 minimum:{1u,8u,16u,32u})
        {
            u32 levels=1,w=width,h=height,texels=w*h;
            while(w>1||h>1){u32 nw=w>1?w/2:1,nh=h>1?h/2:1;
                if(minimum>1&&(nw<minimum||nh<minimum))break;
                w=nw;h=nh;++levels;texels+=w*h;}
            CHECK(TextureMipmapLevelCount(width,height,minimum)==levels);
            CHECK(TextureMipmapTexels(width,height,levels)==texels);
        }
}

POLICY_TEST(TextureMipChannelRoundingMatchesHalfwayBoundaries)
{
    // MinGW lroundf can round the float immediately below 0.5 up to 1.
    // Widen exactly before calling the reference function and check that
    // boundary independently of the runtime's rounding implementation.
    CHECK_EQ(TextureMipRoundChannel(std::nextafter(0.5f, 0.0f)), 0u);
    CHECK_EQ(TextureMipRoundChannel(0.5f), 1u);
    for (int halfSteps = 0; halfSteps <= 510; halfSteps++)
    {
        const float value = halfSteps * 0.5f;
        for (float sample : {value,
                             std::nextafter(value, -std::numeric_limits<float>::infinity()),
                             std::nextafter(value, std::numeric_limits<float>::infinity())})
        {
            if (sample >= 0.0f && sample <= 255.0f)
                CHECK_EQ(TextureMipRoundChannel(sample), std::lround(static_cast<double>(sample)));
        }
    }
    CHECK_EQ(TextureMipRoundChannel(-0.0f), 0u);
}

POLICY_TEST(TextureMipChannelRoundingMatchesFiniteFloatSamples)
{
    // Fine-spaced samples exercise every channel range, while deterministic
    // float bit patterns include small magnitudes and subnormal values.
    for (u32 value = 0; value <= 255 * 256; value++)
    {
        const float sample = value / 256.0f;
        CHECK_EQ(TextureMipRoundChannel(sample), std::lround(static_cast<double>(sample)));
    }
    u32 random = 0xBADC0DE;
    for (u32 i = 0; i < 65536; i++)
    {
        random = random * 1664525u + 1013904223u;
        const u32 bits = random & 0x7FFFFFFFu;
        float sample;
        std::memcpy(&sample, &bits, sizeof(sample));
        if (std::isfinite(sample) && sample <= 255.0f)
            CHECK_EQ(TextureMipRoundChannel(sample), std::lround(static_cast<double>(sample)));
    }
}

POLICY_TEST(TextureMipEqualAlphaBlocksPreserveRGBRounding)
{
    // Include zero-alpha hidden RGB and partially opaque texels. Each channel
    // exercises a different rounding boundary and sums can exceed one byte.
    for (u32 alpha : {0u, 1u, 127u, 128u, 255u})
    {
        std::vector<u32> source{0x00FF00, 0xFF02F0, 0xFE02F0, 0xFF0402};
        for (auto& pixel : source) pixel |= alpha << 24;
        std::vector<u32> level;
        TextureMipBuildBinaryAlphaLevel(2, 2, source, nullptr, 1, 1, level, nullptr, false, false);
        u32 expected = 0;
        for (unsigned shift : {0u, 8u, 16u})
        {
            u32 sum = 0;
            for (u32 pixel : source) sum += (pixel >> shift) & 255;
            expected |= ((sum + 2) / 4) << shift;
        }
        CHECK_EQ(level[0] & 0xFFFFFF, expected);
    }
}

POLICY_TEST(TexturePaddingUsesOnlyOriginalNontransparentNeighbors)
{
    // Partial-alpha neighbors contribute equally, as in the original padding.
    // Transparent RGB must not propagate into the next transparent pixel.
    const std::vector<u32> source = {0xFF0000FF, 0x00010203, 0x8000FF00,
                                     0x00040506, 0x00070809};
    const std::vector<u32> expected = {0xFF0000FF, 0x00007F7F, 0x8000FF00,
                                       0x0000FF00, 0x00070809};
    for (u32 iterations : {1u, 6u, 32u})
    {
        auto horizontal = source;
        PadTransparentTextureRGBIterations(5, 1, horizontal.data(), iterations);
        CHECK(horizontal == expected);
        auto vertical = source;
        PadTransparentTextureRGBIterations(1, 5, vertical.data(), iterations);
        CHECK(vertical == expected);
    }
    auto unchanged = source;
    PadTransparentTextureRGBIterations(5, 1, unchanged.data(), 0);
    CHECK(unchanged == source);
    PadTransparentTextureRGBIterations(0, 0, nullptr, 6);
}

POLICY_TEST(TexturePaddingIncludesDiagonalNeighborsAtSheetEdges)
{
    std::vector<u32> pixels = {0, 0x00010203, 0x00040506, 0x010C1824};
    PadTransparentTextureRGBFast(2, 2, pixels.data());
    CHECK_EQ(pixels[0], 0x000C1824u);
    CHECK_EQ(pixels[1], 0x000C1824u);
    CHECK_EQ(pixels[2], 0x000C1824u);
    CHECK_EQ(pixels[3], 0x010C1824u);
}

POLICY_TEST(TextureMipHistogramMatchesPixelCoverageAtEverySearchScale)
{
    std::vector<u32> pixels;
    std::array<size_t, 256> histogram = {};
    // Unequal counts exercise the weighted histogram, including alpha 0/255.
    for (u32 a = 0; a < 256; a++)
    {
        histogram[a] = 1 + a % 7;
        pixels.insert(pixels.end(), histogram[a], a << 24);
    }
    // Every scale reachable by the ten-step [0,16] binary search.
    for (int step = 0; step <= 1024; step++)
    {
        const float scale = step / 64.0f;
        size_t covered = 0;
        for (u32 color : pixels)
            if (std::min(255.0f, static_cast<float>(color >> 24) * scale) >= 128.0f)
                covered++;
        const float expected = static_cast<float>(covered) / static_cast<float>(pixels.size());
        CHECK_EQ(TextureMipScaledCoverage(histogram, pixels.size(), scale), expected);
    }
    CHECK_EQ(TextureMipScaledCoverage({}, 0, 1.0f), 0.0f);
}

POLICY_TEST(TextureMipRetainsUnroundedAlphaForFinalCoverageThreshold)
{
    // Keep the distinction between the rounded alpha used for coverage search
    // and the original average used when applying its result.
    std::vector<u32> src = {0xFF0000FF, 0, 0, 0};
    std::vector<u32> dst;
    TextureMipBuildBinaryAlphaLevel(2, 2, src, nullptr, 1, 1, dst, nullptr, false, false);
    CHECK_EQ(dst.size(), 1u);
    CHECK_EQ(dst[0], 0x000000FFu);
}

POLICY_TEST(TexturePaddingMatchesBoundedNeighborhoodReference)
{
    u32 random = 0xBADC0DE;
    for (u32 width : {1u, 2u, 3u, 7u, 16u})
    for (u32 height : {1u, 2u, 3u, 7u, 16u})
    for (u32 pattern = 0; pattern < 8; pattern++)
    {
        std::vector<u32> source(width * height);
        for (u32& color : source)
        {
            random = random * 1664525u + 1013904223u;
            color = random;
            if (pattern == 0 || (pattern > 1 && (random & 3) == 0))
                color &= 0x00FFFFFF;
        }
        auto expected = source;
        // Read only the original source, so traversal order cannot hide
        // accidental propagation through already-padded transparent pixels.
        for (u32 y = 0; y < height; y++)
        for (u32 x = 0; x < width; x++)
        {
            if (source[y * width + x] >> 24)
                continue;
            u32 sum[3] = {}, count = 0;
            for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++)
            {
                int nx = static_cast<int>(x) + dx;
                int ny = static_cast<int>(y) + dy;
                if (nx < 0 || ny < 0 || nx >= static_cast<int>(width) || ny >= static_cast<int>(height))
                    continue;
                u32 color = source[ny * width + nx];
                if (!(color >> 24))
                    continue;
                for (u32 channel = 0; channel < 3; channel++)
                    sum[channel] += (color >> (channel * 8)) & 255;
                count++;
            }
            if (count)
                expected[y * width + x] = (sum[0] / count) |
                    ((sum[1] / count) << 8) | ((sum[2] / count) << 16);
        }
        for (u32 iterations : {1u, 6u})
        {
            auto actual = source;
            PadTransparentTextureRGBIterations(width, height, actual.data(), iterations);
            CHECK(actual == expected);
        }
    }
}

POLICY_TEST(TransparentMipLevelsPreserveHiddenColorsAndCheckEveryTexel)
{
    std::vector<u32> level;
    struct Policy
    {
        bool UseNativeMipFloor() const { return false; }
        bool UseQualityAlphaHandling() const { return false; }
        u32 FilterableMipMinDimension() const { return 32; }
    } policy;
    for (u32 color : {0u, 0xffffffu, 0xefefefu, 0x000378a5u})
    {
        std::vector<u32> pixels(256 * 256, color);
        PadTransparentTextureRGB(256, 256, pixels.data());
        TexcacheMipChain chain;
        constexpr auto repack = RGB6RepackPolicy::PreserveExpandedRGB6;
        TextureMipBuildAlphaAwareChain(chain, policy, 256, 256, 1, pixels.data(), repack, outputFmt_RGB6A5, false);
        u32 packed;
        ConvertRGBA8BufferToOutputLUT<outputFmt_RGB6A5>(1, 1, &color, &packed, false, repack);
        CHECK_EQ(chain.Levels.size(), 4u);
        for (const auto& mip : chain.Levels)
        {
            CHECK(mip.PreviewRGBA8 == std::vector<u32>(mip.Width * mip.Height, color));
            CHECK(mip.UploadPixels() == std::vector<u32>(mip.Width * mip.Height, packed));
        }
    }

    // A transparent nonuniform sheet still uses the four-color mean.
    std::vector<u32> pixels(64, 0);
    pixels.back() = 0x00ff8040;
    PadTransparentTextureRGBFast(8, 8, pixels.data());
    TextureMipBuildBinaryAlphaLevel(8, 8, pixels, nullptr, 4, 4, level, nullptr, false, false);
    CHECK_EQ(level.back(), 0x00402010u);
    pixels.back() |= 0xff000000;
    PadTransparentTextureRGBFast(8, 8, pixels.data());
    CHECK_EQ(pixels[54], 0x00ff8040u);
    CHECK_EQ(pixels[53], 0u);
    TextureMipBuildBinaryAlphaLevel(8, 8, pixels, nullptr, 4, 4, level, nullptr, false, false);
    CHECK_EQ(level.back() & 0xffffffu, 0x00ff8040u);
}

POLICY_TEST(TextureMipWeightedRGBMatchesFloatReference)
{
    u32 random = 0xBADC0DE;
    for (u32 alpha = 0; alpha < 256; alpha++)
    for (u32 pattern = 0; pattern < 32; pattern++)
    {
        std::vector<u32> source(4);
        float weighted[3] = {}, fallback[3] = {}, weight = 0.0f;
        for (u32 i = 0; i < 4; i++)
        {
            random = random * 1664525u + 1013904223u;
            const u32 a = pattern == 0 ? 0 : (alpha + i * pattern) & 255;
            source[i] = (random & 0x00FFFFFF) | (a << 24);
            weight += static_cast<float>(a);
            for (u32 channel = 0; channel < 3; channel++)
            {
                float value = static_cast<float>((source[i] >> (channel * 8)) & 255);
                fallback[channel] += value;
                weighted[channel] += value * static_cast<float>(a);
            }
        }
        u32 expectedRGB = 0;
        for (u32 channel = 0; channel < 3; channel++)
            expectedRGB |= static_cast<u32>(std::lround(weight > 0.0f ?
                weighted[channel] / weight : fallback[channel] / 4.0f)) << (channel * 8);
        std::vector<u32> actual;
        TextureMipBuildBinaryAlphaLevel(2, 2, source, nullptr, 1, 1, actual, nullptr, false, false);
        CHECK_EQ(actual[0] & 0x00FFFFFF, expectedRGB);
    }
}
