// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
// Compiled as C++ for submission failure recovery and GLSL for native capture.
// The caller supplies the immutable OBJ/palette snapshots and the native raster.
#ifndef CAPTURE_PIXEL_FUNCTION
struct CaptureSprite
{
    int x, y, dx, dy;
    uint left, right, width, height;
    uint format, base, stride, palette, tag, priority;
};

struct CaptureBitmap
{
    uint base, width, height;
    int dx, dy;
};

struct CaptureRow
{
    int scroll;
    uint backdrop, bgPriority, blend, factors, count;
    uint displayBrightness, enhanced, companionPriority, feedbackControl;
    uint layerPermissions, layers, charBase, mapBase, bgControl[4], bgX[4], bgY[4];
    CaptureBitmap bitmaps[2];
};

struct CaptureOperands
{
    uint bg[4], obj, permissions;
    uint without3D, other, effect;
};

#else
uint captureColor(uint color, uint tag)
{
    return ((color & 31u) << 1u) | ((color & 0x3e0u) << 4u) |
        ((color & 0x7c00u) << 7u) | ((color & 0x8000u) >> 7u) | tag;
}

uint captureBGByte(uint address)
{
    address &= 0x7ffffu;
    return (CAPTURE_BG_WORD(address >> 2u) >> ((address & 3u) * 8u)) & 255u;
}

uint captureTextIndex(uint layer, uint x, CaptureRow row)
{
    uint cnt = row.bgControl[layer], px = row.bgX[layer] + x, py = row.bgY[layer];
    uint map = row.mapBase + ((cnt & 0x1f00u) << 3u) + ((py & 248u) << 3u) + ((px & 248u) >> 2u);
    if ((cnt & 0x4000u) != 0u) map += (px & 256u) << 3u;
    if ((cnt & 0x8000u) != 0u) map += (py & 256u) << ((cnt & 0x4000u) != 0u ? 4u : 3u);
    uint tile = captureBGByte(map) | (captureBGByte(map + 1u) << 8u);
    uint tx = (px & 7u) ^ ((tile & 1024u) != 0u ? 7u : 0u);
    uint ty = (py & 7u) ^ ((tile & 2048u) != 0u ? 7u : 0u);
    uint base = row.charBase + ((cnt & 60u) << 12u);
    uint index;
    if ((cnt & 128u) != 0u)
        index = captureBGByte(base + (tile & 1023u) * 64u + ty * 8u + tx);
    else
    {
        index = (captureBGByte(base + (tile & 1023u) * 32u + ty * 4u + tx / 2u) >> ((tx & 1u) * 4u)) & 15u;
        if (index != 0u) index += (tile >> 12u) * 16u;
    }
    return index;
}

uint captureBG(uint layer, uint x, uint y, CaptureRow row)
{
    uint index;
    if (layer >= 2u && row.bitmaps[layer-2u].width != 0u)
    {
        CaptureBitmap bitmap = row.bitmaps[layer-2u];
        uint px = (row.bgX[layer] + x * uint(bitmap.dx)) >> 8u;
        uint py = (row.bgY[layer] + x * uint(bitmap.dy)) >> 8u;
        if ((row.bgControl[layer] & 8192u) == 0u && (px >= bitmap.width || py >= bitmap.height))
            return 0u;
        index = captureBGByte(bitmap.base + (py & (bitmap.height-1u)) * bitmap.width + (px & (bitmap.width-1u)));
    }
    else index = captureTextIndex(layer, x, row);
    if (index == 0u) return 0u;
    uint color = (CAPTURE_BG_PALETTE(y,index >> 1u) >> ((index & 1u) * 16u)) & 65535u;
    return captureColor(color, (1u << layer) << 24u);
}

uint captureEffect(uint first, uint second, CaptureRow row)
{
    uint a = first >> 24u, b = second >> 24u;
    return LayerColorEffect(LayerTagMask(a), LayerTagMask(b), LayerTagSpecial(a), a & 31u,
        row.blend, (row.blend >> 6u) & 3u, row.factors & 31u, (row.factors >> 8u) & 31u,
        (row.factors >> 16u) & 31u, true);
}

uint CaptureColorAt(uint x, uint y, CaptureRow row, CAPTURE_OUT operands)
{
    int sx = int(x) + row.scroll;
    uint raster = sx >= 0 && sx < 256 ? captureRaster(uint(sx), y) : 0u;
    NativeLayerPair pair = CAPTURE_BACKDROP(row.backdrop);
    operands.bg[0] = (raster >> 24u) != 0u ? raster | 0x40000000u : 0u;
    for (uint bg = 1u; bg < 4u; ++bg)
    {
        operands.bg[bg] = (row.layers & (1u << bg)) != 0u ? captureBG(bg, x, y, row) : 0u;
        pair = InsertNativeLayer(pair, operands.bg[bg], bg, row.bgControl[bg] & 3u);
    }
    uint winner = 0u, priority = 4u, transparentPriority = 0u;
    for (uint i = 0u; i < row.count; ++i)
    {
        CaptureSprite s = CAPTURE_SPRITE(y, i);
        if (x < s.left || x >= s.right || s.priority >= priority) continue;
        uint tx = uint(s.x + int(x) * s.dx) >> 8u;
        uint ty = uint(s.y + int(x) * s.dy) >> 8u;
        if (tx >= s.width || ty >= s.height) continue;
        if (priority == 4u) transparentPriority = s.priority;
        uint addr = OBJSourceAddress(s.format, s.base, s.stride, tx, ty) & 0x3ffffu;
        uint bits = CAPTURE_WORD(addr >> 2u) >> ((addr & 3u) * 8u);
        uint color;
        if (s.format == 2u)
        {
            if ((bits & 0x8000u) == 0u) continue;
            color = bits & 0x7fffu;
        }
        else
        {
            uint index = OBJSourceIndex(s.format, bits & 255u, tx);
            if (index == 0u) continue;
            index += s.palette;
            color = (CAPTURE_PALETTE(y, index >> 1u) >> ((index & 1u) * 16u)) & 65535u;
        }
        priority = s.priority;
        winner = captureColor(color, s.tag);
    }
    pair = InsertNativeLayer(pair, winner, 4u, priority);
    if (row.enhanced != 0u)
    {
        operands.obj = winner;
        operands.permissions = row.layerPermissions | ((priority == 4u ? transparentPriority : priority) << 8u);
        operands.without3D = applyEffect(pair.First, pair.Second, captureEffect(pair.First, pair.Second, row));
        uint key = LayerOrderKey(0u, row.bgPriority);
        bool top = key < pair.FirstKey;
        operands.other = key < pair.SecondKey ? pair.First : 0u;
        operands.effect = key >= pair.SecondKey ? 0u :
            (top ? 24u : 16u) | captureEffect(top ? 0x5f000000u : pair.First, top ? pair.First : 0x5f000000u, row);
    }
    pair = InsertNativeLayer(pair, operands.bg[0], 0u, row.bgPriority);
    return applyEffect(pair.First, pair.Second, captureEffect(pair.First, pair.Second, row));
}

#endif
