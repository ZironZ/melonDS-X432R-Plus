// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
namespace melonDS
{
// Preserve fixed-point sampling at boundaries of assembled, non-power-of-two
// canvases. Texture bindings/fetches are supplied by each backend.
inline constexpr const char* TextureReconstructionShader=R"(
ivec2 ReconstructedTextureTexel(ivec2 uv,int scale,ivec2 size)
{
    return clamp((uv*scale)>>4,ivec2(0),size-1);
}
)";
}
