// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include <string>
#include <cstdint>

namespace melonDS::VulkanShaders
{
std::string NeuralPass(bool vertical);
std::string NeuralResolve();
inline constexpr std::uint32_t PreserveFilteredColor = 1u << 24;
std::string CaptureCrossfadeBlend();
std::string ScanoutArtworkPatch();
std::string PostprocessingMasterBrightness(int scale, bool expandShiftedRGB6);
std::string CutsceneComposite();
std::string Native3DResolve();
std::string TextureModelAlphaRepack(bool splineRGB);
std::string TextureAlphaAwareMips();
std::string FinalSpline36();
std::string NeuralScreenResolve();
std::string CaptureSpritePresentation();
std::string Hybrid(bool conservative, bool LegacySupported, bool RasterRetentionSupported);
std::string NativeLayerUpscale(bool model, bool tiled4x = false);
std::string NativeLayerModel(bool merge);
std::string NativeLayerResolve(bool raster);
std::string ArtworkPadding(bool background, bool coverageOnly);
std::string ArtworkMask(bool direct, bool bilinear);
std::string BGFullMapCopy(bool contour);
std::string CaptureFilterBody(bool xbrz);
}
