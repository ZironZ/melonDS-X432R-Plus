// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
namespace melonDS
{
inline constexpr char ComputeCaptureTextureShader[] = R"(
layout (location = 6) uniform uvec4 CapturePages[4];

int CaptureAxis(int coord, int size, uint flags)
{
    if ((flags & 1u) == 0u) return clamp(coord, 0, size-1);
    int period = (flags & 4u) != 0u ? 2*size : size;
    // GLSL signed remainder with a negative operand is undefined.
    int pos = coord < 0 ? period-1-((-1-coord) % period) : coord % period;
    return pos < size ? pos : period-1-pos;
}

bool CaptureSample(uint param, vec2 uv, out vec4 color)
{
    ivec2 extent = ivec2(1.0 / InvTextureSize);
    int scale = textureSize(Capture256Texture, 0).x / 256;
    ivec2 size = extent * scale;
    ivec2 pos = ivec2(floor(uv * vec2(size)));
    pos.x = CaptureAxis(pos.x, size.x, param >> 16u);
    pos.y = CaptureAxis(pos.y, size.y, param >> 17u);
    ivec2 texel = pos / scale;
    ivec2 phase = pos % scale;

    // Wrap the linear word address only after applying the declared S/T modes.
    uint address = (((param & 65535u) << 2u) + uint(texel.y * extent.x + texel.x)) & 0x3ffffu;
    uint page = address >> 14u;
    uint item = CapturePages[page >> 2u][page & 3u];
    if (item == 0u) return false;
    int physical = int(item & 15u);
    int local = int(address & 16383u);
    if ((item & 16u) != 0u)
    {
        ivec2 xy = ivec2(local % 128, local / 128);
        color = texelFetch(Capture128Texture, ivec3(xy*scale + phase, physical), 0);
    }
    else
    {
        ivec2 xy = ivec2(local % 256, (physical % 4)*64 + local / 256);
        color = texelFetch(Capture256Texture, ivec3(xy*scale + phase, physical / 4), 0);
    }
    return true;
}
)";
}
