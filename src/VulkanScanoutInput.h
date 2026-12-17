// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VulkanScanoutOBJ.h"

namespace melonDS::VulkanScanoutLayout
{
// Host layout of ScanoutInputs. Keep the scanout shader and the command
// producer on the same layout, including per-row VRAM and OAM snapshots.
// Source types 0..5 use the shared OpenGL/Vulkan BG texel decoder.
enum BGType : u32 { Text4, Text8, Affine, ExtendedTile, IndexedBitmap, DirectBitmap, Raster3D, NoBG };
enum LayerOutput : u32 { ComposeLayers, Black, White };
struct BGRow
{
    u32 Type, Size, Map, Tile, PaletteBase, Artwork;
    s32 X, Y, DX, DY, StepYX, StepYY;
};

struct EngineRow
{
    u32 Mode, Display, Layers, Brightness, Blend, Factors;
    u32 Control[4], WinPos[4], Output;
    BGRow BG[4];
    u32 WinRegs, WinMask, Mosaic, OBJBase, OBJCount, OBJMosaic, Palette[256];
    u32 BGMap[32], OBJMap[16];
    u32 MovieLayer, MovieBank, MovieBase, MovieHeight, MovieControl, MovieMap[16], StackOptions;
    u32 BGBase; // word offset into the scanout BG input, including frozen revisions
};
struct Row
{
    u32 Y, MainLCD, CaptureOffset, CaptureWidth, RasterEnabled, CaptureControl;
    s32 Scroll;
    u32 Aux[128], SourceB[128];
    u32 EnhancedAux, EnhancedB;
    EngineRow Engines[2];
};

struct FrameInput
{
    u32 First, End, Slot, Scale, Retain, FilterOBJ, FinalInput, Resolve3D, BGFilter;
    u32 Hybrid, ForegroundOffset, MovieMask, ArtworkScale, ArtworkMask, MaskedEdgeOffset, PrecisionCapture;
    u32 CaptureChunks[4][16];
    Row Rows[192];
    // Matches the single bg[] array in ScanoutInputs. Capacity permits
    // eight extra sub-engine versions or two main-engine versions.
    u8 MainBG[512*1024], SubBG[128*1024], HistoryBG[1024*1024];
    u8 ExtPalette[2][32*1024];
    u8 MainOBJ[256*1024], SubOBJ[128*1024], OBJPalette[2][8*1024];
    ScanoutOBJ Objects[192*2*128];
};

}
