// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "NDS.h"
#include "VulkanTestScene.h"
#include <algorithm>
#include <vector>

namespace melonDS::TestScenes
{
inline void SetupIndependentPaneSprites(GPU& gpu)
{
    // Two 32x32 transformed icons on an opaque BG1 in front of live BG0.
    auto& a=gpu.GPU2D_A;
    a.Enabled=a.OBJEnable=gpu.ScreensEnabled=gpu.ScreenSwap=true;
    a.DispCnt=(1u<<16)|8u|16u|(19u<<8);
    a.LayerEnable=19;
    a.BGCnt[0]=2;
    a.BGCnt[1]=0x1001;
    gpu.MapVRAM_AB(0,0x81);
    gpu.MapVRAM_AB(1,0x82);
    gpu.WritePalette<u16>(2,0x2cc3);
    gpu.WritePalette<u16>(0x202,0x03df);
    gpu.WritePalette<u16>(0x204,0x7e40);
    for (int i=0;i<32;++i) gpu.WriteVRAM_ABG<u8>(32+i,0x11);
    for (int i=0;i<32*24;++i) gpu.WriteVRAM_ABG<u16>(0x8000+2*i,1);
    for (int i=0;i<512;++i) gpu.WriteVRAM_AOBJ<u8>(i,(i+i/4)%3 ? 0x11 : 0x22);
    for (int i=0;i<128;++i) gpu.WriteOAM<u16>(8*i,0x200);
    gpu.WriteOAM<u16>(0,0x100|64);
    gpu.WriteOAM<u16>(2,0x8000|32);
    gpu.WriteOAM<u16>(6,216);
    gpu.WriteOAM<u16>(14,40);
    gpu.WriteOAM<u16>(22,u16(-40));
    gpu.WriteOAM<u16>(30,216);
    gpu.GPU3D.SetEnabled(true,true);
}

// The same transformed map over live 3D must keep its sampling when
// companions appear. Compare each backend to its own unmodified scene.
inline bool CheckLiveAffineLayers(GPU& gpu, bool openGL)
{
    auto& renderer = gpu.GetRenderer();
    RendererSettings settings {};
    settings.ScaleFactor = 2;
    auto& hybrid = settings.WholeScene2D;
    hybrid.Enabled = hybrid.HybridCleanLegacyCandidate = true;
    hybrid.HybridStrictAffineHighRes = hybrid.HybridStrictAffineSourceEnhancement = true;
    hybrid.Mode = settings.VulkanSceneMode = RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
    hybrid.Algorithm = settings.VulkanFinalUpscaleAlgorithm = RendererSettings::GLScaleAlgorithm::Spline36;
    settings.VulkanFinalNativeUpscale = settings.VulkanFinal3DResolve = true;
    renderer.SetRenderSettings(settings);
    int current = 0, count = 0;
    while (renderer.NeedsShaderCompile()) renderer.ShaderCompileStep(current, count);

    auto& a = gpu.GPU2D_A;
    gpu.ScreensEnabled = gpu.ScreenSwap = a.Enabled = true;
    gpu.MapVRAM_AB(0, 0x81);
    gpu.MapVRAM_AB(1, 0x82);
    gpu.WritePalette<u16>(2, 0x2cc3);
    gpu.WritePalette<u16>(4, 0x7fff);
    gpu.WritePalette<u16>(0x202, 0x03df);
    for (int i = 0; i < 128; ++i) gpu.WriteOAM<u16>(8*i, 0x200);
    for (int i = 0; i < 32; ++i) gpu.WriteVRAM_AOBJ<u8>(i, 0x11);
    for (int i = 0; i < 64; ++i)
        gpu.WriteVRAM_ABG<u8>(64+i, (i%8 + i/8)%7 < 3 ? 1 : 2);
    for (int i = 0; i < 32*24; ++i)
        gpu.WriteVRAM_ABG<u8>(0x8000+i, (i%32 + i/32)%4 != 0);

    a.BGCnt[0] = 2;
    a.BGCnt[1] = 0x1804; // blank text
    a.BGCnt[2] = 0x5001; // transformed pattern
    a.BGCnt[3] = 0x5401; // blank affine
    for (int i = 0; i < 2; ++i)
    {
        a.BGRotA[i] = a.BGRotD[i] = 222;
        a.BGRotB[i] = 13;
        a.BGRotC[i] = -13;
    }
    a.WinCnt[0] = a.WinCnt[2] = 0x3f;
    gpu.GPU3D.SetEnabled(true, true);
    Vertex vertices[3] {};
    Polygon triangle {};
    SetTriangle(gpu.GPU3D, triangle, vertices);
    using Pixels = std::vector<u32>;
    auto draw = [&](u32 extra, Pixels& image) {
        a.DispCnt = (1u<<16) | (5u<<8) | 26u | extra;
        a.LayerEnable = (a.DispCnt >> 8) & 31;
        a.OBJEnable = (a.LayerEnable & 16) != 0;
        renderer.Start3DRendering();
        for (int y = 0; y < 192; ++y)
        {
            gpu.VCount = y;
            for (int i = 0; i < 2; ++i)
            {
                a.BGXRefInternal[i] = y*13 + 64;
                a.BGYRefInternal[i] = y*222 + 3328;
            }
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
        }
        renderer.VBlank();
        renderer.SwapBuffers();
        int width, height;
        if (openGL)
        {
            if (!renderer.ReadWholeScene2DDebugView(0, WholeScene2DDebugView::FinalTop, width, height, image))
                return false;
        }
        else
        {
            void *top, *bottom;
            if (!renderer.GetPresentationFramebuffers(&top, &bottom, width, height)) return false;
            image.assign(static_cast<u32*>(top), static_cast<u32*>(top) + width*height);
        }
        renderer.VBlankEnd();
        return width == 512 && height == 384 && image.size() == 512*384;
    };

    Pixels base, image;
    // Allow the queued 3D raster to reach both buffers.
    if (!draw(0, base) || !draw(0, base)) return false;
    for (u32 bit : {12u, 9u, 11u, 13u})
        if (!draw(1u << bit, image) || image != base) return false;

    gpu.WriteOAM<u16>(0, 80);
    gpu.WriteOAM<u16>(2, 212);
    gpu.WriteOAM<u16>(4, 0);
    if (!draw(1u << 12, image) || image == base) return false;
    for (int y = 0; y < 384; ++y)
        if (!std::equal(base.begin()+y*512, base.begin()+y*512+256, image.begin()+y*512)) return false;
    return true;
}
}
