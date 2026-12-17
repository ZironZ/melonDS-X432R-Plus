// SPDX-License-Identifier: GPL-3.0-or-later
#include "frontend/glad/glad.h"
#include "GPU_OpenGL.h"
#include "VulkanTestScene.h"
#ifdef VULKANRENDERER_ENABLED
#include "GPU_VulkanScanout.h"
#endif
#include "LCDRouteShadow.h"
#include "NDS.h"
#include "Savestate.h"
#include "WideMelon.h"
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QSurfaceFormat>
#include <cstdio>
#include <vector>

namespace
{
using namespace melonDS;
using S = LCDRouteShadow;

enum class Scene { Mixed, PowerOff, MakeCapture, ReadCapture, Feedback, ReadNew, ReadCopy, Partial, ReadPartial, ReadPartialRouted, Packed, ReadPacked };
enum Colour { Black = 0, Blue = 1, Green = 2, Red = 4, White = 7, Yellow = 6 };

bool ReadPhysicalLCDs(Renderer& renderer, bool vulkan, int width, int height, std::vector<u32>& pixels)
{
    void *top = nullptr, *bottom = nullptr;
    const int screenSize = width * height;
    pixels.resize(2 * screenSize);
    if (vulkan)
    {
        int w = 0, h = 0;
        if (!renderer.GetPresentationFramebuffers(&top, &bottom, w, h) || !top || !bottom ||
            w != width || h != height) return false;
        std::copy_n(static_cast<const u32*>(top), screenSize, pixels.begin());
        std::copy_n(static_cast<const u32*>(bottom), screenSize, pixels.begin() + screenSize);
    }
    else
    {
        renderer.GetFramebuffers(&top, &bottom);
        if (!top) return false;
        glBindTexture(GL_TEXTURE_2D_ARRAY, *static_cast<GLuint*>(top));
        glGetTexImage(GL_TEXTURE_2D_ARRAY, 0, GL_BGRA, GL_UNSIGNED_BYTE, pixels.data());
    }
    return true;
}

bool RunScene(NDS& nds, S& shadow, bool vulkan, Scene scene)
{
    auto& gpu = nds.GPU;
    auto& renderer = gpu.GetRenderer();
    gpu.CaptureCnt = (scene == Scene::MakeCapture || scene == Scene::Feedback) ? (1u << 31) | (3u << 20) : 0;
    if (scene == Scene::Partial) gpu.CaptureCnt = (1u << 31) | (1u << 20) | (1u << 18);
    if (scene == Scene::Packed) gpu.CaptureCnt = (1u << 31) | (1u << 18);
    const bool routed = scene == Scene::ReadPartialRouted || scene == Scene::ReadPacked;
    const bool partialDisplay = scene == Scene::ReadPartial || routed;
    const auto displayLine = [routed](unsigned y)
    {
        // Read a captured row on an uncaptured physical row and vice versa.
        if (routed && y == 45) return 75u;
        if (routed && y == 115) return 13u;
        return y;
    };
    shadow.BeginScanout();
    gpu.StartScanline(0);
    nds.CancelEvent(Event_LCD);
    gpu.ScreensEnabled = scene != Scene::PowerOff;
    for (unsigned y = 0; y < 192; ++y)
    {
        const bool mixed = scene == Scene::Mixed;
        gpu.VCount = displayLine(y);
        if (scene == Scene::Packed) nds.ARM9Write16(0x05000000, (y & 1) ? 31 << 5 : 31);
        gpu.ScreenSwap = (!mixed || y < 33 || y >= 155) && (!routed || y < 51 || y >= 93);
        gpu.GPU2D_A.Enabled = gpu.GPU2D_B.Enabled = !mixed || y < 8 || y >= 20;
        gpu.GPU2D_A.ForcedBlank = mixed && y >= 24 && y < 43;
        gpu.GPU2D_B.ForcedBlank = mixed && y >= 48 && y < 60;
        unsigned modeA = 1;
        if (scene == Scene::ReadCapture || scene == Scene::Feedback || scene == Scene::ReadNew || scene == Scene::ReadCopy || partialDisplay || (mixed && y >= 80 && y < 104)) modeA = 2;
        else if (mixed && y >= 104 && y < 128) modeA = 3;
        else if (mixed && y >= 64 && y < 80) modeA = 0;
        gpu.GPU2D_A.DispCnt = (modeA << 16) | (scene == Scene::ReadCopy ? 1u << 18 : 0u);
        gpu.GPU2D_B.DispCnt = 1u << 16;
        gpu.MasterBrightnessA = (mixed && y >= 128 && y < 151) || (routed && y >= 97 && y < 105) ? 0x8010 : 0;
        gpu.MasterBrightnessB = (mixed && y >= 128 && y < 151) || (routed && y >= 42 && y < 77) ? 0x4010 : 0;
        // This fixture supplies already-latched register values. Retail replays use GPU::StartHBlank.
        shadow.Latch(gpu, y);
        renderer.DrawSprites(y);
        renderer.DrawScanline(y);
        if (gpu.CaptureEnable) shadow.authority.CaptureWrite(gpu.CaptureCnt, y, gpu.VRAMMap_LCDC);
    }
    gpu.StartScanline(192);
    nds.CancelEvent(Event_LCD);
    renderer.SwapBuffers();

    std::vector<u32> pixels;
    if (!ReadPhysicalLCDs(renderer, vulkan, 256, 192, pixels)) return false;
    unsigned replacements = 0, wrongLCD = 0, pendingRows = 0, matchingBankRows = 0;
    for (unsigned lcd = 0; lcd < 2; ++lcd)
    for (unsigned y = 0; y < 192; ++y)
    {
        const bool mixed = scene == Scene::Mixed;
        const bool main = lcd == unsigned((mixed && y >= 33 && y < 155) || (routed && y >= 51 && y < 93));
        const auto demand = shadow.Requested(lcd, y);
        auto selection = shadow.Observed(S::Phase::Presentation, lcd, y);
        const auto verdict = S::Compare(demand, selection);
        const bool captured = main && demand.source == S::Source::VRAM && selection.source == S::Source::Capture;
        // The independent copy and the packed pair of 128-wide rows have
        // guest words available but no eligible enhanced image for this LCD.
        if (captured && (scene == Scene::ReadCopy || scene == Scene::ReadPacked)) return false;
        const bool pending = S::CompareCapture(demand, selection) == S::CaptureVerdict::PendingGuest;
        if (main && partialDisplay && pending)
        {
            ++pendingRows;
            if (demand.capture.event && shadow.glBank[0][y].RelativeTo(y) == demand.capture)
                ++matchingBankRows;
        }
        const bool readCapture = scene == Scene::Feedback || scene == Scene::ReadCapture ||
                                 scene == Scene::ReadNew || scene == Scene::ReadPartial || scene == Scene::ReadPartialRouted;
        if (main && readCapture && !pending)
        {
            const auto proof = S::CompareCapture(demand, selection);
            if (!demand.capture.event || proof != (captured ? S::CaptureVerdict::ProvenRow : S::CaptureVerdict::Guest))
            {
                std::fprintf(stderr,"Capture proof mismatch scene=%d row=%u expected=%u selected=%u proof=%d\n",
                             int(scene),y,demand.capture.event,selection.capture.event,int(proof));
                return false;
            }
        }
        replacements += captured;
        const bool shouldEnable = !mixed || y < 8 || y >= 20;
        const bool shouldBlank = mixed && (main ? y >= 24 && y < 43 : y >= 48 && y < 60);
        if (demand.enabled != shouldEnable || demand.forcedBlank != shouldBlank ||
            demand.engine != unsigned(!main) || (captured ? verdict != S::Verdict::NeedsCaptureProof || selection.bank != 0 ||
             selection.replacement == S::Replacement::None : verdict != S::Verdict::Compatible))
        {
            std::fprintf(stderr,"LCD route mismatch scene=%d lcd=%u y=%u requested=%d selected=%d verdict=%d\n",
                         int(scene),lcd,y,int(demand.source),int(selection.source),int(verdict));
            return false;
        }
        Colour expected = main ? Red : Green;
        if (scene == Scene::ReadNew && main) expected = Blue;
        if (partialDisplay && main) expected = displayLine(y) >= 64 && displayLine(y) < 128 ? Red : Blue;
        if (scene == Scene::Packed && main && (y & 1)) expected = Green;
        if (routed && main && y >= 97 && y < 105) expected = Black;
        if (routed && !main && y >= 42 && y < 77) expected = White;
        if (scene == Scene::ReadCopy && main) expected = y == 11 ? Red : Black;
        if (scene == Scene::PowerOff) expected = Black;
        else if (mixed)
        {
            if (y >= 8 && y < 20) expected = main ? Black : White;
            if (main && ((y >= 24 && y < 43) || (y >= 64 && y < 80))) expected = White;
            if (!main && y >= 48 && y < 60) expected = White;
            if (main && y >= 80 && y < 104) expected = Blue;
            if (main && y >= 104 && y < 128) expected = Yellow;
            if (y >= 128 && y < 151) expected = main ? Black : White;
        }
        for (unsigned x=0; x<256; ++x)
        {
            if (scene == Scene::ReadPacked && main && x == 128 &&
                displayLine(y) >= 64 && displayLine(y) < 128 && expected == Red) expected = Green;
            const u32 p = pixels[(lcd*192+y)*256+x];
            const unsigned colour = ((p>>16&255)>240 ? Red : 0) | ((p>>8&255)>240 ? Green : 0) | ((p&255)>240 ? Blue : 0);
            const auto endpoint = [](u32 value) { return value == 0 || value > 240; };
            if (!endpoint(p & 255) || !endpoint((p >> 8) & 255) || !endpoint((p >> 16) & 255) ||
                colour != expected || (p >> 24) != 255)
            {
                if (partialDisplay && main)
                {
                    ++wrongLCD;
                    continue;
                }
                std::fprintf(stderr,"LCD pixel mismatch scene=%d lcd=%u x=%u y=%u expected=%u BGRA=%08x\n",
                             int(scene),lcd,x,y,unsigned(expected),p);
                return false;
            }
        }
    }
    if (partialDisplay)
    {
        // An explicit guest read below may synchronize the allocation. The
        // display consumer must have left that pending work untouched.
        if (!vulkan && !gpu.HasUnsyncedVRAMCaptureBlock(1)) return false;
        unsigned wrongGuest = 0;
        for (unsigned y = 0; y < 192; ++y)
            for (unsigned x = 0; x < 256; ++x)
                wrongGuest += nds.ARM9Read16(0x06800000 + y*512 + x*2) != (y >= 64 && y < 128 ? (scene == Scene::ReadPacked && x >= 128 ? 0x83e0 : 0x801f) : 0xfc00);
        std::printf("Partial capture: wrong LCD pixels=%u, wrong guest words=%u, pending rows=%u, matching bank rows=%u\n",
                    wrongLCD, wrongGuest, pendingRows, matchingBankRows);
        if (wrongLCD || wrongGuest || pendingRows) return false;
    }
    if (scene == Scene::ReadCapture)
    {
        std::printf("Captured display routed %u rows through an observed capture product\n", replacements);
        if (!vulkan && replacements != 192) return false;
    }
    return true;
}
}

namespace
{
class RouteTestNDS : public NDS
{
public:
    void RunDMA0(u64 cycles)
    {
        ARM9Target = ARM9Timestamp + cycles;
        DMAs[0].Run9();
    }
};

// Engine A can display VRAM or the ordinary background being captured.
// A native black/white stripe must fill every subpixel of the captured bank;
// capturing the Spline36 output would introduce intermediate greys at its edges.
bool NativeEngineACapture(NDS& nds, bool hybrid = false)
{
    nds.Reset();
    nds.ARM9Write16(0x04000304, 0x8203);
    auto& gpu = nds.GPU;
    auto& renderer = gpu.GetRenderer();
    RendererSettings settings {};
    settings.ScaleFactor = 2;
    settings.WholeScene2D.Enabled = true;
    settings.WholeScene2D.CaptureBacked = true;
    settings.WholeScene2D.Mode = hybrid ? RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale
                                        : RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale;
    settings.WholeScene2D.Algorithm = RendererSettings::GLScaleAlgorithm::Spline36;
    renderer.SetRenderSettings(settings);

    gpu.MapVRAM_AB(0, 0x80); // capture destination
    gpu.MapVRAM_AB(1, 0x81); // Engine A background, tile zero repeated across the map
    gpu.MapVRAM_CD(3, 0x80); // independent VRAM display source
    gpu.WritePalette<u16>(0, 0);
    gpu.WritePalette<u16>(2, 0x7fff);
    for (u32 y = 0; y < 8; ++y)
    {
        gpu.WriteVRAM_ABG<u16>(4 * y, 0x1111);
        gpu.WriteVRAM_ABG<u16>(4 * y + 2, 0);
    }
    for (u32 at = 0x800; at < 0x1000; at += 2) gpu.WriteVRAM_ABG<u16>(at, 0);
    // This scanline fixture supplies the latched power and display registers.
    gpu.ScreensEnabled = true;
    gpu.GPU2D_A.Enabled = gpu.GPU2D_B.Enabled = true;
    gpu.GPU2D_A.BGCnt[0] = 1u << 8;
    gpu.GPU2D_A.DispCnt = ((hybrid ? 1u : 2u) << 16) | (3u << 18) | (1u << 8);
    gpu.GPU2D_A.LayerEnable = 1;
    gpu.GPU2D_B.DispCnt = 1u << 16;
    gpu.GPU2D_B.LayerEnable = 0;
    gpu.CaptureCnt = (1u << 31) | (3u << 20) | (hybrid ? 0u : (2u << 29) | 16u);
    gpu.StartScanline(0);
    nds.CancelEvent(Event_LCD);
    for (u32 y = 0; y < 192; ++y)
    {
        gpu.VCount = y;
        renderer.DrawSprites(y);
        renderer.DrawScanline(y);
    }
    gpu.StartScanline(192);
    nds.CancelEvent(Event_LCD);
    renderer.SwapBuffers();

    int width, height;
    std::vector<u32> bank;
    if (!renderer.ReadWholeScene2DDebugView(0, WholeScene2DDebugView::CaptureOutput256Bank0,
            width, height, bank) || width != 512 || height != 512) return false;
    for (int y = 0; y < 384; ++y)
        for (int x = 0; x < 512; ++x)
        {
            const u32 expected = (x / 2) % 8 < 4 ? 0xfff8f8f8u : 0xff000000u;
            if (bank[y * width + x] != expected)
            {
                std::fprintf(stderr, "Engine A capture (%d,%d): expected %08x, got %08x\n",
                             x, y, expected, bank[y * width + x]);
                return false;
            }
        }
    if (hybrid)
        for (unsigned x = 0; x < 256; ++x)
            if (nds.ARM9Read16(0x06800000 + 2 * x) != (x % 8 < 4 ? 0xffff : 0x8000))
                return std::fprintf(stderr, "Filtered guest capture at x=%u\n", x), false;
    return true;
}

// In normal display mode Engine A is visible while its pre-brightness output
// is blended into a different VRAM bank. Repeat while the LCD reads source B directly.
bool EngineABlendedCapture(NDS& nds, bool vulkan, bool vramDisplay)
{
    nds.Reset();
    nds.ARM9Write16(0x04000304, 0x820F);
    auto& gpu = nds.GPU;
    auto& renderer = gpu.GetRenderer();
    constexpr int scale = 4;
    RendererSettings settings {};
    settings.ScaleFactor = scale;
    settings.WholeScene2D.Enabled = true;
    settings.WholeScene2D.CaptureBacked = true;
    settings.WholeScene2D.Mode = RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale;
    settings.WholeScene2D.Algorithm = RendererSettings::GLScaleAlgorithm::Spline36;
    settings.VulkanFinalNativeUpscale = true;
    settings.VulkanFinal3DResolve = true;
    settings.VulkanHighResolutionCapture = true;
    renderer.SetRenderSettings(settings);
    int current = 0, total = 0;
    while (renderer.NeedsShaderCompile()) renderer.ShaderCompileStep(current, total);

    gpu.MapVRAM_AB(0, 0x80); // captured result
    gpu.MapVRAM_AB(1, 0x80); // independent source B
    gpu.ScreensEnabled = gpu.ScreenSwap = true;
    gpu.GPU2D_A.Enabled = gpu.GPU2D_B.Enabled = true;
    const u32 displayMode = vramDisplay ? 2 : 1;
    gpu.GPU2D_A.DispCnt = (displayMode << 16) | (1u << 18) | (1u << 8) | 8u;
    gpu.GPU2D_A.LayerEnable = 1;
    gpu.GPU2D_B.DispCnt = 1u << 16;
    gpu.GPU2D_B.LayerEnable = 0;
    gpu.WritePalette<u16>(0, 0);
    Vertex vertices[3] {};
    melonDS::Polygon triangle {};
    std::vector<u32> baseline;
    std::vector<u32> previousBank;
    // GL retains one enhanced bank for feedback. Reuse its own 4x subpixels
    // as the reference outside two isolated guest edits in that bank.
    const unsigned passes = !vulkan && !vramDisplay ? 4 : 3;
    for (unsigned pass = 0; pass < passes; ++pass)
    {
        const bool capture = pass != 0;
        const u16 sourceB = pass == 1 ? 0x83e0 : 0xfc00;
        if (pass == 3)
        {
            gpu.GPU2D_A.DispCnt &= ~(3u << 18);
            nds.ARM9Write16(0x06800000 + 2 * (90 * 256 + 35), 0x83e0);
            nds.ARM9Write16(0x06800000 + 2 * (90 * 256 + 38), 0x7fff);
        }
        else
        {
            for (unsigned i = 0; i < 256 * 192; ++i)
                nds.ARM9Write16(0x06820000 + 2 * i, sourceB);
        }
        TestScenes::SetTriangle(gpu.GPU3D, triangle, vertices);
        renderer.Start3DRendering();
        gpu.CaptureCnt = capture ? (1u << 31) | (2u << 29) | (3u << 20) | 0x0808u : 0;
        gpu.StartScanline(0);
        nds.CancelEvent(Event_LCD);
        for (unsigned y = 0; y < 192; ++y)
        {
            gpu.VCount = y;
            renderer.DrawSprites(y);
            renderer.DrawScanline(y);
        }
        gpu.StartScanline(192);
        nds.CancelEvent(Event_LCD);
        renderer.SwapBuffers();

        constexpr int width = 256 * scale, height = 192 * scale;
        std::vector<u32> live;
        if (!ReadPhysicalLCDs(renderer, vulkan, width, height, live)) return false;
        live.resize(width * height);
        if (vramDisplay)
        {
            // Bank B is solid green or blue. The captured triangle belongs only to bank A.
            const unsigned shift = pass == 1 ? 8 : 0;
            if (!std::all_of(live.begin(), live.end(), [shift](u32 p) {
                    return ((p >> shift) & 255) >= 248 && (p & (0xffffffu ^ (255u << shift))) == 0;
                }))
            {
                std::fprintf(stderr, "VRAM-display LCD changed while composing Engine A capture, pass %u\n", pass);
                return false;
            }
        }
        else
        {
            const u32 interior = live[40 * scale * width + 40 * scale];
            const u32 backdrop = live[120 * scale * width + 150 * scale];
            if ((interior >> 16 & 255) < 240 || (interior & 0xffff) != 0 || (backdrop & 0xffffff) != 0)
            {
                std::fprintf(stderr, "Live triangle/backdrop unexpectedly %08x/%08x (pass %u)\n",
                             interior, backdrop, pass);
                return false;
            }
            if (!capture)
            {
                // The black/red diagonal has intermediate LCD levels after Spline36.
                if (std::none_of(live.begin(), live.end(), [](u32 p) {
                        unsigned red = (p >> 16) & 255;
                        return red > 8 && red < 240;
                    })) return false;
                baseline = std::move(live);
            }
            else if (live != baseline)
            {
                std::fprintf(stderr, "Enabling blended capture changed the live postprocessed LCD (pass %u)\n", pass);
                return false;
            }
        }
        if (!capture) continue;
        int rasterWidth = 0, rasterHeight = 0, bankWidth = 0, bankHeight = 0;
        std::vector<u32> raster, bank;
        if (!renderer.ReadWholeScene2DDebugView(0, WholeScene2DDebugView::Direct3D,
                rasterWidth, rasterHeight, raster) || rasterWidth != width || rasterHeight != height ||
            !renderer.ReadWholeScene2DDebugView(0, WholeScene2DDebugView::CaptureOutput256Bank0,
                bankWidth, bankHeight, bank) || bankWidth != width || bankHeight < height)
            return false;
        if (pass == 3)
        {
            for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const int at = y * width + x;
                u32 b = (previousBank[at] >> 3) & 0x1f1f1f;
                if (y / scale == 90 && x / scale == 35) b = 31u << 8;
                if (y / scale == 90 && x / scale == 38) b = 0; // Transparent white.
                const u32 a = (raster[at] & 255) > 127 ? 31u : 0u;
                const u32 expected = ((a + b + 0x010101) >> 1) & 0x1f1f1f;
                if ((bank[at] >> 24) != 255 || ((bank[at] >> 3) & 0x1f1f1f) != expected)
                {
                    std::fprintf(stderr, "Edited feedback (%d,%d): expected %06x, got %08x\n", x, y, expected, bank[at]);
                    return false;
                }
            }
            continue;
        }
        // These debug images are RGBA. Compare in DS precision so 8-bit
        // expansion conventions do not affect the subpixel coverage check.
        bool hasSubpixelEdge = false;
        for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            const auto at = y * width + x;
            const u32 red = (raster[at] & 255) > 127 ? 16u : 0u;
            const u32 b = pass == 1 ? 16u << 8 : 16u << 16;
            if ((bank[at] >> 24) != 255 || ((bank[at] >> 3) & 0x1f1f1fu) != (red | b))
            {
                std::fprintf(stderr, "Enhanced blend (%d,%d), pass %u: raster %08x, bank %08x\n",
                             x, y, pass, raster[at], bank[at]);
                return false;
            }
            if ((bank[at] & 255) != (bank[(y - y % scale) * width + x - x % scale] & 255))
                hasSubpixelEdge = true;
        }
        if (!hasSubpixelEdge)
        {
            std::fprintf(stderr, "Captured triangle lost its 4x subpixel edge\n");
            return false;
        }


        const u16 halfB = pass == 1 ? 16u << 5 : 16u << 10;
        if (passes == 4 && pass == 2) previousBank = std::move(bank);
        for (unsigned y = 0; y < 192; ++y)
        for (unsigned x = 0; x < 256; ++x)
        {
            // Allow independent coverage and filter sampling only alongside the triangle edges.
            const bool inside = x > 24 && y > 28 && x + y < 120;
            const bool outside = x < 16 || y < 20 || x + y > 130;
            if (!inside && !outside) continue;
            const u16 expected = 0x8000u | halfB | (inside ? 16u : 0u);
            const u16 got = nds.ARM9Read16(0x06800000 + 2 * (y * 256 + x));
            if (got != expected)
            {
                std::fprintf(stderr, "Live blended capture (%u,%u), pass %u: expected %04x, got %04x\n",
                             x, y, pass, expected, got);
                return false;
            }
        }
    }
    gpu.GPU3D.RenderNumPolygons = 0;
    return true;
}


bool CopyAndInvalidate(RouteTestNDS& nds, S& shadow, bool vulkan, bool partial)
{
    using Authority = VRAMDisplayAuthority;
    auto& gpu = nds.GPU;
    gpu.MapVRAM_AB(1, 0x80);
    constexpr u32 from = 0x06800000 + 7 * 512, to = 0x06820000 + 11 * 512;
    const auto read = [&](unsigned bank, unsigned row) { return shadow.authority.Read(bank, row, gpu.VRAMMap_LCDC); };
    const auto original = read(0, 7);
    if (!original.event || original.origin != 7) return false;
    // Use the actual ARM9 DMA engine and memory callbacks, including a paused transfer.
    nds.ARM9Write32(0x040000b0, from);
    nds.ARM9Write32(0x040000b4, to);
    nds.ARM9Write32(0x040000b8, 0x84000000u | 128);
    nds.RunDMA0(8);
    if (read(1, 11).event) return false;
    nds.RunDMA0(100000);
    if (!(read(1, 11) == original)) return false;
    // A mapping change during a second DMA invalidates the address proof,
    // even if the same mapping is restored and the transferred bytes agree.
    nds.ARM9Write32(0x040000b4, to + 512);
    nds.ARM9Write32(0x040000b8, 0x84000000u | 128);
    nds.RunDMA0(8);
    gpu.MapVRAM_AB(1, 0x81);
    gpu.MapVRAM_AB(1, 0x80);
    nds.RunDMA0(100000);
    if (read(1, 12).event) return false;
    for (unsigned x = 0; x < 256; ++x) nds.ARM9Write16(to + 512 + x*2, 0);
    // The LCD reads the old red capture before each row is overwritten by blue.
    nds.ARM9Write16(0x05000000, 31 << 10);
    if (!RunScene(nds, shadow, vulkan, Scene::Feedback) || !RunScene(nds, shadow, vulkan, Scene::ReadNew)) return false;
    const auto next = read(0, 7);
    if (!next.event || next.event == original.event || !(read(1, 11) == original)) return false;
    for (unsigned x = 0; x < 256; ++x)
        if (nds.ARM9Read16(to + 2*x) != 0x801f || nds.ARM9Read16(from + 2*x) != 0xfc00) return false;
    if (!RunScene(nds, shadow, vulkan, Scene::ReadCopy) ||
        !(shadow.Requested(0, 11).capture == original.RelativeTo(11))) return false;
    if (partial)
    {
        // A nonzero-offset 256x64 capture replaces only one physical block.
        nds.ARM9Write16(0x05000000, 31);
        if (!RunScene(nds, shadow, vulkan, Scene::Partial)) return false;
        if (read(0, 63).event != next.event || !read(0, 64).event || read(0, 64).event == next.event ||
            read(0, 127).event != read(0, 64).event || read(0, 128).event != next.event) return false;
        return RunScene(nds, shadow, vulkan, Scene::ReadPartial) &&
               RunScene(nds, shadow, vulkan, Scene::Partial) &&
               RunScene(nds, shadow, vulkan, Scene::ReadPartialRouted) &&
               RunScene(nds, shadow, vulkan, Scene::Packed) &&
               RunScene(nds, shadow, vulkan, Scene::ReadPacked);
    }
    // An Engine A BG alias writes the same physical bank. Remapping alone preserves its bytes.
    const auto generation = gpu.VRAMMappingGeneration;
    gpu.MapVRAM_AB(0, 0x81);
    if (gpu.VRAMMappingGeneration == generation || read(0, 7).state != Authority::State::Unmapped) return false;
    nds.ARM9Write16(0x06000000 + 7 * 512 + 4, 0x9234);
    gpu.MapVRAM_AB(0, 0x80);
    if (read(0, 7).state != Authority::State::GuestWrite || read(0, 8).event != next.event ||
        !(read(1, 11) == original) || nds.ARM9Read16(from + 4) != 0x9234) return false;
    Savestate saved;
    gpu.DoSavestate(&saved);
    saved.Finish();
    if (saved.Error) return false;
    if (!(read(1, 11) == original)) return false;
    nds.ARM9Write16(to + 2, 0xaaaa);
    if (read(1, 11).event) return false;
    Savestate restore(saved.Buffer(), saved.Length(), false);
    gpu.DoSavestate(&restore);
    if (restore.Error || read(1, 11).event || nds.ARM9Read16(to + 2) != 0x801f) return false;
    return RunScene(nds, shadow, vulkan, Scene::ReadCopy);
}
}

int RunLCDRouteTests(int api, bool partial)
{
    using namespace melonDS;
    QSurfaceFormat format;
    format.setVersion(api == 1 ? 3 : 4, api == 1 ? 2 : 3);
    format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;
    QOffscreenSurface surface;
    if (api != 3)
    {
        context.setFormat(format);
        if (!context.create()) return 77;
        surface.setFormat(context.format()); surface.create();
        if (!context.makeCurrent(&surface) || !gladLoadGLLoader([](const char* name) -> void* {
            return reinterpret_cast<void*>(QOpenGLContext::currentContext()->getProcAddress(name));
        })) return 77;
    }
    if (!partial && api != 3)
    {
        WideMelon::ApplyConfiguration({342, 192, WideMelon::Both});
        auto expanded = std::make_unique<RouteTestNDS>();
        expanded->Reset();
        expanded->GPU.SetRenderer(std::make_unique<GLRenderer>(*expanded, api == 2));
        if (!dynamic_cast<GLRenderer*>(&expanded->GPU.GetRenderer())) return 77;
        if (!NativeEngineACapture(*expanded, true)) return 1;
    }
    WideMelon::Configure(256,1,192,false,false);
    auto nds = std::make_unique<RouteTestNDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    if (api == 3)
    {
#ifdef VULKANRENDERER_ENABLED
        gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
        if (!dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer())) return 77;
#else
        return 77;
#endif
    }
    else
    {
        gpu.SetRenderer(std::make_unique<GLRenderer>(*nds, api == 2));
        if (!dynamic_cast<GLRenderer*>(&gpu.GetRenderer())) return 77;
    }
    RendererSettings settings {};
    settings.ScaleFactor = 1;
    gpu.GetRenderer().SetRenderSettings(settings);
    nds->ARM9Write16(0x04000304,0x8203);
    nds->ARM9Write16(0x05000000,31);
    nds->ARM9Write16(0x05000400,31<<5);
    gpu.MapVRAM_AB(0,0x80);
    for (unsigned i=0; i<256*192; ++i) nds->ARM9Write16(0x06800000+2*i,31<<10);
    std::fill_n(gpu.DispFIFOBuffer,256,31|(31<<5));
    gpu.GPU2D_A.LayerEnable = gpu.GPU2D_B.LayerEnable = 0;
    S shadow;
    S::Scope scope(shadow, &gpu);
    // Rewriting the same guest word still breaks capture provenance. Only
    // the innermost observer should receive it, including after scope exit.
    auto inner = std::make_unique<S>();
    const auto written = [&](const S& observer, unsigned y) {
        return observer.authority.Read(0, y, gpu.VRAMMap_LCDC).state == VRAMDisplayAuthority::State::GuestWrite;
    };
    {
        S::Scope nested(*inner, &gpu);
        nds->ARM9Write16(0x06800000, 31 << 10);
        if (!written(*inner, 0) || written(shadow, 0)) return 1;
    }
    nds->ARM9Write16(0x06800200, 31 << 10);
    if (written(*inner, 1) || !written(shadow, 1)) return 1;
    // An unobserved physical row must stay unknown on an interrupted scanout.
    gpu.VCount = 5;
    shadow.Latch(gpu, 3);
    const auto row = shadow.Requested(0, 3);
    if (row.vcountOffset != 2 || row.source == S::Source::Unknown) return 1;
    shadow.BeginScanout();
    if (shadow.Requested(0, 3).source != S::Source::Unknown) return 1;
    S::Demand demand {0x4008, S::Source::VRAM, 0, 2};
    S::Selected captured {S::Source::Capture, S::Brightness::Physical, 0, 2, 0x4008};
    if (S::Compare(demand, captured) != S::Verdict::NeedsCaptureProof) return 1;
    captured.owner = S::Brightness::None;
    if (S::Compare(demand, captured) != S::Verdict::Conflict) return 1;
    captured.owner = S::Brightness::Physical;
    demand.source = S::Source::FIFO;
    if (S::Compare(demand, captured) != S::Verdict::Conflict) return 1;
    demand.source = S::Source::VRAM;
    demand.capture = VRAMDisplayAuthority::ProductRow(17, 2, 64).RelativeTo(4);
    captured.capture = demand.capture;
    if (S::CompareCapture(demand, captured) != S::CaptureVerdict::ProvenRow) return 1;
    captured.capture.event++;
    if (S::CompareCapture(demand, captured) != S::CaptureVerdict::WrongEvent) return 1;
    captured.capture = demand.capture;
    captured.capture.origin++;
    if (S::CompareCapture(demand, captured) != S::CaptureVerdict::WrongAddress) return 1;
    captured.capture = {};
    if (S::CompareCapture(demand, captured) != S::CaptureVerdict::MissingEvidence) return 1;
    for (auto scene : {Scene::Mixed, Scene::PowerOff, Scene::MakeCapture, Scene::ReadCapture})
        if (!RunScene(*nds,shadow,api==3,scene)) return 1;
    if (!CopyAndInvalidate(*nds, shadow, api == 3, partial))
    {
        std::fprintf(stderr, "VRAM-display copy, feedback, alias or state identity failed\n");
        return 1;
    }
    if (!partial && (!EngineABlendedCapture(*nds, api == 3, true) ||
                     !EngineABlendedCapture(*nds, api == 3, false))) return 1;
    if (!partial && api != 3 && !NativeEngineACapture(*nds)) return 1;
    return 0;
}
